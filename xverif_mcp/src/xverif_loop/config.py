"""Immutable runtime configuration for xverif stateful loop owners."""
from __future__ import annotations

import math
import os
import shlex
import sys
from dataclasses import dataclass, replace
from pathlib import Path
from typing import Mapping


class ConfigError(ValueError):
    """A typed failure for one invalid public environment setting."""

    def __init__(self, env_name: str, value: str, expected: str) -> None:
        self.env_name = env_name
        self.value = value
        self.expected = expected
        super().__init__(
            f"invalid {env_name}={value!r}; expected {expected}"
        )


@dataclass(frozen=True)
class RuntimeEnvNames:
    """The exact public environment namespace owned by one runtime."""

    backend: str
    startup_timeout: str
    request_timeout: str
    close_timeout: str
    bkill_timeout: str
    scancel_timeout: str
    fake_lsf: str
    fake_slurm: str
    log_dir: str


@dataclass(frozen=True)
class RuntimeConfig:
    """One composition-root snapshot; runtime code never re-reads its env."""

    owner: str
    env_names: RuntimeEnvNames
    backend: str
    startup_timeout_sec: float
    request_timeout_sec: float
    close_timeout_sec: float
    bkill_timeout_sec: float
    scancel_timeout_sec: float
    fake_lsf: bool
    fake_slurm: bool
    lsf_bsub_command: str
    lsf_bkill_command: str
    slurm_salloc_command: str
    slurm_scancel_command: str
    slurm_squeue_command: str
    session_queue: str
    session_resource: str | None
    slurm_session_partition: str | None
    lsf_session_wall_time_sec: float
    slurm_session_wall_time_sec: float
    log_root: Path
    lsf_bsub_args: str | None = None
    slurm_salloc_args: str | None = None
    session_resources: tuple[str, ...] = ()
    explicit_lsf_queue: str | None = None
    explicit_lsf_resource: str | None = None
    explicit_slurm_partition: str | None = None

    def with_overrides(
        self,
        *,
        backend: str | None = None,
        startup_timeout_sec: float | None = None,
        request_timeout_sec: float | None = None,
    ) -> "RuntimeConfig":
        """Return another frozen snapshot for explicit constructor overrides."""

        return replace(
            self,
            backend=(
                self.backend
                if backend is None
                else validate_backend(backend, source="mode")
            ),
            startup_timeout_sec=(
                self.startup_timeout_sec
                if startup_timeout_sec is None
                else validate_positive_timeout(
                    startup_timeout_sec,
                    source="startup_timeout_sec",
                )
            ),
            request_timeout_sec=(
                self.request_timeout_sec
                if request_timeout_sec is None
                else validate_positive_timeout(
                    request_timeout_sec,
                    source="request_timeout_sec",
                )
            ),
        )


MCP_ENV_NAMES = RuntimeEnvNames(
    backend="XVERIF_MCP_BACKEND",
    startup_timeout="XVERIF_MCP_STARTUP_TIMEOUT_SEC",
    request_timeout="XVERIF_MCP_REQUEST_TIMEOUT_SEC",
    close_timeout="XVERIF_MCP_CLOSE_TIMEOUT_SEC",
    bkill_timeout="XVERIF_MCP_BKILL_TIMEOUT_SEC",
    scancel_timeout="XVERIF_MCP_SCANCEL_TIMEOUT_SEC",
    fake_lsf="XVERIF_MCP_FAKE_LSF",
    fake_slurm="XVERIF_MCP_FAKE_SLURM",
    log_dir="XVERIF_MCP_LOG_DIR",
)

LOOP_WRAPPER_ENV_NAMES = RuntimeEnvNames(
    backend="XVERIF_LOOP_BACKEND",
    startup_timeout="XVERIF_LOOP_STARTUP_TIMEOUT_SEC",
    request_timeout="XVERIF_LOOP_REQUEST_TIMEOUT_SEC",
    close_timeout="XVERIF_LOOP_CLOSE_TIMEOUT_SEC",
    bkill_timeout="XVERIF_LOOP_BKILL_TIMEOUT_SEC",
    scancel_timeout="XVERIF_LOOP_SCANCEL_TIMEOUT_SEC",
    fake_lsf="XVERIF_LOOP_FAKE_LSF",
    fake_slurm="XVERIF_LOOP_FAKE_SLURM",
    log_dir="XVERIF_LOOP_LOG_DIR",
)


def validate_backend(value: str, *, source: str = "backend") -> str:
    if value not in {"direct", "lsf", "slurm"}:
        raise ConfigError(source, value, "'direct', 'lsf' or 'slurm'")
    return value


def validate_positive_timeout(value: object, *, source: str) -> float:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        raise ConfigError(source, str(value), "a finite positive number")
    result = float(value)
    if not math.isfinite(result) or result <= 0:
        raise ConfigError(source, str(value), "a finite positive number")
    return result


LSF_SESSION_WALL_TIME_ENV = "XVERIF_LSF_SESSION_WALL_TIME_SEC"
DEFAULT_LSF_SESSION_WALL_TIME_SEC = 7200.0
MAX_LSF_SESSION_WALL_TIME_SEC = 31536000.0

SLURM_SESSION_WALL_TIME_ENV = "XVERIF_SLURM_SESSION_WALL_TIME_SEC"
DEFAULT_SLURM_SESSION_WALL_TIME_SEC = 7200.0
MAX_SLURM_SESSION_WALL_TIME_SEC = 31536000.0

MAX_SESSION_CACHE_BYTES = 256 * 1024 * 1024 * 1024  # 256 GiB = 274877906944


def _wall_time_expected(maximum: float) -> str:
    return f"a finite positive number of seconds in (0, {maximum:g}]"


def _validate_wall_time_sec(
    value: object,
    *,
    source: str,
    maximum: float,
) -> float:
    result = validate_positive_timeout(value, source=source)
    if result > maximum:
        raise ConfigError(source, str(value), _wall_time_expected(maximum))
    return result


def validate_lsf_session_wall_time_sec(value: object, *, source: str) -> float:
    """Validate one LSF session wall-clock limit in seconds."""

    return _validate_wall_time_sec(
        value,
        source=source,
        maximum=MAX_LSF_SESSION_WALL_TIME_SEC,
    )


def validate_slurm_session_wall_time_sec(value: object, *, source: str) -> float:
    """Validate one Slurm session wall-clock limit in seconds."""

    return _validate_wall_time_sec(
        value,
        source=source,
        maximum=MAX_SLURM_SESSION_WALL_TIME_SEC,
    )


def _scheduler_wall_time_minutes(value_sec: float, *, source: str, maximum: float) -> str:
    seconds = _validate_wall_time_sec(value_sec, source=source, maximum=maximum)
    return str(max(1, math.ceil(seconds / 60.0)))


def lsf_wall_time_minutes(value_sec: float) -> str:
    """Convert a resolved wall-clock limit into the LSF ``-W`` minute token."""

    return _scheduler_wall_time_minutes(
        value_sec,
        source=LSF_SESSION_WALL_TIME_ENV,
        maximum=MAX_LSF_SESSION_WALL_TIME_SEC,
    )


def slurm_wall_time_minutes(value_sec: float) -> str:
    """Convert a resolved wall-clock limit into the Slurm ``-t`` minute token."""

    return _scheduler_wall_time_minutes(
        value_sec,
        source=SLURM_SESSION_WALL_TIME_ENV,
        maximum=MAX_SLURM_SESSION_WALL_TIME_SEC,
    )


def _env_float(
    environ: Mapping[str, str],
    env_name: str,
    default: float,
    *,
    maximum: float | None = None,
) -> float:
    expected = (
        "a finite positive number"
        if maximum is None
        else _wall_time_expected(maximum)
    )
    raw = environ.get(env_name)
    if raw is None:
        return default
    if not raw or raw != raw.strip() or not raw.isascii() or any(ch in raw for ch in ("\x00", "\n", "\r")):
        raise ConfigError(env_name, raw, expected)
    try:
        value = float(raw)
    except ValueError as exc:
        raise ConfigError(
            env_name,
            raw,
            expected,
        ) from exc
    if not math.isfinite(value) or value <= 0:
        raise ConfigError(env_name, raw, expected)
    if maximum is not None and value > maximum:
        raise ConfigError(env_name, raw, expected)
    return value


def _env_bool(
    environ: Mapping[str, str],
    env_name: str,
    default: bool = False,
) -> bool:
    raw = environ.get(env_name)
    if raw is None:
        return default
    if raw == "1":
        return True
    if raw == "0":
        return False
    raise ConfigError(env_name, raw, "'0' or '1'")


def _resolved_log_root(
    environ: Mapping[str, str],
    *,
    names: RuntimeEnvNames,
    default_subdir: str,
) -> Path:
    configured = environ.get(names.log_dir)
    if configured:
        return Path(configured)
    test_tmp = environ.get("XVERIF_TEST_TMPDIR")
    if test_tmp:
        return Path(test_tmp) / ".xverif" / default_subdir
    return Path(environ.get("HOME", str(Path.home()))) / ".xverif" / default_subdir


def _env_command(
    environ: Mapping[str, str],
    env_name: str,
    default: str,
) -> str:
    raw = environ.get(env_name)
    if raw is None:
        return default
    expected = "a non-empty shell command with valid quoting"
    if not raw or raw != raw.strip():
        raise ConfigError(env_name, raw, expected)
    if any(ch in raw for ch in ("\x00", "\n", "\r")):
        raise ConfigError(
            env_name, raw, "a single-line command without NUL or newline characters"
        )
    try:
        argv = shlex.split(raw)
    except ValueError as exc:
        raise ConfigError(env_name, raw, expected) from exc
    if not argv or not argv[0]:
        raise ConfigError(env_name, raw, expected)
    return raw


def _env_text(
    environ: Mapping[str, str],
    env_name: str,
    default: str | None,
) -> str | None:
    raw = environ.get(env_name)
    if raw is None:
        return default
    if not raw or raw != raw.strip():
        raise ConfigError(env_name, raw, "a non-empty string without surrounding whitespace")
    if any(ch in raw for ch in ("\x00", "\n", "\r")):
        raise ConfigError(env_name, raw, "a single-line string without NUL or newline characters")
    if raw.startswith("-"):
        raise ConfigError(env_name, raw, "a value that does not start with '-'")
    return raw


def _env_bsub_args(
    environ: Mapping[str, str],
    env_name: str,
) -> str | None:
    raw = environ.get(env_name)
    if raw is None:
        return None
    from xverif_loop.lsf.bsub import parse_bsub_args

    try:
        parse_bsub_args(raw, source=env_name)
    except ValueError as exc:
        raise ConfigError(env_name, raw, str(exc)) from exc
    return raw


def _env_salloc_args(
    environ: Mapping[str, str],
    env_name: str,
) -> str | None:
    raw = environ.get(env_name)
    if raw is None:
        return None
    from xverif_loop.slurm.salloc import parse_salloc_args

    try:
        parse_salloc_args(raw, source=env_name)
    except ValueError as exc:
        raise ConfigError(env_name, raw, str(exc)) from exc
    return raw


def _resolved_lsf_commands(
    environ: Mapping[str, str],
    *,
    fake_lsf: bool,
) -> tuple[str, str]:
    if fake_lsf:
        default_bsub = shlex.join(
            [sys.executable, "-m", "xverif_loop.lsf.fake_bsub"]
        )
        default_bkill = shlex.join(
            [sys.executable, "-m", "xverif_loop.lsf.fake_bkill"]
        )
    else:
        default_bsub = "bsub"
        default_bkill = "bkill"
    return (
        _env_scheduler_command(environ, "XVERIF_LSF_BSUB", default_bsub, scheduler="lsf"),
        _env_command(environ, "XVERIF_LSF_BKILL", default_bkill),
    )


def _env_scheduler_command(
    environ: Mapping[str, str],
    env_name: str,
    default: str,
    *,
    scheduler: str,
) -> str:
    cmd = _env_command(environ, env_name, default)
    tokens = shlex.split(cmd)
    from xverif_loop.sessions.scheduler import split_scheduler_command

    try:
        _, default_flags = split_scheduler_command(tokens, source=env_name)
        if scheduler == "lsf":
            from xverif_loop.lsf.bsub import _validate_bsub_default_flags

            _validate_bsub_default_flags(default_flags)
        elif scheduler == "slurm":
            from xverif_loop.slurm.salloc import _validate_salloc_default_flags

            _validate_salloc_default_flags(default_flags)
    except ValueError as exc:
        raise ConfigError(env_name, cmd, str(exc)) from exc
    return cmd


def _resolved_slurm_commands(
    environ: Mapping[str, str],
    *,
    fake_slurm: bool,
) -> tuple[str, str, str]:
    if fake_slurm:
        default_salloc = shlex.join(
            [sys.executable, "-m", "xverif_loop.slurm.fake_salloc"]
        )
        default_scancel = shlex.join(
            [sys.executable, "-m", "xverif_loop.slurm.fake_scancel"]
        )
        default_squeue = shlex.join(
            [sys.executable, "-m", "xverif_loop.slurm.fake_squeue"]
        )
    else:
        default_salloc = "salloc"
        default_scancel = "scancel"
        default_squeue = "squeue"
    return (
        _env_scheduler_command(environ, "XVERIF_SLURM_SALLOC", default_salloc, scheduler="slurm"),
        _env_command(environ, "XVERIF_SLURM_SCANCEL", default_scancel),
        _env_command(environ, "XVERIF_SLURM_SQUEUE", default_squeue),
    )


def _resolve_runtime_config(
    *,
    owner: str,
    names: RuntimeEnvNames,
    default_subdir: str,
    environ: Mapping[str, str] | None,
) -> RuntimeConfig:
    snapshot = dict(os.environ if environ is None else environ)
    fake_lsf = _env_bool(snapshot, names.fake_lsf)
    fake_slurm = _env_bool(snapshot, names.fake_slurm)
    lsf_bsub_command, lsf_bkill_command = _resolved_lsf_commands(
        snapshot,
        fake_lsf=fake_lsf,
    )
    (
        slurm_salloc_command,
        slurm_scancel_command,
        slurm_squeue_command,
    ) = _resolved_slurm_commands(
        snapshot,
        fake_slurm=fake_slurm,
    )
    explicit_lsf_queue = _env_text(snapshot, "XVERIF_LSF_SESSION_QUEUE", None)
    explicit_lsf_resource = _env_text(snapshot, "XVERIF_LSF_SESSION_RESOURCE", None)
    explicit_slurm_partition = _env_text(
        snapshot, "XVERIF_SLURM_SESSION_PARTITION", None
    )
    lsf_bsub_args = _env_bsub_args(snapshot, "XVERIF_LSF_BSUB_ARGS")
    slurm_salloc_args = _env_salloc_args(snapshot, "XVERIF_SLURM_SALLOC_ARGS")

    resolved_lsf_queue = explicit_lsf_queue
    resolved_lsf_resource = explicit_lsf_resource
    resolved_lsf_resources: tuple[str, ...] = (
        (explicit_lsf_resource,) if explicit_lsf_resource is not None else ()
    )
    if lsf_bsub_args is not None:
        from xverif_loop.lsf.bsub import parse_bsub_args

        parsed_bsub = parse_bsub_args(lsf_bsub_args, source="XVERIF_LSF_BSUB_ARGS")
        if parsed_bsub.queue is not None:
            if explicit_lsf_queue is not None and explicit_lsf_queue != parsed_bsub.queue:
                raise ConfigError(
                    "XVERIF_LSF_BSUB_ARGS",
                    lsf_bsub_args,
                    f"non-conflicting -q value (conflicts with XVERIF_LSF_SESSION_QUEUE={explicit_lsf_queue!r})",
                )
            resolved_lsf_queue = parsed_bsub.queue
        if parsed_bsub.resources:
            if explicit_lsf_resource is not None and list(parsed_bsub.resources) != [explicit_lsf_resource]:
                raise ConfigError(
                    "XVERIF_LSF_BSUB_ARGS",
                    lsf_bsub_args,
                    "no conflicting -R alongside XVERIF_LSF_SESSION_RESOURCE",
                )
            resolved_lsf_resources = parsed_bsub.resources
            resolved_lsf_resource = (
                parsed_bsub.resources[0]
                if len(parsed_bsub.resources) == 1
                else " ".join(parsed_bsub.resources)
            )
    if resolved_lsf_queue is None:
        resolved_lsf_queue = "interactive"

    resolved_slurm_partition = explicit_slurm_partition
    if slurm_salloc_args is not None:
        from xverif_loop.slurm.salloc import parse_salloc_args

        parsed_salloc = parse_salloc_args(
            slurm_salloc_args, source="XVERIF_SLURM_SALLOC_ARGS"
        )
        if parsed_salloc.partition is not None:
            if (
                explicit_slurm_partition is not None
                and explicit_slurm_partition != parsed_salloc.partition
            ):
                raise ConfigError(
                    "XVERIF_SLURM_SALLOC_ARGS",
                    slurm_salloc_args,
                    f"non-conflicting -p/--partition value (conflicts with XVERIF_SLURM_SESSION_PARTITION={explicit_slurm_partition!r})",
                )
            resolved_slurm_partition = parsed_salloc.partition

    return RuntimeConfig(
        owner=owner,
        env_names=names,
        backend=validate_backend(
            snapshot.get(names.backend, "direct"),
            source=names.backend,
        ),
        startup_timeout_sec=_env_float(
            snapshot,
            names.startup_timeout,
            180.0,
        ),
        request_timeout_sec=_env_float(
            snapshot,
            names.request_timeout,
            360.0,
        ),
        close_timeout_sec=_env_float(snapshot, names.close_timeout, 30.0),
        bkill_timeout_sec=_env_float(snapshot, names.bkill_timeout, 30.0),
        scancel_timeout_sec=_env_float(snapshot, names.scancel_timeout, 30.0),
        fake_lsf=fake_lsf,
        fake_slurm=fake_slurm,
        lsf_bsub_command=lsf_bsub_command,
        lsf_bkill_command=lsf_bkill_command,
        slurm_salloc_command=slurm_salloc_command,
        slurm_scancel_command=slurm_scancel_command,
        slurm_squeue_command=slurm_squeue_command,
        session_queue=resolved_lsf_queue,
        session_resource=resolved_lsf_resource,
        slurm_session_partition=resolved_slurm_partition,
        lsf_session_wall_time_sec=_env_float(
            snapshot,
            LSF_SESSION_WALL_TIME_ENV,
            DEFAULT_LSF_SESSION_WALL_TIME_SEC,
            maximum=MAX_LSF_SESSION_WALL_TIME_SEC,
        ),
        slurm_session_wall_time_sec=_env_float(
            snapshot,
            SLURM_SESSION_WALL_TIME_ENV,
            DEFAULT_SLURM_SESSION_WALL_TIME_SEC,
            maximum=MAX_SLURM_SESSION_WALL_TIME_SEC,
        ),
        log_root=_resolved_log_root(
            snapshot,
            names=names,
            default_subdir=default_subdir,
        ),
        lsf_bsub_args=lsf_bsub_args,
        slurm_salloc_args=slurm_salloc_args,
        session_resources=resolved_lsf_resources,
        explicit_lsf_queue=explicit_lsf_queue,
        explicit_lsf_resource=explicit_lsf_resource,
        explicit_slurm_partition=explicit_slurm_partition,
    )


def resolve_mcp_runtime_config(
    environ: Mapping[str, str] | None = None,
) -> RuntimeConfig:
    return _resolve_runtime_config(
        owner="mcp",
        names=MCP_ENV_NAMES,
        default_subdir="mcp",
        environ=environ,
    )


def resolve_loop_wrapper_runtime_config(
    environ: Mapping[str, str] | None = None,
) -> RuntimeConfig:
    return _resolve_runtime_config(
        owner="loop-wrapper",
        names=LOOP_WRAPPER_ENV_NAMES,
        default_subdir="loop-wrapper",
        environ=environ,
    )


def repo_root() -> str:
    return os.environ.get("XVERIF_HOME") or os.path.abspath(
        os.path.join(os.path.dirname(__file__), "../../..")
    )


def default_xdebug_bin() -> str:
    return os.path.join(repo_root(), "tools", "xdebug")


def default_xcov_bin() -> str:
    return os.environ.get("XVERIF_XCOV_BIN") or os.path.join(
        repo_root(),
        "tools",
        "xcov",
    )


def default_tool_path(tool: str) -> str:
    return os.path.join(repo_root(), "tools", tool)


def resolve_mcp_cli_timeout(environ: Mapping[str, str] | None = None) -> float:
    """Resolve the MCP-only one-shot CLI timeout when constructing its runner."""
    return resolve_env_timeout("XVERIF_MCP_TIMEOUT_SEC", 360.0, environ)


def resolve_env_timeout(
    name: str, default: float, environ: Mapping[str, str] | None = None,
) -> float:
    """Read one finite positive timeout without whitespace or silent defaults."""
    return _env_float(os.environ if environ is None else environ, name, default)
