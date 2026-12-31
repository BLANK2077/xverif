"""McpSessionManager — multi-session lifecycle for stdio-loop backends."""

from __future__ import annotations

import getpass
import os
import re
import threading
import uuid as _uuid
from typing import Any, Dict, Optional

from xverif_loop.config import (
    MAX_SESSION_CACHE_BYTES,
    RuntimeConfig,
    default_xdebug_bin,
    lsf_wall_time_minutes,
    slurm_wall_time_minutes,
)
from xverif_loop.lsf.bsub import format_effective_bsub_args, parse_bsub_args
from xverif_loop.slurm.salloc import format_effective_salloc_args, parse_salloc_args
from xverif_loop.logging import StructuredLogger, StructuredLoggingError
from xverif_loop.sessions.launchers import Launcher, build_launcher
from xverif_loop.sessions.loop_session import XdebugLoopSession
from xverif_loop.sessions.capabilities import lifecycle_capability
from xverif_loop.toolchains import (
    ToolchainConfigError,
    ToolchainResolutionError,
    load_toolchains_config,
    prepare_lsf_session_env,
    resolve_toolchain_for_session,
)

Json = Dict[str, Any]


def _safe_name(s: str, max_len: int = 64) -> str:
    x = re.sub(r"[^A-Za-z0-9_]", "_", s).strip("_")
    return (x or "unnamed")[:max_len]


def _valid_session_name(s: str) -> bool:
    return bool(re.fullmatch(r"[A-Za-z][A-Za-z0-9_]{0,63}", s or ""))


_DEFAULT_ANALYSIS_CACHE_SOFT_BYTES = 1024 * 1024 * 1024
_DEFAULT_ANALYSIS_CACHE_HARD_BYTES = 2 * 1024 * 1024 * 1024


def _parse_strict_cache_env(
    env_name: str,
    default: int,
    *,
    minimum: int,
    environ: Optional[Dict[str, str]] = None,
) -> Optional[int]:
    env_map = os.environ if environ is None else environ
    raw = env_map.get(env_name)
    if raw is None:
        return default
    if not raw or not raw.isascii() or not raw.isdigit():
        return None
    val = int(raw)
    if val < minimum or val > MAX_SESSION_CACHE_BYTES:
        return None
    return val


def _valid_scheduler_value(value: object) -> bool:
    return (
        isinstance(value, str)
        and bool(value)
        and value == value.strip()
        and not value.startswith("-")
        and not any(ch in value for ch in ("\x00", "\n", "\r"))
    )


def _error(code: str, message: str, **extra: Any) -> Json:
    error: Json = {"code": code, "message": message}
    error.update(extra)
    return {"ok": False, "error": error}


def _management_key(session: XdebugLoopSession) -> str:
    """Stable manager key even when the backend did not confirm an ID."""

    return session.session_id or session.alias


def _reopen_next_action(session_id: str, backend: str = "xdebug") -> Json:
    """Point one blocked name at the exact reclaim call."""

    if backend == "xcov":
        return {
            "tool": "xverif_cov_session_kill",
            "session_id": session_id,
            "reason": (
                "kill terminates the loop and retires an unreachable "
                "backend record so the name can be opened again"
            ),
        }
    return {
        "tool": "xverif_debug_session_close",
        "session_id": session_id,
        "mode": "force",
        "reason": (
            "force close terminates the loop and retires an unreachable "
            "backend record so the name can be opened again"
        ),
    }


def _cleanup_success(operation: str, session: XdebugLoopSession,
                     cleanup: Json, **summary_fields: Any) -> Json:
    stages = dict(cleanup)
    stages["manager_record"] = "evicted"
    stages["tombstone"] = "retained_closed"
    summary: Json = {
        "status": "closed",
        "operation": operation,
        "session_id": session.session_id,
        "cleanup_complete": True,
    }
    summary.update(summary_fields)
    return {
        "ok": True,
        "summary": summary,
        "data": {
            "session": session.public_json(),
            "cleanup": stages,
        },
    }


def _cleanup_failure(response: Json, session: XdebugLoopSession) -> Json:
    error = response.setdefault("error", {})
    error.setdefault("error_layer", "session_manager")
    cleanup = error.setdefault("cleanup", {})
    cleanup["manager_record"] = "evicted"
    cleanup["tombstone"] = "retained_unresolved"
    error["session"] = session.public_json()
    return response


class McpSessionManager:
    def __init__(self, *, runtime: RuntimeConfig,
                 xdebug_bin: Optional[str] = None,
                 backend: str = "xdebug", api_version: str = "xdebug.v1",
                 ready_protocol: str = "xdebug-stdio-loop",
                 target_key: str = "fsdb",
                 recovery_tool: str = "xverif_debug_session_open",
                 logger: StructuredLogger,
                 lsf_environment_fingerprint: Optional[str] = None) -> None:
        self.runtime = runtime
        self.logger = logger
        self.mode = runtime.backend
        self.xdebug_bin = xdebug_bin or default_xdebug_bin()
        self.backend = backend
        self.api_version = api_version
        self.ready_protocol = ready_protocol
        self.target_key = target_key
        self.recovery_tool = recovery_tool
        self.lsf_environment_fingerprint = lsf_environment_fingerprint
        if self.mode == "lsf":
            self._session_queue = runtime.session_queue
            self._session_resource = runtime.session_resource
            self._session_resources = (
                runtime.session_resources
                if runtime.session_resources
                else ((runtime.session_resource,) if runtime.session_resource else ())
            )
            self._session_bsub_args = runtime.lsf_bsub_args
            self._session_salloc_args = None
        elif self.mode == "slurm":
            self._session_queue = runtime.slurm_session_partition
            self._session_resource = None
            self._session_resources = ()
            self._session_bsub_args = None
            self._session_salloc_args = runtime.slurm_salloc_args
        else:
            self._session_queue = None
            self._session_resource = None
            self._session_resources = ()
            self._session_bsub_args = None
            self._session_salloc_args = None
        self.launcher: Launcher = build_launcher(runtime)
        self._job_prefix = (
            f"xverif_{_safe_name(getpass.getuser())}_{os.getpid()}_"
            f"{_uuid.uuid4().hex[:8]}"
        )
        self.sessions: Dict[str, XdebugLoopSession] = {}
        self.tombstones: Dict[str, XdebugLoopSession] = {}
        self._manager_lock = threading.RLock()
        self._opening: set[str] = set()
        self._opening_sessions: Dict[str, XdebugLoopSession] = {}
        self.logger.server("manager.init", True, backend=self.backend,
                           launcher=self.mode, xdebug_bin=self.xdebug_bin)

    def _attach_observability(
        self,
        response: Json,
        cursor: int,
    ) -> Json:
        status = self.logger.observability_status(cursor)
        if not status["ok"]:
            response["observability"] = status
        return response

    def _observability_error(
        self,
        *,
        cursor: int,
        message: str,
        operation_started: bool,
    ) -> Json:
        return _error(
            "OBSERVABILITY_FAILURE",
            message,
            operation_started=operation_started,
            observability=self.logger.observability_status(cursor),
        )

    def open_session(self, name: str, fsdb: Optional[str] = None,
                     daidir: Optional[str] = None,
                     queue: Optional[str] = None, resource: Optional[str] = None,
                     bsub_args: Optional[str] = None,
                     salloc_args: Optional[str] = None,
                     run_manifest: Optional[str] = None,
                     toolchain: Optional[str] = None,
                     npi_vc_cache_max_bytes: Optional[int] = None,
                     analysis_cache_max_bytes: Optional[int] = None,
                     analysis_cache_hard_max_bytes: Optional[int] = None,
                     clock_edge_cache_max_bytes: Optional[int] = None,
                     allow_explicit_toolchain: bool = True,
                     native_open_args: Optional[Json] = None,
                     native_open_request_id: Optional[str] = None,
                     **kwargs: Any) -> Json:
        observability_cursor = self.logger.failure_cursor()
        for option_name, option_value in (("queue", queue), ("resource", resource)):
            if option_value is not None and not _valid_scheduler_value(option_value):
                return self._attach_observability(_error(
                    "INVALID_LSF_OPTION",
                    f"{option_name} must be a non-empty single-line string without surrounding whitespace, leading '-', or NUL characters",
                    option=option_name,
                ), observability_cursor)
        if self.mode == "slurm" and resource is not None:
            return self._attach_observability(_error(
                "INVALID_SCHEDULER_OPTION",
                "resource is supported by the LSF backend only; "
                "the Slurm backend uses salloc_args (e.g. '--mem=256G -c 8') instead",
                option="resource",
            ), observability_cursor)
        parsed_bsub = None
        if bsub_args is not None:
            if self.mode != "lsf":
                hint = (
                    "use salloc_args on the Slurm backend"
                    if self.mode == "slurm"
                    else f"bsub_args requires {self.runtime.env_names.backend}=lsf"
                )
                return self._attach_observability(_error(
                    "INVALID_SCHEDULER_OPTION",
                    f"bsub_args is supported by the LSF backend only (current backend: {self.mode}); {hint}",
                    option="bsub_args",
                ), observability_cursor)
            try:
                parsed_bsub = parse_bsub_args(bsub_args, source="bsub_args")
            except ValueError as exc:
                return self._attach_observability(_error(
                    "INVALID_LSF_OPTION",
                    str(exc),
                    option="bsub_args",
                ), observability_cursor)
            if (
                parsed_bsub.queue is not None
                and queue is not None
                and queue != parsed_bsub.queue
            ):
                return self._attach_observability(_error(
                    "INVALID_LSF_OPTION",
                    f"queue={queue!r} conflicts with '-q {parsed_bsub.queue}' in bsub_args",
                    option="bsub_args",
                ), observability_cursor)
            if parsed_bsub.resources and resource is not None:
                if list(parsed_bsub.resources) != [resource]:
                    return self._attach_observability(_error(
                        "INVALID_LSF_OPTION",
                        "resource conflicts with -R in bsub_args; specify resource via one parameter only",
                        option="bsub_args",
                    ), observability_cursor)
        parsed_salloc = None
        if salloc_args is not None:
            if self.mode != "slurm":
                hint = (
                    "use bsub_args on the LSF backend"
                    if self.mode == "lsf"
                    else f"salloc_args requires {self.runtime.env_names.backend}=slurm"
                )
                return self._attach_observability(_error(
                    "INVALID_SCHEDULER_OPTION",
                    f"salloc_args is supported by the Slurm backend only (current backend: {self.mode}); {hint}",
                    option="salloc_args",
                ), observability_cursor)
            try:
                parsed_salloc = parse_salloc_args(salloc_args, source="salloc_args")
            except ValueError as exc:
                return self._attach_observability(_error(
                    "INVALID_SCHEDULER_OPTION",
                    str(exc),
                    option="salloc_args",
                ), observability_cursor)
            if (
                parsed_salloc.partition is not None
                and queue is not None
                and queue != parsed_salloc.partition
            ):
                return self._attach_observability(_error(
                    "INVALID_SCHEDULER_OPTION",
                    f"queue={queue!r} conflicts with '-p/--partition {parsed_salloc.partition}' in salloc_args",
                    option="salloc_args",
                ), observability_cursor)

        cache_overrides: Json = {}
        cache_specs = (
            ("npi_vc_cache_max_bytes", npi_vc_cache_max_bytes, 0),
            ("analysis_cache_max_bytes", analysis_cache_max_bytes, 0),
            ("analysis_cache_hard_max_bytes", analysis_cache_hard_max_bytes, 1),
            ("clock_edge_cache_max_bytes", clock_edge_cache_max_bytes, 0),
        )
        for field_name, field_value, min_val in cache_specs:
            if field_value is None:
                continue
            if self.backend != "xdebug":
                return self._attach_observability(_error(
                    "INVALID_ARGUMENT",
                    f"{field_name} is supported by xdebug sessions only",
                    invalid_arg=field_name,
                ), observability_cursor)
            if type(field_value) is not int or field_value < min_val or field_value > MAX_SESSION_CACHE_BYTES:
                return self._attach_observability(_error(
                    "INVALID_ARGUMENT",
                    f"{field_name} must be an integer in [{min_val}, {MAX_SESSION_CACHE_BYTES}] "
                    f"(max 256 GiB = {MAX_SESSION_CACHE_BYTES} bytes)",
                    invalid_arg=field_name,
                ), observability_cursor)
            cache_overrides[field_name] = field_value
        if (
            "analysis_cache_max_bytes" in cache_overrides
            and "analysis_cache_hard_max_bytes" in cache_overrides
            and cache_overrides["analysis_cache_max_bytes"]
            > cache_overrides["analysis_cache_hard_max_bytes"]
        ):
            return self._attach_observability(_error(
                "INVALID_ARGUMENT",
                "analysis_cache_max_bytes (soft) must not exceed analysis_cache_hard_max_bytes (hard)",
                invalid_arg="analysis_cache_max_bytes",
            ), observability_cursor)
        if not _valid_session_name(name):
            self.logger.try_session(
                name,
                "manager.open.rejected",
                False,
                backend=self.backend,
                launcher=self.mode,
                error_code="INVALID_SESSION_NAME",
            )
            return self._attach_observability(_error(
                "INVALID_SESSION_NAME",
                "session name must start with an ASCII letter and contain only "
                "ASCII letters, digits, and underscores, with maximum length 64",
            ), observability_cursor)
        if not fsdb and not daidir:
            self.logger.try_session(
                name,
                "manager.open.rejected",
                False,
                backend=self.backend,
                launcher=self.mode,
                error_code="RESOURCE_REQUIRED",
            )
            return self._attach_observability(
                _error(
                    "RESOURCE_REQUIRED",
                    "provide fsdb or daidir",
                ),
                observability_cursor,
            )
        with self._manager_lock:
            if name in self._opening:
                return _error("SESSION_ID_EXISTS", f"session id is opening: {name}")
            if name in self.sessions:
                existing = self.sessions[name]
                existing.refresh_state()
                if existing.state == "alive" and existing.process_alive():
                    return _error("SESSION_ID_EXISTS", f"session id already exists: {name}")
                return _error(
                    "SESSION_STALE",
                    "session id exists but is stale: "
                    f"{name}; close it explicitly before opening again",
                    session_state=existing.state,
                    next_actions=[_reopen_next_action(name, self.backend)],
                )
            if name in self.tombstones:
                retired = self.tombstones[name]
                if retired.state == "closed":
                    # A confirmed-closed record no longer owns the name; keep
                    # the evidence in the lifecycle log, not as a name lock.
                    self.tombstones.pop(name, None)
                    self.logger.try_session(
                        name,
                        "manager.tombstone.retired_for_reopen",
                        True,
                        backend=self.backend,
                        launcher=self.mode,
                        session_id=retired.session_id,
                    )
                else:
                    return _error(
                        "SESSION_TOMBSTONE_EXISTS",
                        f"session tombstone exists: {name}; inspect doctor and "
                        "run kill or gc explicitly",
                        tombstone_state=retired.state,
                        next_actions=[_reopen_next_action(name, self.backend)],
                    )
            self._opening.add(name)
        try:
            job_name = None
            requested_queue = queue
            if requested_queue is None and parsed_bsub is not None and parsed_bsub.queue is not None:
                requested_queue = parsed_bsub.queue
            elif requested_queue is None and parsed_salloc is not None and parsed_salloc.partition is not None:
                requested_queue = parsed_salloc.partition
            if self.mode == "lsf":
                if requested_queue is not None:
                    actual_queue = requested_queue
                elif bsub_args is not None:
                    # Explicit bsub_args overrides XVERIF_LSF_BSUB_ARGS completely;
                    # only fall back to dedicated XVERIF_LSF_SESSION_QUEUE or default.
                    actual_queue = self.runtime.explicit_lsf_queue or "interactive"
                else:
                    actual_queue = self._session_queue
            elif self.mode == "slurm":
                if requested_queue is not None:
                    actual_queue = requested_queue
                elif salloc_args is not None:
                    # Explicit salloc_args overrides XVERIF_SLURM_SALLOC_ARGS completely;
                    # only fall back to dedicated XVERIF_SLURM_SESSION_PARTITION.
                    actual_queue = self.runtime.explicit_slurm_partition
                else:
                    actual_queue = self._session_queue
            else:
                actual_queue = None

            requested_resource = resource
            actual_resources: tuple[str, ...] = ()
            if self.mode == "lsf":
                if resource is not None:
                    actual_resources = (resource,)
                elif parsed_bsub is not None and parsed_bsub.resources:
                    actual_resources = parsed_bsub.resources
                    requested_resource = (
                        parsed_bsub.resources[0]
                        if len(parsed_bsub.resources) == 1
                        else " ".join(parsed_bsub.resources)
                    )
                elif bsub_args is not None:
                    # Explicit bsub_args replaces XVERIF_LSF_BSUB_ARGS -R values;
                    # only retain dedicated XVERIF_LSF_SESSION_RESOURCE if configured.
                    if self.runtime.explicit_lsf_resource is not None:
                        actual_resources = (self.runtime.explicit_lsf_resource,)
                elif self._session_resources:
                    actual_resources = self._session_resources
            actual_resource = (
                actual_resources[0]
                if len(actual_resources) == 1
                else (" ".join(actual_resources) if actual_resources else None)
            ) if self.mode == "lsf" else None

            actual_bsub_args = (
                format_effective_bsub_args(
                    explicit_bsub_args=bsub_args,
                    default_bsub_args=self._session_bsub_args,
                    effective_queue=actual_queue,
                    effective_resources=list(actual_resources),
                )
                if self.mode == "lsf"
                else None
            )
            actual_salloc_args = (
                format_effective_salloc_args(
                    explicit_salloc_args=salloc_args,
                    default_salloc_args=self._session_salloc_args,
                    effective_queue=actual_queue,
                )
                if self.mode == "slurm"
                else None
            )
            if self.launcher.scheduled:
                job_name = f"{self._job_prefix}_{_safe_name(self.backend)}_{_safe_name(name)}"
            if self.mode == "lsf":
                actual_wall_time = lsf_wall_time_minutes(
                    self.runtime.lsf_session_wall_time_sec
                )
                actual_wall_time_sec = self.runtime.lsf_session_wall_time_sec
            elif self.mode == "slurm":
                actual_wall_time = slurm_wall_time_minutes(
                    self.runtime.slurm_session_wall_time_sec
                )
                actual_wall_time_sec = self.runtime.slurm_session_wall_time_sec
            else:
                actual_wall_time = None
                actual_wall_time_sec = None
            try:
                self.logger.session(
                    name,
                    "manager.open.begin",
                    True,
                    backend=self.backend,
                    launcher=self.mode,
                    fsdb=fsdb,
                    daidir=daidir,
                    run_manifest=run_manifest,
                    queue=actual_queue,
                    resource=actual_resource,
                    bsub_args=actual_bsub_args,
                    salloc_args=actual_salloc_args,
                    job_name=job_name,
                    wall_time=actual_wall_time,
                )
            except StructuredLoggingError:
                with self._manager_lock:
                    self._opening.discard(name)
                return self._observability_error(
                    cursor=observability_cursor,
                    message=(
                        "session.open was not started because its manager begin "
                        "event could not be published"
                    ),
                    operation_started=False,
                )
            session_bin = self.xdebug_bin
            child_env: Optional[dict[str, str]] = None
            session_lsf_fingerprint = self.lsf_environment_fingerprint
            toolchain_info: Optional[Json] = None
            toolchain_warnings: tuple[str, ...] = ()
            try:
                toolchains_cfg = load_toolchains_config()
            except ToolchainConfigError as exc:
                with self._manager_lock:
                    self._opening.discard(name)
                self.logger.try_session(
                    name,
                    "manager.open.rejected",
                    False,
                    backend=self.backend,
                    launcher=self.mode,
                    error_code="TOOLCHAIN_CONFIG_ERROR",
                )
                return self._attach_observability(
                    _error(
                        "TOOLCHAIN_CONFIG_ERROR",
                        str(exc),
                        error_layer="toolchain_router",
                    ),
                    observability_cursor,
                )
            if toolchains_cfg is None:
                if toolchain is not None:
                    with self._manager_lock:
                        self._opening.discard(name)
                    self.logger.try_session(
                        name,
                        "manager.open.rejected",
                        False,
                        backend=self.backend,
                        launcher=self.mode,
                        error_code="TOOLCHAIN_CONFIG_REQUIRED",
                    )
                    return self._attach_observability(
                        _error(
                            "TOOLCHAIN_CONFIG_REQUIRED",
                            "explicit toolchain parameter requires XVERIF_TOOLCHAINS_CONFIG to be set",
                            error_layer="toolchain_router",
                        ),
                        observability_cursor,
                    )
            else:
                try:
                    resolved = resolve_toolchain_for_session(
                        config=toolchains_cfg,
                        backend=self.backend,
                        fsdb=(fsdb if self.backend == "xdebug" else None),
                        daidir=(daidir if self.backend == "xdebug" else None),
                        vdb=(fsdb if self.backend == "xcov" else None),
                        explicit_toolchain=toolchain,
                        allow_explicit_toolchain=allow_explicit_toolchain,
                    )
                except ToolchainResolutionError as exc:
                    with self._manager_lock:
                        self._opening.discard(name)
                    self.logger.try_session(
                        name,
                        "manager.open.rejected",
                        False,
                        backend=self.backend,
                        launcher=self.mode,
                        error_code=exc.code,
                    )
                    return self._attach_observability(
                        exc.to_error_response(),
                        observability_cursor,
                    )
                session_bin = resolved.tool_bin
                child_env = resolved.env
                toolchain_info = resolved.public_summary(verbose=True)
                toolchain_warnings = resolved.warnings
                # Only update remote_env fingerprint when SDK-free LSF env config
                # is already active; MCP LSF never forces '-env all' or remote_env.py.
                if self.mode == "lsf" and self.lsf_environment_fingerprint is not None:
                    base_keys = tuple(
                        k for k in os.environ.get("XVERIF_LSF_ENV_KEYS", "").split(",") if k
                    )
                    child_env, session_lsf_fingerprint = prepare_lsf_session_env(
                        child_env,
                        resolved.entry,
                        base_keys=base_keys,
                    )
                self.logger.try_session(
                    name,
                    "toolchain.resolved",
                    True,
                    backend=self.backend,
                    launcher=self.mode,
                    toolchain_key=resolved.key,
                    vcs_version=resolved.entry.vcs_version,
                    verdi_version=resolved.entry.verdi_version,
                    match_mode=resolved.match_mode,
                    warnings_count=len(toolchain_warnings),
                )
            if (
                "analysis_cache_max_bytes" in cache_overrides
                or "analysis_cache_hard_max_bytes" in cache_overrides
            ):
                effective_env = child_env if child_env is not None else dict(os.environ)
                effective_soft = (
                    cache_overrides["analysis_cache_max_bytes"]
                    if "analysis_cache_max_bytes" in cache_overrides
                    else _parse_strict_cache_env(
                        "XDEBUG_ANALYSIS_CACHE_MAX_BYTES",
                        _DEFAULT_ANALYSIS_CACHE_SOFT_BYTES,
                        minimum=0,
                        environ=effective_env,
                    )
                )
                effective_hard = (
                    cache_overrides["analysis_cache_hard_max_bytes"]
                    if "analysis_cache_hard_max_bytes" in cache_overrides
                    else _parse_strict_cache_env(
                        "XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES",
                        _DEFAULT_ANALYSIS_CACHE_HARD_BYTES,
                        minimum=1,
                        environ=effective_env,
                    )
                )
                if (
                    effective_soft is not None
                    and effective_hard is not None
                    and effective_soft > effective_hard
                ):
                    with self._manager_lock:
                        self._opening.discard(name)
                    bad_arg = (
                        "analysis_cache_max_bytes"
                        if "analysis_cache_max_bytes" in cache_overrides
                        else "analysis_cache_hard_max_bytes"
                    )
                    self.logger.try_session(
                        name,
                        "manager.open.rejected",
                        False,
                        backend=self.backend,
                        launcher=self.mode,
                        error_code="INVALID_ARGUMENT",
                        invalid_arg=bad_arg,
                    )
                    return self._attach_observability(_error(
                        "INVALID_ARGUMENT",
                        f"effective analysis_cache_max_bytes ({effective_soft}) must not exceed "
                        f"effective analysis_cache_hard_max_bytes ({effective_hard}); "
                        "pass both parameters together if crossing the effective soft/hard limits",
                        invalid_arg=bad_arg,
                    ), observability_cursor)
            merged_native_open_args = dict(native_open_args or {})
            merged_native_open_args.update(cache_overrides)
            session = XdebugLoopSession(
                alias=name, fsdb=fsdb, daidir=daidir,
                launcher=self.launcher, xdebug_bin=session_bin,
                requested_queue=requested_queue, requested_resource=requested_resource,
                requested_bsub_args=bsub_args, requested_salloc_args=salloc_args,
                queue=actual_queue, resource=actual_resource,
                resources=actual_resources,
                bsub_args=actual_bsub_args, salloc_args=actual_salloc_args,
                job_name=job_name, wall_time=actual_wall_time,
                wall_time_sec=actual_wall_time_sec,
                runtime=self.runtime,
                backend=self.backend, api_version=self.api_version,
                ready_protocol=self.ready_protocol,
                target_key=self.target_key,
                recovery_tool=self.recovery_tool,
                run_manifest=run_manifest, logger=self.logger,
                native_open_args=merged_native_open_args,
                native_open_request_id=native_open_request_id,
                lsf_environment_fingerprint=session_lsf_fingerprint,
                child_env=child_env,
                toolchain_info=toolchain_info,
                toolchain_warnings=toolchain_warnings,
            )
        except BaseException:
            with self._manager_lock:
                self._opening.discard(name)
            raise
        with self._manager_lock:
            self._opening_sessions[name] = session
        try:
            result = session.open()
        except BaseException:
            with self._manager_lock:
                self.tombstones[name] = session
                self._opening_sessions.pop(name, None)
                self._opening.discard(name)
            raise
        if not result.get("ok"):
            if toolchain_info is not None and isinstance(result.get("error"), dict):
                tc_err_summary = dict(toolchain_info)
                tc_err_summary.pop("tool_bin", None)
                tc_err_summary.pop("build_manifest", None)
                result["error"].setdefault("toolchain", tc_err_summary)
            if toolchain_warnings and isinstance(result.get("error"), dict):
                result["error"].setdefault("warnings", list(toolchain_warnings))
            with self._manager_lock:
                if session.state in {
                    "cleanup_partial",
                    "orphan_suspected",
                }:
                    self.tombstones[name] = session
                    result.setdefault("error", {}).setdefault(
                        "manager_record",
                        "retained_unresolved",
                    )
                self._opening_sessions.pop(name, None)
                self._opening.discard(name)
            self.logger.try_session(
                name,
                "manager.open.end",
                False,
                backend=self.backend,
                launcher=self.mode,
                response=result,
            )
            return self._attach_observability(
                result,
                observability_cursor,
            )
        if session.session_id != name:
            try:
                cleanup = session.kill()
            except BaseException:
                with self._manager_lock:
                    self.tombstones[name] = session
                    self._opening_sessions.pop(name, None)
                    self._opening.discard(name)
                raise
            result = _error(
                "BACKEND_SESSION_ID_MISMATCH",
                "backend session.open did not preserve the requested session_id",
                requested_session_id=name,
                backend_session_id=session.session_id,
                cleanup_complete=bool(cleanup.get("ok")),
                cleanup=cleanup.get("cleanup", {}),
            )
            with self._manager_lock:
                if not cleanup.get("ok"):
                    self.tombstones[name] = session
                    result.setdefault("error", {}).setdefault(
                        "manager_record",
                        "retained_unresolved",
                    )
                self._opening_sessions.pop(name, None)
                self._opening.discard(name)
            self.logger.try_session(
                name,
                "manager.open.end",
                False,
                backend=self.backend,
                launcher=self.mode,
                response=result,
            )
            return self._attach_observability(
                result,
                observability_cursor,
            )
        with self._manager_lock:
            self.sessions[name] = session
            self._opening_sessions.pop(name, None)
            self._opening.discard(name)
        self.logger.try_session(
            name,
            "manager.open.end",
            True,
            backend=self.backend,
            launcher=self.mode,
            session_id=session.session_id,
            public=session.public_json(),
        )
        open_response: Json = {"ok": True, "session": session.public_json()}
        if toolchain_warnings:
            open_response["warnings"] = list(toolchain_warnings)
        return self._attach_observability(
            open_response,
            observability_cursor,
        )

    def managed_session(self, session_id: str) -> Optional[XdebugLoopSession]:
        with self._manager_lock:
            return self.sessions.get(session_id)

    def finish_native_close(self, session_id: str) -> Json:
        """Terminate a loop after its native close response was received."""

        with self._manager_lock:
            session = self.sessions.get(session_id)
        if session is None:
            return _error("SESSION_NOT_FOUND", f"session_id not found: {session_id}")
        cleanup = session.close(force=True)
        self._evict_session(
            session,
            tombstone_state=("closed" if cleanup.get("ok") else session.state),
        )
        return cleanup

    def has_live_or_unresolved_sessions(self) -> bool:
        with self._manager_lock:
            if self.sessions or self._opening:
                return True
            return any(
                session.state not in {"closed"}
                for session in self.tombstones.values()
            )

    def query(self, session_id: Optional[str], action: str,
              args: Optional[Json] = None, output_format: str = "xout",
              **kwargs: Any) -> Any:
        observability_cursor = self.logger.failure_cursor()
        if not session_id:
            self.logger.try_session(
                "adhoc",
                "manager.query.rejected",
                False,
                backend=self.backend,
                launcher=self.mode,
                action=action,
                error_code="SESSION_REQUIRED",
            )
            return self._attach_observability(
                _error(
                    "SESSION_REQUIRED",
                    "explicit session_id is required",
                ),
                observability_cursor,
            )
        with self._manager_lock:
            s = self.sessions.get(session_id)
        if not s:
            self.logger.try_session(
                session_id,
                "manager.query.rejected",
                False,
                backend=self.backend,
                launcher=self.mode,
                action=action,
                error_code="SESSION_NOT_FOUND",
            )
            return self._attach_observability(_error(
                "SESSION_NOT_FOUND",
                f"session_id not found: {session_id}",
            ), observability_cursor)
        try:
            self.logger.session(
                s.alias,
                "manager.query.begin",
                True,
                backend=self.backend,
                launcher=self.mode,
                session_id=s.session_id,
                action=action,
            )
        except StructuredLoggingError:
            return self._observability_error(
                cursor=observability_cursor,
                message=(
                    "query was not sent because its manager begin event "
                    "could not be published"
                ),
                operation_started=False,
            )
        rsp = s.query(action=action, args=args,
                       limits=kwargs.get("limits"), output=kwargs.get("output"),
                       output_format=output_format,
                       retain_transport_envelope=bool(
                           kwargs.get("retain_transport_envelope", False)
                       ))
        if s.state in {"dead", "orphan_suspected"}:
            with self._manager_lock:
                if self.sessions.get(session_id) is s:
                    self._evict_session_locked(s)
        self.logger.try_session(
            s.alias,
            "manager.query.end",
            not (isinstance(rsp, dict) and not rsp.get("ok", True)),
            backend=self.backend,
            launcher=self.mode,
            session_id=s.session_id,
            action=action,
            response=rsp if isinstance(rsp, dict) else None,
        )
        status = self.logger.observability_status(
            observability_cursor
        )
        if not status["ok"]:
            response_error = (
                rsp.get("error")
                if isinstance(rsp, dict)
                else None
            )
            if (
                isinstance(rsp, dict)
                and isinstance(response_error, dict)
                and response_error.get("code")
                    == "OBSERVABILITY_FAILURE"
            ):
                rsp["observability"] = status
                return rsp
            result = self._observability_error(
                cursor=observability_cursor,
                message=(
                    "backend query completed, but its manager outcome could "
                    "not be fully published"
                ),
                operation_started=True,
            )
            result["error"]["backend_result"] = {
                "received": True,
                "ok": not (
                    isinstance(rsp, dict)
                    and rsp.get("ok") is False
                ),
                "output_format": output_format,
            }
            return result
        return rsp

    def close_session(
        self,
        session_id: str,
        *,
        confirm_discard_reasons: bool = False,
    ) -> Json:
        observability_cursor = self.logger.failure_cursor()
        with self._manager_lock:
            s = self.sessions.get(session_id) or self.tombstones.get(
                session_id
            )
        if not s:
            self.logger.try_session(
                session_id,
                "manager.close.rejected",
                False,
                backend=self.backend,
                launcher=self.mode,
                error_code="SESSION_NOT_FOUND",
            )
            return self._attach_observability(_error(
                "SESSION_NOT_FOUND",
                f"session_id not found: {session_id}",
            ), observability_cursor)
        old_state = s.state
        capability = lifecycle_capability(s.backend)
        if s.state == "alive":
            rsp = (
                s.close(confirm_discard_reasons=confirm_discard_reasons)
                if self.backend == "xcov"
                else s.close()
            )
        elif capability.backend_survives_loop:
            self._evict_session(s)
            return self._attach_observability(_error(
                "SESSION_CLEANUP_REQUIRED",
                "backend may outlive its loop; use session doctor and exact session kill",
                error_layer="session_manager",
                session=s.public_json(),
            ), observability_cursor)
        else:
            rsp = s.kill()
        if not rsp.get("ok", True):
            if rsp.get("session_preserved") is True:
                self.logger.try_session(
                    s.alias,
                    "manager.close.preserved",
                    False,
                    backend=self.backend,
                    launcher=self.mode,
                    session_id=s.session_id,
                    previous_state=old_state,
                    response=rsp,
                )
                return self._attach_observability(rsp, observability_cursor)
            s.state = "cleanup_partial"
            self._evict_session(s, tombstone_state=s.state)
            self.logger.try_session(
                s.alias,
                "manager.close.end",
                False,
                backend=self.backend,
                launcher=self.mode,
                session_id=s.session_id,
                previous_state=old_state,
                response=rsp,
            )
            return self._attach_observability(
                _cleanup_failure(rsp, s),
                observability_cursor,
            )
        self._evict_session(s, tombstone_state="closed")
        self.logger.try_session(
            s.alias,
            "manager.close.end",
            True,
            backend=self.backend,
            launcher=self.mode,
            session_id=s.session_id,
            previous_state=old_state,
        )
        return self._attach_observability(
            _cleanup_success(
                "close",
                s,
                rsp.get("cleanup", {}),
                previous_state=old_state,
            ),
            observability_cursor,
        )

    def list_sessions(self, include_tombstones: bool = False,
                      verbose: bool = False) -> Json:
        observability_cursor = self.logger.failure_cursor()
        with self._manager_lock:
            active_snapshot = list(self.sessions.values())
            tombstone_snapshot = (
                list(self.tombstones.values())
                if include_tombstones
                else []
            )
        rows = [
            session.public_json(verbose=verbose)
            for session in active_snapshot
        ]
        tombstones = []
        for session in tombstone_snapshot:
            row = session.public_json(verbose=verbose)
            row["tombstone"] = True
            tombstones.append(row)
        self.logger.try_server(
            "manager.list",
            True,
            backend=self.backend,
            launcher=self.mode,
            session_count=len(rows),
        )
        result: Json = {
            "ok": True,
            "summary": {"active_count": len(rows)},
            "sessions": rows,
        }
        if include_tombstones:
            result["summary"]["tombstone_count"] = len(tombstones)
            result["tombstones"] = tombstones
        return self._attach_observability(result, observability_cursor)

    def _evict_session(self, s: XdebugLoopSession,
                       tombstone_state: Optional[str] = None) -> None:
        with self._manager_lock:
            self._evict_session_locked(s, tombstone_state=tombstone_state)

    def _evict_session_locked(
        self,
        s: XdebugLoopSession,
        tombstone_state: Optional[str] = None,
    ) -> None:
        for key, value in list(self.sessions.items()):
            if value is s:
                self.sessions.pop(key, None)
        if tombstone_state:
            s.state = tombstone_state
        elif s.state == "dead" and lifecycle_capability(s.backend).backend_survives_loop:
            s.state = "orphan_suspected"
        key = _management_key(s)
        existing = self.tombstones.get(key)
        if (
            existing is not None
            and existing.state == "closed"
            and s.state != "closed"
        ):
            return
        self.tombstones[key] = s
        self.logger.try_session(
            s.alias,
            "manager.evict",
            True,
            backend=self.backend,
            launcher=self.mode,
            session_id=s.session_id,
            state=s.state,
        )

    def doctor_session(self, session_id: str, verbose: bool = False) -> Json:
        with self._manager_lock:
            s = self.sessions.get(session_id) or self.tombstones.get(
                session_id
            )
        if not s:
            return _error(
                "SESSION_NOT_FOUND",
                f"session_id not found: {session_id}",
            )
        return s.doctor(verbose=verbose)

    def kill_session(self, session_id: str) -> Json:
        observability_cursor = self.logger.failure_cursor()
        with self._manager_lock:
            s = self.sessions.get(session_id) or self.tombstones.get(
                session_id
            )
        if not s:
            return self._attach_observability(_error(
                "SESSION_NOT_FOUND",
                f"session_id not found: {session_id}",
            ), observability_cursor)
        rsp = s.kill()
        if rsp.get("ok"):
            self._evict_session(s, tombstone_state="closed")
            return self._attach_observability(
                _cleanup_success(
                    "kill",
                    s,
                    rsp.get("cleanup", {}),
                ),
                observability_cursor,
            )
        else:
            self._evict_session(s, tombstone_state=s.state)
            return self._attach_observability(
                _cleanup_failure(rsp, s),
                observability_cursor,
            )

    def gc_sessions(self, verbose: bool = False) -> Json:
        observability_cursor = self.logger.failure_cursor()
        removed = []
        retired = []
        unresolved = []
        with self._manager_lock:
            tombstone_snapshot = list(self.tombstones.values())
            session_snapshot = list(self.sessions.values())
        for s in tombstone_snapshot:
            capability = lifecycle_capability(s.backend)
            removable = s.state == "closed" or (
                s.state == "dead" and not capability.backend_survives_loop)
            if removable:
                removed.append(s.public_json(verbose=verbose))
                with self._manager_lock:
                    for key, value in list(self.tombstones.items()):
                        if value is s:
                            self.tombstones.pop(key, None)
                continue
            # Unresolved record whose own loop already exited: retry the
            # reclaim lane once per gc call so a stale generation does not
            # block the session name forever.
            if s.loop_dead_evidence() is not None:
                retry = s.kill()
                if retry.get("ok"):
                    outcome = retry.get("cleanup", {}).get("cleanup_outcome")
                    self._evict_session(s, tombstone_state="closed")
                    with self._manager_lock:
                        for key, value in list(self.tombstones.items()):
                            if value is s:
                                self.tombstones.pop(key, None)
                    record = {
                        **s.public_json(verbose=verbose),
                        "retired_outcome": outcome,
                    }
                    if outcome == "retired_unreachable":
                        retired.append(record)
                    else:
                        removed.append(record)
                    continue
            unresolved.append(s.public_json(verbose=verbose))
        for s in session_snapshot:
            if s.state == "alive" and not s.process_alive():
                capability = lifecycle_capability(s.backend)
                if capability.backend_survives_loop:
                    unresolved.append(s.public_json(verbose=verbose))
                else:
                    s.state = "closed"
                    self._evict_session(s, tombstone_state="closed")
                    removed.append(s.public_json(verbose=verbose))
                    with self._manager_lock:
                        for key, value in list(self.tombstones.items()):
                            if value is s:
                                self.tombstones.pop(key, None)
        return self._attach_observability({
            "ok": True,
            "summary": {
                "status": "gc_completed",
                "operation": "gc",
                "backend": self.backend,
                "cleanup_complete": not unresolved,
                "removed_count": len(removed),
                "retired_count": len(retired),
                "unresolved_count": len(unresolved),
            },
            "data": {
                "removed": removed,
                "retired": retired,
                "unresolved": unresolved,
            },
        }, observability_cursor)

    def session_open(self, name: str, fsdb: Optional[str] = None,
                     **kwargs: Any) -> Json:
        return self.open_session(name=name, fsdb=fsdb, **kwargs)

    def session_list(self, **kwargs: Any) -> Json:
        return self.list_sessions(**kwargs)

    def session_close(
        self,
        session_id: str,
        *,
        confirm_discard_reasons: bool = False,
    ) -> Json:
        return self.close_session(
            session_id,
            confirm_discard_reasons=confirm_discard_reasons,
        )

    def session_doctor(self, session_id: str, verbose: bool = False) -> Json:
        return self.doctor_session(session_id, verbose=verbose)

    def session_kill(self, session_id: str) -> Json:
        return self.kill_session(session_id)

    def session_gc(self, verbose: bool = False) -> Json:
        return self.gc_sessions(verbose=verbose)

    def close_all(self) -> Json:
        observability_cursor = self.logger.failure_cursor()
        closed = []
        unresolved = []
        with self._manager_lock:
            managed = list({
                id(session): session
                for session in (
                    list(self.sessions.values())
                    + list(self.tombstones.values())
                    + list(self._opening_sessions.values())
                )
            }.values())
        for s in managed:
            try:
                if s.state == "closed":
                    closed.append(s.public_json())
                    continue
                if s.state == "alive":
                    rsp = (
                        s.close(confirm_discard_reasons=True)
                        if self.backend == "xcov"
                        else s.close()
                    )
                    if not rsp.get("ok"):
                        rsp = s.kill()
                else:
                    rsp = s.kill()
                if rsp.get("ok"):
                    self._evict_session(s, tombstone_state="closed")
                    closed.append(s.public_json())
                else:
                    self._evict_session(s, tombstone_state=s.state)
                    unresolved.append(s.public_json(verbose=True))
            except Exception as exc:
                try:
                    s.abort(f"manager shutdown cleanup failed: {exc}",
                            source="manager_close_all")
                finally:
                    self._evict_session(s, tombstone_state=s.state)
                    unresolved.append(s.public_json(verbose=True))
        with self._manager_lock:
            self.sessions.clear()
        return self._attach_observability({
            "ok": not unresolved,
            "summary": {
                "closed_count": len(closed),
                "unresolved_count": len(unresolved),
            },
            "closed": closed,
            "unresolved": unresolved,
        }, observability_cursor)
