"""SDK-free UDS JSONL wrapper for xverif stateful loop sessions."""

from __future__ import annotations

import argparse
import errno
import os
import signal
import socket
import stat
import sys
import threading
import time
import uuid
from pathlib import Path
from typing import Any, Dict, Iterable, Optional

from xverif_loop.config import (
    RuntimeConfig,
    default_xcov_bin,
    default_xdebug_bin,
    lsf_wall_time_minutes,
    repo_root,
    resolve_loop_wrapper_runtime_config,
    slurm_wall_time_minutes,
)
from xverif_loop.logging import (
    StructuredLogger,
    StructuredLoggingError,
    resolve_logger,
)
from xverif_loop.json_contract import strict_json_dumps, strict_json_loads
from xverif_loop.sessions.launchers import LaunchConfig, build_launcher
from xverif_loop.sessions.scheduler import (
    active_scheduler_env_keys,
    combine_manager_config_fingerprint,
)
from xverif_loop.sessions.session_manager import McpSessionManager
from xverif_loop.toolchains import (
    ToolchainConfigError,
    ToolchainResolutionError,
    load_toolchains_config,
    prepare_lsf_session_env,
    resolve_toolchain_for_session,
    toolchains_config_fingerprint,
)
from xverif_loop.xdebug_errors import (
    forbidden_native_session_error,
    is_forbidden_native_session_action,
)

Json = Dict[str, Any]


METHOD_PARAM_CONTRACTS: dict[str, dict[str, Any]] = {
    "server.ping": {"required": {}, "optional": {}, "any_of": ()},
    "server.shutdown": {"required": {}, "optional": {}, "any_of": ()},
    "server.shutdown_if_idle": {"required": {}, "optional": {}, "any_of": ()},
    "native.request": {
        "required": {"tool": str, "request": dict, "output_format": str},
        "optional": {},
        "any_of": (),
    },
    "debug.session.open": {
        "required": {"name": str},
        "optional": {
            "fsdb": str,
            "daidir": str,
            "run_manifest": str,
            "queue": str,
            "resource": str,
            "bsub_args": str,
            "salloc_args": str,
            "toolchain": str,
            "npi_vc_cache_max_bytes": int,
            "analysis_cache_max_bytes": int,
            "analysis_cache_hard_max_bytes": int,
            "clock_edge_cache_max_bytes": int,
        },
        "any_of": ("fsdb", "daidir"),
    },
    "debug.session.list": {
        "required": {},
        "optional": {"include_tombstones": bool, "verbose": bool},
        "any_of": (),
    },
    "debug.session.doctor": {
        "required": {"session_id": str},
        "optional": {"verbose": bool},
        "any_of": (),
    },
    "debug.session.close": {
        "required": {"session_id": str},
        "optional": {"mode": str},
        "any_of": (),
    },
    "debug.session.gc": {
        "required": {}, "optional": {"verbose": bool}, "any_of": (),
    },
    "debug.query": {
        "required": {"session_id": str, "action": str},
        "optional": {
            "args": dict,
            "limits": dict,
            "output_format": str,
        },
        "any_of": (),
    },
    "cov.session.open": {
        "required": {"name": str, "vdb": str},
        "optional": {
            "run_manifest": str,
            "queue": str,
            "resource": str,
            "bsub_args": str,
            "salloc_args": str,
            "toolchain": str,
        },
        "any_of": (),
    },
    "cov.session.list": {
        "required": {},
        "optional": {"include_tombstones": bool, "verbose": bool},
        "any_of": (),
    },
    "cov.session.doctor": {
        "required": {"session_id": str},
        "optional": {"verbose": bool},
        "any_of": (),
    },
    "cov.session.close": {
        "required": {"session_id": str},
        "optional": {"confirm_discard_reasons": bool},
        "any_of": (),
    },
    "cov.session.kill": {
        "required": {"session_id": str}, "optional": {}, "any_of": (),
    },
    "cov.session.gc": {
        "required": {}, "optional": {"verbose": bool}, "any_of": (),
    },
    "cov.query": {
        "required": {"session_id": str, "action": str},
        "optional": {"args": dict, "output_format": str},
        "any_of": (),
    },
}


def _type_name(expected: type) -> str:
    return {
        bool: "boolean",
        dict: "object",
        int: "integer",
        str: "non-empty string",
    }[expected]


def validate_request_envelope(request: Any) -> tuple[str, str, Json]:
    if type(request) is not dict:
        raise TypeError("request must be a JSON object")
    required = {"id", "method", "params"}
    unexpected = sorted(set(request) - required)
    if unexpected:
        raise TypeError(
            "unexpected request fields: " + ", ".join(unexpected)
        )
    missing = sorted(required - set(request))
    if missing:
        raise TypeError(
            "missing required request fields: " + ", ".join(missing)
        )
    req_id = request["id"]
    if type(req_id) is not str or not req_id:
        raise TypeError("request.id must be a non-empty string")
    method = request["method"]
    if type(method) is not str or not method:
        raise TypeError("request.method must be a non-empty string")
    params = request["params"]
    if type(params) is not dict:
        raise TypeError("request.params must be an object")
    return req_id, method, params


def validate_method_params(method: str, params: Json) -> None:
    if type(params) is not dict:
        raise TypeError(f"params for {method} must be an object")
    contract = METHOD_PARAM_CONTRACTS.get(method)
    if contract is None:
        return
    required: dict[str, type] = contract["required"]
    optional: dict[str, type] = contract["optional"]
    allowed = set(required) | set(optional)
    unexpected = sorted(set(params) - allowed)
    if unexpected:
        raise TypeError(f"unexpected params for {method}: {', '.join(unexpected)}")
    missing = [key for key in required if key not in params]
    if missing:
        raise TypeError(f"missing required params for {method}: {', '.join(missing)}")
    for key, expected in {**required, **optional}.items():
        if key not in params:
            continue
        value = params[key]
        if type(value) is not expected or (
            expected is str and not value
        ):
            raise TypeError(
                f"param {key} for {method} must be a "
                f"{_type_name(expected)}"
            )
    if (
        "output_format" in params
        and params["output_format"] not in {"json", "xout", "envelope"}
    ):
        raise TypeError(
            f"param output_format for {method} must be one of: "
            "json, xout, envelope"
        )
    any_of = contract["any_of"]
    if any_of and not any(key in params for key in any_of):
        raise TypeError(f"provide one of for {method}: {', '.join(any_of)}")


def default_socket_path() -> str:
    test_tmp = os.environ.get("XVERIF_TEST_TMPDIR")
    default_root = Path(test_tmp) if test_tmp else Path.home() / ".xverif" / "loop-wrapper"
    return os.environ.get(
        "XVERIF_LOOP_SOCKET",
        str(default_root / f"xverif-loop-{os.getuid()}.sock"),
    )


def _error(code: str, message: str, **extra: Any) -> Json:
    err: Json = {"code": code, "message": message}
    err.update(extra)
    return {"ok": False, "error": err}


def _response(req_id: Any, result: Any) -> Json:
    if isinstance(result, dict) and result.get("ok") is False and isinstance(result.get("error"), dict):
        return {"id": req_id, "ok": False, "error": result["error"]}
    return {"id": req_id, "ok": True, "result": result}


def _observability_failure_response(
    req_id: Any,
    *,
    logger: StructuredLogger,
    cursor: int,
    operation_started: bool,
    backend_result: Optional[Json] = None,
) -> Json:
    error: Json = {
        "code": "OBSERVABILITY_FAILURE",
        "message": (
            "request processing completed, but its outcome could not be "
            "fully published"
            if operation_started
            else
            "request processing was not started because its begin event "
            "could not be published"
        ),
        "operation_started": operation_started,
        "observability": logger.observability_status(cursor),
    }
    if backend_result is not None:
        error["backend_result"] = {
            "received": True,
            "ok": backend_result.get("ok") is True,
        }
    return {"id": req_id, "ok": False, "error": error}


class LoopWrapperService:
    def __init__(
        self,
        *,
        mode: Optional[str] = None,
        xdebug_bin: Optional[str] = None,
        xcov_bin: Optional[str] = None,
        startup_timeout_sec: Optional[float] = None,
        request_timeout_sec: Optional[float] = None,
        runtime: RuntimeConfig | None = None,
        logger: StructuredLogger | None = None,
        sdk_free_lsf_manager: bool = False,
        sdk_free_scheduler_manager: bool | None = None,
    ) -> None:
        self.runtime = (
            runtime or resolve_loop_wrapper_runtime_config()
        ).with_overrides(
            backend=mode,
            startup_timeout_sec=startup_timeout_sec,
            request_timeout_sec=request_timeout_sec,
        )
        self.logger = logger or resolve_logger(self.runtime)
        self.mode = self.runtime.backend
        scheduler_manager = (
            sdk_free_lsf_manager
            if sdk_free_scheduler_manager is None
            else sdk_free_scheduler_manager
        )
        self.sdk_free_scheduler_manager = scheduler_manager
        self.sdk_free_lsf_manager = scheduler_manager
        lsf_environment_fingerprint = (
            os.environ.get("XVERIF_LSF_ENV_FINGERPRINT")
            if scheduler_manager and self.mode == "lsf"
            else None
        )
        self.debug = McpSessionManager(
            runtime=self.runtime,
            xdebug_bin=xdebug_bin or default_xdebug_bin(),
            backend="xdebug",
            api_version="xdebug.v1",
            ready_protocol="xdebug-stdio-loop",
            target_key="fsdb",
            recovery_tool="debug.session.open",
            logger=self.logger,
            lsf_environment_fingerprint=lsf_environment_fingerprint,
        )
        self.cov = McpSessionManager(
            runtime=self.runtime,
            xdebug_bin=xcov_bin or default_xcov_bin(),
            backend="xcov",
            api_version="xcov.v1",
            ready_protocol="xcov-stdio-loop",
            target_key="vdb",
            recovery_tool="cov.session.open",
            logger=self.logger,
            lsf_environment_fingerprint=lsf_environment_fingerprint,
        )
        self.logger.server("wrapper.service.init", True, launcher=self.mode)
        lsf_cfg_fp = (
            os.environ.get("XVERIF_LSF_CLI_CONFIG_FINGERPRINT")
            if scheduler_manager and self.mode == "lsf"
            else None
        )
        tc_fp = None
        if scheduler_manager:
            tc_fp = toolchains_config_fingerprint()
        self.config_fingerprint = (
            combine_manager_config_fingerprint(
                backend=self.mode,
                lsf_config_fp=lsf_cfg_fp,
                toolchains_fp=tc_fp,
            )
            if scheduler_manager
            else None
        )
        if scheduler_manager and self.config_fingerprint is not None:
            event_name = (
                "sdk_free.lsf_environment.loaded"
                if self.mode == "lsf"
                else f"sdk_free.{self.mode}_environment.loaded"
            )
            if self.mode == "lsf":
                loaded_config_path = os.environ.get("XVERIF_LSF_CLI_LOADED_CONFIG_PATH")
                var_names = [
                    name
                    for name in os.environ.get("XVERIF_LSF_ENV_KEYS", "").split(",")
                    if name
                ]
            else:
                loaded_config_path = None
                var_names = active_scheduler_env_keys(self.mode)
            self.logger.server(
                event_name,
                True,
                config_path=loaded_config_path,
                variable_names=var_names,
                config_fingerprint=self.config_fingerprint,
            )

    def dispatch(self, request: Any) -> Json:
        req_id = (
            request.get("id")
            if type(request) is dict
            and type(request.get("id")) is str
            else None
        )
        try:
            req_id, method, params = validate_request_envelope(request)
        except TypeError as exc:
            return {"id": req_id, **_error("INVALID_REQUEST", str(exc))}
        try:
            validate_method_params(method, params)
            result = self._dispatch_method(method, params)
        except TypeError as exc:
            return {"id": req_id, **_error("INVALID_PARAMS", str(exc))}
        except Exception as exc:
            return {"id": req_id, **_error("INTERNAL_ERROR", str(exc))}
        return _response(req_id, result)

    def _dispatch_method(self, method: str, params: Json) -> Any:
        if method == "server.ping":
            result = {
                "ok": True,
                "pong": True,
                "mode": self.mode,
            }
            if self.sdk_free_scheduler_manager:
                result.update({
                    "config_fingerprint": self.config_fingerprint,
                    "has_live_or_unresolved_sessions": self.has_live_or_unresolved_sessions(),
                })
            return result
        if method == "server.shutdown":
            return {"ok": True, "shutdown": True}
        if method == "server.shutdown_if_idle" and self.sdk_free_scheduler_manager:
            if self.has_live_or_unresolved_sessions():
                return _error(
                    "CONFIG_MISMATCH",
                    f"active SDK-free {self.mode.upper()} sessions use a different environment config",
                )
            return {"ok": True, "shutdown": True}
        if method == "native.request":
            return {
                "ok": True,
                "transport": self._dispatch_native_request(
                    tool=_required_str(params, "tool"),
                    request=params["request"],
                    output_format=_required_str(params, "output_format"),
                ),
            }
        if method == "debug.session.open":
            name = _required_str(params, "name")
            return self.debug.open_session(
                name=name,
                fsdb=params.get("fsdb"),
                daidir=params.get("daidir"),
                run_manifest=params.get("run_manifest"),
                queue=params.get("queue"),
                resource=params.get("resource"),
                bsub_args=params.get("bsub_args"),
                salloc_args=params.get("salloc_args"),
                toolchain=params.get("toolchain"),
                npi_vc_cache_max_bytes=params.get("npi_vc_cache_max_bytes"),
                analysis_cache_max_bytes=params.get("analysis_cache_max_bytes"),
                analysis_cache_hard_max_bytes=params.get("analysis_cache_hard_max_bytes"),
                clock_edge_cache_max_bytes=params.get("clock_edge_cache_max_bytes"),
            )
        if method == "debug.session.list":
            return self.debug.list_sessions(
                include_tombstones=params.get("include_tombstones", False),
                verbose=params.get("verbose", False),
            )
        if method == "debug.session.doctor":
            return self.debug.doctor_session(
                _required_str(params, "session_id"),
                verbose=params.get("verbose", False),
            )
        if method == "debug.session.close":
            session_id = _required_str(params, "session_id")
            if session_id == "all":
                return _error(
                    "INVALID_ARGUMENT",
                    "all is not supported; provide one exact session_id",
                )
            mode = params.get("mode", "graceful")
            if mode not in {"graceful", "force"}:
                return _error(
                    "INVALID_ARGUMENT",
                    "mode must be graceful or force",
                )
            return (
                self.debug.kill_session(session_id)
                if mode == "force"
                else self.debug.close_session(session_id)
            )
        if method == "debug.session.gc":
            return self.debug.gc_sessions(
                verbose=params.get("verbose", False)
            )
        if method == "debug.query":
            action = _required_str(params, "action")
            if is_forbidden_native_session_action(action):
                return forbidden_native_session_error(action)
            return self.debug.query(
                session_id=_required_str(params, "session_id"),
                action=action,
                args=params["args"] if "args" in params else {},
                limits=params.get("limits"),
                output_format=params.get("output_format", "xout"),
            )
        if method == "cov.session.open":
            return self.cov.open_session(
                name=_required_str(params, "name"),
                fsdb=_required_str(params, "vdb"),
                run_manifest=params.get("run_manifest"),
                queue=params.get("queue"),
                resource=params.get("resource"),
                bsub_args=params.get("bsub_args"),
                salloc_args=params.get("salloc_args"),
                toolchain=params.get("toolchain"),
            )
        if method == "cov.session.list":
            return self.cov.list_sessions(
                include_tombstones=params.get("include_tombstones", False),
                verbose=params.get("verbose", False),
            )
        if method == "cov.session.doctor":
            return self.cov.doctor_session(
                _required_str(params, "session_id"),
                verbose=params.get("verbose", False),
            )
        if method == "cov.session.close":
            return self.cov.close_session(
                _required_str(params, "session_id"),
                confirm_discard_reasons=params.get(
                    "confirm_discard_reasons", False
                ),
            )
        if method == "cov.session.kill":
            session_id = _required_str(params, "session_id")
            if session_id == "all":
                return _error(
                    "INVALID_ARGUMENT",
                    "all is not supported; provide one exact session_id",
                )
            return self.cov.kill_session(session_id)
        if method == "cov.session.gc":
            return self.cov.gc_sessions(
                verbose=params.get("verbose", False)
            )
        if method == "cov.query":
            action = _required_str(params, "action")
            if is_forbidden_native_session_action(action):
                return forbidden_native_session_error(action, backend="cov")
            return self.cov.query(
                session_id=_required_str(params, "session_id"),
                action=action,
                args=params["args"] if "args" in params else {},
                output_format=params.get("output_format", "xout"),
            )
        return _error("UNKNOWN_METHOD", f"unsupported method: {method}")

    def _manager_for_tool(self, tool: str) -> McpSessionManager:
        if tool == "xdebug":
            return self.debug
        if tool == "xcov":
            return self.cov
        raise TypeError("native.request tool must be xdebug or xcov")

    def _transport_error(
        self,
        *,
        tool: str,
        request: Json,
        error: Json,
    ) -> Json:
        payload = {
            "api_version": request.get(
                "api_version", "xdebug.v1" if tool == "xdebug" else "xcov.v1"
            ),
            "ok": False,
            "action": request.get("action", ""),
            "error": error,
        }
        return {
            "ok": False,
            "payload_format": "json",
            "json": payload,
            "error": error,
        }

    def _dispatch_native_request(
        self,
        *,
        tool: str,
        request: Json,
        output_format: str,
    ) -> Json:
        if output_format not in {"json", "xout"}:
            raise TypeError("native.request output_format must be json or xout")
        manager = self._manager_for_tool(tool)
        action = request.get("action")
        if not isinstance(action, str) or not action:
            return self._transient_native_request(tool, request, output_format)
        target = request.get("target") if isinstance(request.get("target"), dict) else {}
        args = request.get("args") if isinstance(request.get("args"), dict) else {}
        open_action = "session.open"
        if action == open_action:
            name = args.get("name")
            if not isinstance(name, str) or not name:
                return self._transient_native_request(tool, request, output_format)
            scheduler_keys = ("queue", "resource", "bsub_args", "salloc_args")
            cache_keys = (
                "npi_vc_cache_max_bytes",
                "analysis_cache_max_bytes",
                "analysis_cache_hard_max_bytes",
                "clock_edge_cache_max_bytes",
            )
            for key in scheduler_keys:
                if key in args and args[key] is None:
                    return self._transport_error(
                        tool=tool,
                        request=request,
                        error={
                            "code": "INVALID_SCHEDULER_OPTION",
                            "message": f"{key} must be a non-empty string, not null",
                            "option": key,
                        },
                    )
            for key in cache_keys:
                if key in args and args[key] is None:
                    return self._transport_error(
                        tool=tool,
                        request=request,
                        error={
                            "code": "INVALID_ARGUMENT",
                            "message": f"{key} must be an integer (omit when unused; null is not allowed)",
                            "invalid_arg": key,
                        },
                    )
            scheduler_and_cache_keys = set(scheduler_keys) | set(cache_keys)
            cleaned_native_args = {
                k: v for k, v in args.items() if k not in scheduler_and_cache_keys
            }
            open_result = manager.open_session(
                name=name,
                fsdb=(target.get("fsdb") if tool == "xdebug" else target.get("vdb")),
                daidir=(target.get("daidir") if tool == "xdebug" else None),
                queue=args.get("queue"),
                resource=args.get("resource"),
                bsub_args=args.get("bsub_args"),
                salloc_args=args.get("salloc_args"),
                run_manifest=target.get("run_manifest"),
                npi_vc_cache_max_bytes=args.get("npi_vc_cache_max_bytes"),
                analysis_cache_max_bytes=args.get("analysis_cache_max_bytes"),
                analysis_cache_hard_max_bytes=args.get("analysis_cache_hard_max_bytes"),
                clock_edge_cache_max_bytes=args.get("clock_edge_cache_max_bytes"),
                allow_explicit_toolchain=False,
                native_open_args=cleaned_native_args,
                native_open_request_id=(
                    request.get("request_id")
                    if isinstance(request.get("request_id"), str)
                    else None
                ),
            )
            if not open_result.get("ok"):
                err_obj = open_result.get("error", {
                    "code": "SESSION_OPEN_FAILED",
                    "message": "managed session open failed",
                })
                err_transport = self._transport_error(
                    tool=tool,
                    request=request,
                    error=err_obj,
                )
                if isinstance(err_obj, dict) and err_obj.get("warnings"):
                    err_transport["warnings"] = list(err_obj["warnings"])
                return err_transport
            session = manager.managed_session(name)
            transport = session.last_open_transport() if session else None
            if transport is None:
                return self._transport_error(
                    tool=tool,
                    request=request,
                    error={
                        "code": "BACKEND_RESPONSE_MISSING",
                        "message": "native session.open response is unavailable",
                    },
                )
            if session is not None and session.toolchain_warnings:
                transport = dict(transport)
                transport["warnings"] = list(session.toolchain_warnings)
            return transport

        session_id = target.get("session_id")
        if isinstance(session_id, str) and session_id:
            session = manager.managed_session(session_id)
            if session is None:
                return self._transport_error(
                    tool=tool,
                    request=request,
                    error={
                        "code": "SESSION_NOT_FOUND",
                        "message": f"session_id not found: {session_id}",
                    },
                )
            try:
                transport = session.request_native(request, output_format)
            except Exception as exc:
                return self._transport_error(
                    tool=tool,
                    request=request,
                    error={
                        "code": "SESSION_LOST",
                        "message": f"stdio-loop request failed: {exc}",
                    },
                )
            if action == "session.close" and transport.get("ok"):
                cleanup = manager.finish_native_close(session_id)
                if not cleanup.get("ok"):
                    return self._transport_error(
                        tool=tool,
                        request=request,
                        error={
                            "code": "SESSION_CLEANUP_PARTIAL_FAILURE",
                            "message": "native close succeeded but LSF cleanup failed",
                        },
                    )
            return transport
        return self._transient_native_request(tool, request, output_format)

    def _transient_native_request(
        self,
        tool: str,
        request: Json,
        output_format: str,
    ) -> Json:
        backend = tool
        tool_bin = default_xdebug_bin() if tool == "xdebug" else default_xcov_bin()
        child_env: Optional[dict[str, str]] = None
        lsf_fp = (
            os.environ.get("XVERIF_LSF_ENV_FINGERPRINT")
            if self.sdk_free_scheduler_manager and self.runtime.backend == "lsf"
            else None
        )
        transient_warnings: tuple[str, ...] = ()
        try:
            toolchains_cfg = load_toolchains_config()
        except ToolchainConfigError as exc:
            return self._transport_error(
                tool=tool,
                request=request,
                error={
                    "code": "TOOLCHAIN_CONFIG_ERROR",
                    "message": str(exc),
                    "error_layer": "toolchain_router",
                },
            )
        if toolchains_cfg is not None:
            target = request.get("target") if isinstance(request.get("target"), dict) else {}
            try:
                resolved = resolve_toolchain_for_session(
                    config=toolchains_cfg,
                    backend=backend,
                    fsdb=(target.get("fsdb") if backend == "xdebug" else None),
                    daidir=(target.get("daidir") if backend == "xdebug" else None),
                    vdb=(target.get("vdb") if backend == "xcov" else None),
                    allow_explicit_toolchain=False,
                )
            except ToolchainResolutionError as exc:
                err_obj = exc.to_error_response()["error"]
                err_transport = self._transport_error(
                    tool=tool,
                    request=request,
                    error=err_obj,
                )
                if err_obj.get("warnings"):
                    err_transport["warnings"] = list(err_obj["warnings"])
                return err_transport
            tool_bin = resolved.tool_bin
            child_env = resolved.env
            transient_warnings = resolved.warnings
            if self.runtime.backend == "lsf" and lsf_fp is not None:
                base_keys = tuple(
                    k for k in os.environ.get("XVERIF_LSF_ENV_KEYS", "").split(",") if k
                )
                child_env, lsf_fp = prepare_lsf_session_env(
                    child_env,
                    resolved.entry,
                    base_keys=base_keys,
                )
        launcher = build_launcher(self.runtime)
        alias = f"adhoc_{tool}_{uuid.uuid4().hex[:12]}"
        cfg = LaunchConfig(
            alias=alias,
            xdebug_bin=tool_bin,
            tool_bin=tool_bin,
            runtime=self.runtime,
            backend=backend,
            queue=(
                self.runtime.session_queue
                if self.runtime.backend == "lsf"
                else self.runtime.slurm_session_partition
            ),
            resource=(
                self.runtime.session_resource
                if self.runtime.backend == "lsf"
                else None
            ),
            resources=(
                self.runtime.session_resources
                if self.runtime.backend == "lsf"
                else ()
            ),
            job_name=f"xverif_{alias}",
            wall_time=(
                lsf_wall_time_minutes(self.runtime.lsf_session_wall_time_sec)
                if self.runtime.backend == "lsf"
                else slurm_wall_time_minutes(
                    self.runtime.slurm_session_wall_time_sec
                )
            ),
            startup_timeout_sec=self.runtime.startup_timeout_sec,
            logger=self.logger,
            lsf_environment_fingerprint=lsf_fp,
            env=child_env,
        )
        handle = None
        cleanup: Json = {"status": "not_attempted"}
        response: Json
        try:
            handle = launcher.start(cfg)
            ready_protocol = (
                "xdebug-stdio-loop" if tool == "xdebug" else "xcov-stdio-loop"
            )
            handle.wait_ready(ready_protocol, self.runtime.startup_timeout_sec)
            native = dict(request)
            if not native.get("request_id"):
                native["request_id"] = f"req-{alias}"
            if tool in {"xdebug", "xcov"}:
                native["payload_format"] = output_format
            transport = handle.request(
                native,
                timeout_sec=self.runtime.request_timeout_sec,
            )
            quit_request = {
                "request_id": f"quit-{alias}",
                "api_version": "xdebug.v1" if tool == "xdebug" else "xcov.v1",
                "action": "stdio.quit",
            }
            try:
                handle.request(
                    quit_request,
                    timeout_sec=max(0.1, self.runtime.close_timeout_sec / 2),
                )
            except Exception:
                pass
            response = transport
        except Exception as exc:
            if "LSF_ENV_MISMATCH" in str(exc):
                error_code = "LSF_ENV_MISMATCH"
            elif self.runtime.backend == "slurm":
                error_code = "SLURM_STDIO_LOOP_FAILED"
            else:
                error_code = "LSF_STDIO_LOOP_FAILED"
            response = self._transport_error(
                tool=tool,
                request=request,
                error={
                    "code": error_code,
                    "message": (
                        f"temporary {self.runtime.backend} stdio-loop failed: {exc}"
                    ),
                },
            )
        finally:
            if handle is not None:
                try:
                    termination = launcher.terminate(handle)
                    cleanup = {
                        "status": "confirmed",
                        "scheduler": termination.get(
                            "scheduler",
                            {"status": "not_applicable"},
                        ),
                    }
                except Exception as exc:
                    cleanup = {
                        "status": "failed",
                        "error_type": type(exc).__name__,
                    }
                    self.logger.try_lsf(
                        alias,
                        "transient.terminate.failed",
                        False,
                        error_type=type(exc).__name__,
                    )
        if cleanup.get("status") == "failed":
            error = response.get("error")
            if isinstance(error, dict):
                error["cleanup"] = cleanup
        if transient_warnings and isinstance(response, dict):
            response = dict(response)
            response["warnings"] = list(transient_warnings)
        return response

    def has_live_or_unresolved_sessions(self) -> bool:
        return (
            self.debug.has_live_or_unresolved_sessions()
            or self.cov.has_live_or_unresolved_sessions()
        )

    def close_all(self) -> None:
        self.debug.close_all()
        self.cov.close_all()


class LoopWrapperServer:
    def __init__(
        self,
        socket_path: str,
        service: Optional[LoopWrapperService] = None,
        *,
        ready_fd: Optional[int] = None,
        idle_timeout_sec: Optional[float] = None,
    ) -> None:
        self.socket_path = socket_path
        self.service = service or LoopWrapperService()
        self.logger = self.service.logger
        self._stop = threading.Event()
        self._server_socket: Optional[socket.socket] = None
        self._threads: list[threading.Thread] = []
        self._created_socket = False
        self._ready = threading.Event()
        self._startup_finished = threading.Event()
        self._startup_error: Optional[BaseException] = None
        self._ready_fd = ready_fd
        self._idle_timeout_sec = idle_timeout_sec
        self._last_activity = time.monotonic()
        self._active_requests = 0
        self._activity_lock = threading.Lock()
        self._previous_handlers: dict[int, Any] = {}
        self._watchdog_lock = threading.Lock()
        self._watchdog_started = False
        self._signal_number: Optional[int] = None
        self._signal_wakeup_fd: Optional[int] = None

    def shutdown_budget_sec(self) -> float:
        """Bound how long a signal-driven cleanup may delay process exit."""

        runtime = self.service.runtime
        cancel_timeout_sec = max(
            float(runtime.bkill_timeout_sec),
            float(getattr(runtime, "scancel_timeout_sec", 0.0)),
        )
        return min(
            300.0,
            max(
                5.0,
                float(runtime.close_timeout_sec) + cancel_timeout_sec,
            ),
        )

    def install_signal_handlers(self) -> None:
        """Stop the accept loop on SIGTERM/SIGINT so cleanup always runs.

        Without this the default signal action kills the manager without
        running ``_shutdown_cleanup``, leaving its LSF jobs behind.
        """

        if threading.current_thread() is not threading.main_thread():
            return

        if self._signal_wakeup_fd is None:
            read_fd, write_fd = os.pipe()
            os.set_blocking(write_fd, False)
            self._signal_wakeup_fd = write_fd

            def _watch_signals() -> None:
                try:
                    while True:
                        try:
                            data = os.read(read_fd, 1)
                        except InterruptedError:
                            continue
                        except OSError:
                            return
                        if not data:
                            return
                        signum = int(data[0])
                        self._signal_number = None
                        self.logger.try_uds(
                            "uds.shutdown.signal",
                            True,
                            signal=signum,
                        )
                        self._start_exit_watchdog(signum)
                        self._stop.set()
                        return
                finally:
                    try:
                        os.close(read_fd)
                    except OSError:
                        pass

            threading.Thread(
                target=_watch_signals,
                name="xverif-loop-signal-watch",
                daemon=True,
            ).start()

        wakeup_fd = self._signal_wakeup_fd

        def _on_signal(signum, frame):  # type: ignore[no-untyped-def]
            del frame
            # 信号处理器只记录信号编号并写无锁 self-pipe；
            # 日志与清理在主循环/watcher 线程执行，避免清理期信号盲区。
            self._signal_number = int(signum)
            try:
                os.write(wakeup_fd, bytes((int(signum) & 0xFF,)))
            except OSError:
                pass

        for signum in (signal.SIGTERM, signal.SIGINT):
            try:
                self._previous_handlers[signum] = signal.signal(
                    signum,
                    _on_signal,
                )
            except (ValueError, OSError):
                continue

    def _start_exit_watchdog(self, signum: int) -> None:
        with self._watchdog_lock:
            if self._watchdog_started:
                return
            self._watchdog_started = True

        def _watchdog() -> None:
            budget = self.shutdown_budget_sec()
            time.sleep(budget)
            # Avoid acquiring logger locks directly on the watchdog thread so
            # a blocked logger cannot prevent os._exit().
            timeout_logger = threading.Thread(
                target=self.logger.try_uds,
                args=("uds.shutdown.timeout", False),
                kwargs={"signal": signum, "budget_sec": budget},
                name="xverif-loop-shutdown-timeout-log",
                daemon=True,
            )
            timeout_logger.start()
            timeout_logger.join(1.0)
            os._exit(128 + int(signum))

        threading.Thread(
            target=_watchdog,
            name="xverif-loop-shutdown",
            daemon=True,
        ).start()

    def wait_until_ready(self, timeout_sec: float) -> None:
        if not self._startup_finished.wait(timeout_sec):
            raise TimeoutError(
                f"loop wrapper server did not finish startup within {timeout_sec} seconds")
        if self._startup_error is not None:
            raise RuntimeError(
                f"loop wrapper server startup failed: {self._startup_error}") from self._startup_error
        if not self._ready.is_set():
            raise RuntimeError("loop wrapper server startup finished without becoming ready")

    def serve_forever(self) -> None:
        self.install_signal_handlers()
        path = Path(self.socket_path)
        path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        if not path.parent.is_symlink():
            try:
                parent_stat = path.parent.stat()
            except OSError:
                parent_stat = None
            if (
                parent_stat is not None
                and stat.S_ISDIR(parent_stat.st_mode)
                and parent_stat.st_uid == os.getuid()
            ):
                os.chmod(path.parent, 0o700)
        try:
            if path.exists() or path.is_symlink():
                info = path.lstat()
                if not stat.S_ISSOCK(info.st_mode) or info.st_uid != os.getuid():
                    raise RuntimeError("SOCKET_PATH_UNSAFE")
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as probe:
                    probe.settimeout(0.2)
                    probe.connect(self.socket_path)
                raise RuntimeError("SOCKET_PATH_UNSAFE")
        except ConnectionRefusedError:
            path.unlink()
        except FileNotFoundError:
            pass
        except Exception as exc:
            self._startup_error = exc
            self._startup_finished.set()
            raise
        try:
            self.logger.uds(
                "uds.listen.begin",
                True,
                socket_path=self.socket_path,
            )
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as srv:
                self._server_socket = srv
                old_umask = os.umask(0o177)
                try:
                    srv.bind(self.socket_path)
                finally:
                    os.umask(old_umask)
                self._created_socket = True
                srv.listen()
                srv.settimeout(0.2)
                self.logger.uds(
                    "uds.listen.ready",
                    True,
                    socket_path=self.socket_path,
                )
                self._last_activity = time.monotonic()
                self._ready.set()
                self._startup_finished.set()
                if self._ready_fd is not None:
                    os.write(self._ready_fd, b"READY\n")
                    os.close(self._ready_fd)
                    self._ready_fd = None
                consecutive_accept_errors = 0
                while not self._stop.is_set():
                    if self._signal_number is not None:
                        signum = self._signal_number
                        self._signal_number = None
                        self.logger.try_uds(
                            "uds.shutdown.signal",
                            True,
                            signal=signum,
                        )
                        self._start_exit_watchdog(signum)
                        self._stop.set()
                        break
                    self._prune_finished_threads()
                    try:
                        conn, _ = srv.accept()
                    except socket.timeout:
                        consecutive_accept_errors = 0
                        if (
                            self._idle_timeout_sec is not None
                            and time.monotonic() - self._last_activity
                            >= self._idle_timeout_sec
                            and self._active_request_count() == 0
                            and not self.service.has_live_or_unresolved_sessions()
                        ):
                            self._stop.set()
                        continue
                    except OSError as exc:
                        if self._stop.is_set():
                            break
                        self.logger.try_uds(
                            "uds.accept.failed",
                            False,
                            error_type=type(exc).__name__,
                            errno=exc.errno,
                        )
                        if exc.errno in (
                            errno.EBADF,
                            errno.EINVAL,
                            errno.ENOTSOCK,
                        ):
                            self._stop.set()
                            break
                        consecutive_accept_errors += 1
                        if consecutive_accept_errors >= 16:
                            self._stop.set()
                            break
                        time.sleep(min(0.05 * consecutive_accept_errors, 0.5))
                        continue
                    consecutive_accept_errors = 0
                    accept_cursor = self.logger.failure_cursor()
                    accept_failure = self.logger.try_uds(
                        "uds.accept",
                        True,
                    )
                    thread = threading.Thread(
                        target=self._handle_client,
                        args=(
                            conn,
                            accept_cursor
                            if accept_failure is not None
                            else None,
                        ),
                        daemon=True,
                    )
                    self._threads.append(thread)
                    thread.start()
        except Exception as exc:
            if not self._startup_finished.is_set():
                self._startup_error = exc
                self._startup_finished.set()
            raise
        finally:
            self._server_socket = None
            self._shutdown_cleanup()

    def shutdown(self) -> None:
        self._stop.set()
        sock = self._server_socket
        if sock is not None:
            try:
                sock.close()
            except OSError:
                pass
        if self._created_socket:
            try:
                Path(self.socket_path).unlink()
            except FileNotFoundError:
                pass
            self._created_socket = False

    def _request_begin(self) -> None:
        with self._activity_lock:
            self._active_requests += 1

    def _request_end(self) -> None:
        with self._activity_lock:
            if self._active_requests > 0:
                self._active_requests -= 1

    def _active_request_count(self) -> int:
        with self._activity_lock:
            return self._active_requests

    def _prune_finished_threads(self) -> None:
        self._threads = [
            thread for thread in self._threads if thread.is_alive()
        ]

    def _handle_client(
        self,
        conn: socket.socket,
        inherited_observability_cursor: Optional[int] = None,
    ) -> None:
        with conn:
            with (
                conn.makefile("r", encoding="utf-8") as reader,
                conn.makefile("w", encoding="utf-8") as writer,
            ):
                for raw in reader:
                    line = raw.strip()
                    if not line:
                        continue
                    observability_cursor = (
                        inherited_observability_cursor
                        if inherited_observability_cursor is not None
                        else self.logger.failure_cursor()
                    )
                    inherited_observability_cursor = None
                    t0 = time.monotonic()
                    try:
                        request = strict_json_loads(line)
                    except Exception as exc:
                        self.logger.try_uds(
                            "uds.request.invalid_json",
                            False,
                            error_type=type(exc).__name__,
                            input_length=len(line),
                        )
                        response = {
                            "id": None,
                            **_error(
                                "INVALID_JSON",
                                "request must be one strict JSON object",
                            ),
                        }
                        if not self.logger.observability_status(
                            observability_cursor
                        )["ok"]:
                            response = _observability_failure_response(
                                None,
                                logger=self.logger,
                                cursor=observability_cursor,
                                operation_started=False,
                            )
                        self._write_response(writer, response)
                        continue
                    req_id = (
                        request.get("id")
                        if type(request) is dict
                        and type(request.get("id")) is str
                        and request.get("id")
                        else None
                    )
                    self._last_activity = time.monotonic()
                    self._request_begin()
                    try:
                        method = (
                            request.get("method")
                            if type(request) is dict
                            and type(request.get("method")) is str
                            else None
                        )
                        try:
                            self.logger.uds(
                                "uds.request.begin",
                                True,
                                request_id=req_id,
                                method=method,
                            )
                        except StructuredLoggingError:
                            self._write_response(
                                writer,
                                _observability_failure_response(
                                    req_id,
                                    logger=self.logger,
                                    cursor=observability_cursor,
                                    operation_started=False,
                                ),
                            )
                            self._last_activity = time.monotonic()
                            continue
                        rsp = self.service.dispatch(request)
                        if (
                            method in {"server.shutdown", "server.shutdown_if_idle"}
                            and rsp.get("ok") is True
                        ):
                            self.logger.try_uds(
                                "uds.shutdown.begin",
                                True,
                                request_id=req_id,
                            )
                            self.shutdown()
                            self.logger.try_uds(
                                "uds.shutdown.end",
                                True,
                                request_id=req_id,
                            )
                            self.logger.try_uds(
                                "uds.request.end",
                                True,
                                request_id=req_id,
                                method=method,
                                elapsed_ms=int(
                                    (time.monotonic() - t0) * 1000
                                ),
                            )
                            if not self.logger.observability_status(
                                observability_cursor
                            )["ok"]:
                                rsp = _observability_failure_response(
                                    req_id,
                                    logger=self.logger,
                                    cursor=observability_cursor,
                                    operation_started=True,
                                    backend_result=rsp,
                                )
                            self._write_response(writer, rsp)
                            break
                        self.logger.try_uds(
                            "uds.request.end",
                            rsp.get("ok") is True,
                            request_id=req_id,
                            method=method,
                            elapsed_ms=int((time.monotonic() - t0) * 1000),
                        )
                        if not self.logger.observability_status(
                            observability_cursor
                        )["ok"]:
                            rsp = _observability_failure_response(
                                req_id,
                                logger=self.logger,
                                cursor=observability_cursor,
                                operation_started=True,
                                backend_result=rsp,
                            )
                        self._write_response(writer, rsp)
                        self._last_activity = time.monotonic()
                    finally:
                        self._request_end()

    def _write_response(self, writer: Any, response: Json) -> None:
        try:
            writer.write(
                strict_json_dumps(
                    response,
                    ensure_ascii=False,
                    separators=(",", ":"),
                )
                + "\n"
            )
            writer.flush()
        except (OSError, TypeError, ValueError) as exc:
            self.logger.try_uds(
                "uds.response.write_failed",
                False,
                error_type=type(exc).__name__,
            )

    def _shutdown_cleanup(self) -> None:
        self.logger.try_uds(
            "uds.shutdown.cleanup.begin",
            True,
            socket_path=self.socket_path,
        )
        try:
            self.service.close_all()
        except Exception as exc:
            self.logger.try_uds(
                "uds.shutdown.cleanup_failed",
                False,
                error_type=type(exc).__name__,
            )
        finally:
            if self._created_socket:
                try:
                    Path(self.socket_path).unlink()
                except FileNotFoundError:
                    pass
            wakeup_fd, self._signal_wakeup_fd = self._signal_wakeup_fd, None
            if wakeup_fd is not None:
                try:
                    os.close(wakeup_fd)
                except OSError:
                    pass
        self.logger.try_uds("uds.shutdown.cleanup.end", True)


def send_requests(socket_path: str, requests: Iterable[Json], timeout_sec: float = 30.0) -> list[Json]:
    responses: list[Json] = []
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.settimeout(timeout_sec)
        sock.connect(socket_path)
        with (
            sock.makefile("r", encoding="utf-8") as reader,
            sock.makefile("w", encoding="utf-8") as writer,
        ):
            for req in requests:
                writer.write(
                    strict_json_dumps(
                        req,
                        ensure_ascii=False,
                        separators=(",", ":"),
                    )
                    + "\n"
                )
                writer.flush()
                line = reader.readline()
                if not line:
                    raise RuntimeError("loop wrapper server closed connection")
                response = strict_json_loads(line)
                if not isinstance(response, dict):
                    raise RuntimeError(
                        "loop wrapper response must be one strict JSON object"
                    )
                responses.append(response)
    return responses


def _required_str(params: Json, key: str) -> str:
    value = params.get(key)
    if not isinstance(value, str) or not value:
        raise TypeError(f"missing required string param: {key}")
    return value


def server_main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Run the xverif SDK-free loop wrapper server")
    parser.add_argument("--socket", default=default_socket_path())
    parser.add_argument("--backend", choices=("direct", "lsf", "slurm"), default=None)
    args = parser.parse_args(argv)
    if args.backend:
        os.environ["XVERIF_LOOP_BACKEND"] = args.backend
    server = LoopWrapperServer(args.socket)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        server.shutdown()
    return 0


def client_main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Send JSONL requests to xverif-loop-server")
    parser.add_argument("--socket", default=default_socket_path())
    parser.add_argument("--json", help="single JSON request object")
    parser.add_argument("--timeout-sec", type=float, default=30.0)
    args = parser.parse_args(argv)
    if args.json:
        requests = [strict_json_loads(args.json)]
    else:
        requests = [
            strict_json_loads(line)
            for line in sys.stdin
            if line.strip()
        ]
    for rsp in send_requests(args.socket, requests, timeout_sec=args.timeout_sec):
        print(
            strict_json_dumps(
                rsp,
                ensure_ascii=False,
                separators=(",", ":"),
            )
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(server_main())