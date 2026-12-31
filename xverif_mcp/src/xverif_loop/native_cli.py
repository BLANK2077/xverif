"""Native-compatible SDK-free scheduler command frontends for xdebug/xcov.

The public LSF entry points (``xdebug_lsf``/``xcov_lsf``) and the parallel
Slurm entry points (``xdebug_slurm``/``xcov_slurm``) share one manager
implementation; only the scheduler command construction and environment
namespace differ.
"""

from __future__ import annotations

import argparse
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import time
from typing import Any

from xverif_loop.env_config import (
    CONFIG_FINGERPRINT_ENV,
    ENV_FINGERPRINT_ENV,
    EnvironmentConfigError,
    load_environment_config,
)
from xverif_loop.config import (
    ConfigError,
    default_xcov_bin,
    default_xdebug_bin,
    lsf_wall_time_minutes,
    resolve_env_timeout,
    resolve_loop_wrapper_runtime_config,
    slurm_wall_time_minutes,
)
from xverif_loop.sessions.scheduler import combine_manager_config_fingerprint
from xverif_loop.json_contract import strict_json_dumps, strict_json_loads
from xverif_loop.lsf.bsub import BsubOptions, BsubRunner
from xverif_loop.sessions.launchers import wrap_environment_command
from xverif_loop.toolchains import (
    ToolchainConfigError,
    ToolchainResolutionError,
    load_toolchains_config,
    prepare_lsf_session_env,
    resolve_toolchain_for_one_shot,
    resolve_toolchain_for_session,
    toolchains_config_fingerprint,
)
from xverif_loop.wrapper import (
    LoopWrapperServer,
    LoopWrapperService,
    send_requests,
)


Json = dict[str, Any]


class ManagerConfigMismatch(RuntimeError):
    """A live manager was started from a different environment config."""


_ENV_MAPS = {
    "lsf": {
        "XVERIF_LSF_CLI_STARTUP_TIMEOUT_SEC": "XVERIF_LOOP_STARTUP_TIMEOUT_SEC",
        "XVERIF_LSF_CLI_REQUEST_TIMEOUT_SEC": "XVERIF_LOOP_REQUEST_TIMEOUT_SEC",
        "XVERIF_LSF_CLI_CLOSE_TIMEOUT_SEC": "XVERIF_LOOP_CLOSE_TIMEOUT_SEC",
        "XVERIF_LSF_CLI_BKILL_TIMEOUT_SEC": "XVERIF_LOOP_BKILL_TIMEOUT_SEC",
        "XVERIF_LSF_CLI_FAKE_LSF": "XVERIF_LOOP_FAKE_LSF",
        "XVERIF_LSF_CLI_LOG_DIR": "XVERIF_LOOP_LOG_DIR",
    },
    "slurm": {
        "XVERIF_SLURM_CLI_STARTUP_TIMEOUT_SEC": "XVERIF_LOOP_STARTUP_TIMEOUT_SEC",
        "XVERIF_SLURM_CLI_REQUEST_TIMEOUT_SEC": "XVERIF_LOOP_REQUEST_TIMEOUT_SEC",
        "XVERIF_SLURM_CLI_CLOSE_TIMEOUT_SEC": "XVERIF_LOOP_CLOSE_TIMEOUT_SEC",
        "XVERIF_SLURM_CLI_SCANCEL_TIMEOUT_SEC": "XVERIF_LOOP_SCANCEL_TIMEOUT_SEC",
        "XVERIF_SLURM_CLI_FAKE_SLURM": "XVERIF_LOOP_FAKE_SLURM",
        "XVERIF_SLURM_CLI_LOG_DIR": "XVERIF_LOOP_LOG_DIR",
    },
}

_TIMEOUT_ENVS = {
    "lsf": {
        "startup": "XVERIF_LSF_CLI_STARTUP_TIMEOUT_SEC",
        "request": "XVERIF_LSF_CLI_REQUEST_TIMEOUT_SEC",
        "idle": "XVERIF_LSF_CLI_IDLE_TIMEOUT_SEC",
        "log_dir": "XVERIF_LSF_CLI_LOG_DIR",
    },
    "slurm": {
        "startup": "XVERIF_SLURM_CLI_STARTUP_TIMEOUT_SEC",
        "request": "XVERIF_SLURM_CLI_REQUEST_TIMEOUT_SEC",
        "idle": "XVERIF_SLURM_CLI_IDLE_TIMEOUT_SEC",
        "log_dir": "XVERIF_SLURM_CLI_LOG_DIR",
    },
}


def _configure_backend_environment(backend: str) -> None:
    os.environ["XVERIF_LOOP_BACKEND"] = backend
    for public, internal in _ENV_MAPS[backend].items():
        if public in os.environ:
            os.environ[internal] = os.environ[public]


def _configure_lsf_environment() -> None:
    _configure_backend_environment("lsf")


def default_socket_path(backend: str = "lsf") -> str:
    if backend == "lsf":
        configured = os.environ.get("XVERIF_LSF_CLI_SOCKET")
        root = Path.home() / ".xverif" / "lsf-cli"
        default = root / f"xverif-lsf-{os.getuid()}.sock"
    else:
        configured = os.environ.get("XVERIF_SLURM_CLI_SOCKET")
        root = Path.home() / ".xverif" / "slurm-cli"
        default = root / f"xverif-slurm-{os.getuid()}.sock"
    return configured or str(default)


def _idle_timeout(backend: str = "lsf") -> float:
    return resolve_env_timeout(
        _TIMEOUT_ENVS[backend]["idle"],
        5.0,
    )


def manager_main(argv: list[str] | None = None, backend: str = "lsf") -> int:
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--socket", required=True)
    parser.add_argument("--ready-fd", type=int, required=True)
    parser.add_argument("--backend", default=backend)
    ns = parser.parse_args(argv)
    _configure_backend_environment(ns.backend)
    socket_path = Path(ns.socket)
    parent_existed = socket_path.parent.exists()
    socket_path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
    if not parent_existed:
        os.chmod(socket_path.parent, 0o700)
    server = LoopWrapperServer(
        str(socket_path),
        service=LoopWrapperService(
            mode=ns.backend,
            sdk_free_scheduler_manager=True,
        ),
        ready_fd=ns.ready_fd,
        idle_timeout_sec=_idle_timeout(ns.backend),
    )
    server.serve_forever()
    return 0


def _manager_status(socket_path: str, backend: str = "lsf") -> Json | None:
    try:
        response = send_requests(
            socket_path,
            [{"id": "ping", "method": "server.ping", "params": {}}],
            timeout_sec=0.5,
        )[0]
    except (OSError, RuntimeError, TimeoutError):
        return None
    result = response.get("result") if isinstance(response, dict) else None
    if not (
        response.get("ok") is True
        and isinstance(result, dict)
        and result.get("pong") is True
        and result.get("mode") == backend
    ):
        return None
    return result


def _ping(socket_path: str, backend: str = "lsf") -> bool:
    return _manager_status(socket_path, backend) is not None


def _expected_manager_config_fingerprint(backend: str) -> str | None:
    lsf_fp = os.environ.get(CONFIG_FINGERPRINT_ENV) if backend == "lsf" else None
    tc_fp = toolchains_config_fingerprint()
    return combine_manager_config_fingerprint(
        backend=backend,
        lsf_config_fp=lsf_fp,
        toolchains_fp=tc_fp,
    )


def _retire_mismatched_manager(socket_path: str, status: Json, backend: str = "lsf") -> None:
    actual = status.get("config_fingerprint")
    expected = _expected_manager_config_fingerprint(backend)
    if actual == expected:
        return
    try:
        response = send_requests(
            socket_path,
            [{"id": "config-change", "method": "server.shutdown_if_idle", "params": {}}],
            timeout_sec=2.0,
        )[0]
    except (OSError, RuntimeError):
        # An idle manager may exit on its own between _manager_status() and shutdown_if_idle.
        if _manager_status(socket_path, backend) is None:
            return
        raise
    if response.get("ok") is not True:
        error = response.get("error") if isinstance(response, dict) else None
        code = error.get("code") if isinstance(error, dict) else "CONFIG_MISMATCH"
        raise ManagerConfigMismatch(
            f"{code}: active SDK-free {backend.upper()} sessions use a different environment config"
        )
    # Wait for the retiring manager to stop accepting connections and unlink socket_path
    # before spawning a replacement, avoiding bind/connect races on reload.
    retire_deadline = time.monotonic() + 2.0
    while time.monotonic() < retire_deadline:
        if not os.path.exists(socket_path):
            return
        time.sleep(0.02)


def _ensure_manager(socket_path: str, backend: str = "lsf") -> None:
    startup_timeout = resolve_env_timeout(
        _TIMEOUT_ENVS[backend]["startup"],
        180.0,
    )
    expected_fp = _expected_manager_config_fingerprint(backend)
    status = _manager_status(socket_path, backend)
    if status is not None:
        if status.get("config_fingerprint") == expected_fp:
            return
        _retire_mismatched_manager(socket_path, status, backend)
    last_cleanup: Json = {}
    package_root = str(Path(__file__).resolve().parents[1])
    log_root = Path(
        os.environ.get(
            _TIMEOUT_ENVS[backend]["log_dir"],
            str(Path.home() / ".xverif" / f"{backend}-cli"),
        )
    )
    log_root.mkdir(parents=True, exist_ok=True)
    for attempt in range(2):
        read_fd, write_fd = os.pipe()
        command = [
            sys.executable,
            "-c",
            (
                "import sys; sys.path.insert(0, sys.argv.pop(1)); "
                "from xverif_loop.native_cli import manager_main; "
                "raise SystemExit(manager_main())"
            ),
            package_root,
            "--socket",
            socket_path,
            "--ready-fd",
            str(write_fd),
            "--backend",
            backend,
        ]
        with (log_root / "manager.stderr.log").open("ab") as manager_stderr:
            proc = subprocess.Popen(
                command,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=manager_stderr,
                start_new_session=True,
                pass_fds=(write_fd,),
                close_fds=True,
                env=dict(os.environ),
            )
        os.close(write_fd)
        deadline = time.monotonic() + startup_timeout
        try:
            while time.monotonic() < deadline:
                ready, _, _ = select.select([read_fd], [], [], max(0.0, deadline - time.monotonic()))
                if not ready:
                    break
                message = os.read(read_fd, 64)
                if message == b"READY\n" and _ping(socket_path, backend):
                    return
                if not message:
                    break
        finally:
            os.close(read_fd)
        status = _manager_status(socket_path, backend)
        if status is not None:
            if status.get("config_fingerprint") == expected_fp:
                try:
                    proc.wait(timeout=2.0)
                except subprocess.TimeoutExpired:
                    _terminate_failed_manager(proc)
                return
            _retire_mismatched_manager(socket_path, status, backend)
            last_cleanup = _terminate_failed_manager(proc)
            if attempt == 0:
                continue
        else:
            last_cleanup = _terminate_failed_manager(proc)
        break
    raise RuntimeError(
        f"{backend.upper()} CLI manager did not publish listen readiness; "
        f"cleanup status={last_cleanup.get('status')}"
    )


def _terminate_failed_manager(proc: subprocess.Popen) -> Json:
    """Terminate one unready manager process group with a bounded ladder."""

    started = time.monotonic()
    if proc.poll() is not None:
        return {
            "status": "already_exited",
            "returncode": proc.returncode,
            "elapsed_ms": int((time.monotonic() - started) * 1000),
        }
    try:
        pgid = os.getpgid(proc.pid)
    except OSError:
        pgid = proc.pid
    try:
        os.killpg(pgid, signal.SIGTERM)
        delivery = "signaled"
    except ProcessLookupError:
        delivery = "group_gone"
    except OSError:
        try:
            proc.terminate()
            delivery = "leader_only"
        except OSError:
            delivery = "failed"
    try:
        proc.wait(timeout=5.0)
        return {
            "status": "terminated",
            "signal_delivery": delivery,
            "returncode": proc.returncode,
            "elapsed_ms": int((time.monotonic() - started) * 1000),
        }
    except subprocess.TimeoutExpired:
        pass
    try:
        os.killpg(pgid, signal.SIGKILL)
    except OSError:
        try:
            proc.kill()
        except OSError:
            pass
    try:
        proc.wait(timeout=5.0)
        return {
            "status": "killed",
            "signal_delivery": delivery,
            "returncode": proc.returncode,
            "elapsed_ms": int((time.monotonic() - started) * 1000),
        }
    except subprocess.TimeoutExpired:
        return {
            "status": "unconfirmed",
            "signal_delivery": delivery,
            "elapsed_ms": int((time.monotonic() - started) * 1000),
        }


def _read_request(input_arg: str | None) -> Json:
    if input_arg in {None, "-"}:
        text = sys.stdin.read()
    else:
        text = Path(input_arg).read_text(encoding="utf-8")
    request = strict_json_loads(text)
    if not isinstance(request, dict):
        raise ValueError("request must be one JSON object")
    return request


def _native_error(tool: str, action: str, code: str, message: str) -> Json:
    return {
        "api_version": "xdebug.v1" if tool == "xdebug" else "xcov.v1",
        "ok": False,
        "action": action,
        "error": {"code": code, "message": message},
    }


def _emit_transport(tool: str, transport: Json, output_format: str) -> int:
    warnings = transport.get("warnings")
    if isinstance(warnings, list):
        for warning in warnings:
            if isinstance(warning, str) and warning:
                sys.stderr.write(f"[xverif warning] {warning}\n")
    payload = transport.get("json")
    if output_format == "json":
        if not isinstance(payload, dict):
            payload = _native_error(
                tool, "", "INVALID_BACKEND_RESPONSE", "backend JSON response is missing"
            )
        sys.stdout.write(strict_json_dumps(payload) + "\n")
        return 0 if payload.get("ok") is True else 1
    xout = transport.get("xout")
    if isinstance(xout, str) and xout:
        sys.stdout.write(xout)
        if not xout.endswith("\n"):
            sys.stdout.write("\n")
    elif isinstance(payload, dict):
        sys.stdout.write(strict_json_dumps(payload) + "\n")
    else:
        sys.stdout.write(
            strict_json_dumps(
                _native_error(
                    tool, "", "INVALID_BACKEND_RESPONSE", "backend response is missing"
                )
            )
            + "\n"
        )
    return 0 if transport.get("ok") is True else 1


def _run_native_request(
    tool: str,
    request: Json,
    output_format: str,
    backend: str = "lsf",
) -> int:
    _configure_backend_environment(backend)
    request_timeout = resolve_env_timeout(
        _TIMEOUT_ENVS[backend]["request"],
        360.0,
    )
    resolve_env_timeout(
        _TIMEOUT_ENVS[backend]["startup"],
        180.0,
    )
    resolve_loop_wrapper_runtime_config()
    _idle_timeout(backend)
    socket_path = default_socket_path(backend)
    _ensure_manager(socket_path, backend)
    response = send_requests(
        socket_path,
        [{
            "id": str(request.get("request_id") or "native-request"),
            "method": "native.request",
            "params": {
                "tool": tool,
                "request": request,
                "output_format": output_format,
            },
        }],
        timeout_sec=request_timeout,
    )[0]
    result = response.get("result") if isinstance(response, dict) else None
    transport = result.get("transport") if isinstance(result, dict) else None
    if not isinstance(transport, dict):
        error = response.get("error") if isinstance(response, dict) else None
        payload = _native_error(
            tool,
            str(request.get("action") or ""),
            str(error.get("code") if isinstance(error, dict) else "WRAPPER_FAILED"),
            str(
                error.get("message")
                if isinstance(error, dict)
                else f"{backend} wrapper failed"
            ),
        )
        return _emit_transport(
            tool,
            {"ok": False, "payload_format": "json", "json": payload},
            output_format,
        )
    return _emit_transport(tool, transport, output_format)


def _print_native_help(tool: str, backend: str = "lsf") -> int:
    try:
        _load_environment_for(backend)
    except (OSError, EnvironmentConfigError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    native = default_xdebug_bin() if tool == "xdebug" else default_xcov_bin()
    env = None
    try:
        toolchains_cfg = load_toolchains_config()
        if toolchains_cfg is not None:
            resolved = resolve_toolchain_for_one_shot(
                config=toolchains_cfg,
                backend=tool,
            )
            native = resolved.tool_bin
            env = resolved.env
    except (ToolchainConfigError, ToolchainResolutionError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    return subprocess.run([native, "-h"], env=env, check=False).returncode


def _run_passthrough(tool: str, argv: list[str], backend: str = "lsf") -> int:
    _configure_backend_environment(backend)
    try:
        runtime = resolve_loop_wrapper_runtime_config()
    except ConfigError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    native = default_xdebug_bin() if tool == "xdebug" else default_xcov_bin()
    child_env = dict(os.environ)
    lsf_fp = os.environ.get(ENV_FINGERPRINT_ENV) if backend == "lsf" else None
    try:
        toolchains_cfg = load_toolchains_config()
        if toolchains_cfg is not None:
            try:
                resolved = resolve_toolchain_for_one_shot(
                    config=toolchains_cfg,
                    backend=tool,
                )
            except ToolchainResolutionError as exc:
                # 'xdebug log ...' does not depend on any EDA/NPI version; when no
                # default toolchain is configured, pick the first configured entry
                # explicitly and emit a warning on stderr instead of blocking log ops.
                if (
                    tool == "xdebug"
                    and argv
                    and argv[0] == "log"
                    and exc.code == "TOOLCHAIN_DEFAULT_REQUIRED"
                ):
                    sorted_entries = [
                        toolchains_cfg.toolchains[k]
                        for k in sorted(toolchains_cfg.toolchains.keys())
                    ]
                    preferred = [
                        e
                        for e in sorted_entries
                        if e.env.get("VERDI_HOME")
                        and Path(e.xdebug_bin).is_file()
                        and os.access(e.xdebug_bin, os.X_OK)
                    ] or [
                        e
                        for e in sorted_entries
                        if Path(e.xdebug_bin).is_file() and os.access(e.xdebug_bin, os.X_OK)
                    ] or [
                        e for e in sorted_entries if e.env.get("VERDI_HOME")
                    ] or sorted_entries
                    first_key = preferred[0].key
                    resolved = resolve_toolchain_for_session(
                        config=toolchains_cfg,
                        backend=tool,
                        explicit_toolchain=first_key,
                    )
                    print(
                        f"[xverif warning] no default toolchain configured for 'xdebug log'; "
                        f"using configured toolchain '{first_key}'.",
                        file=sys.stderr,
                    )
                else:
                    raise
            native = resolved.tool_bin
            child_env = resolved.env
            if backend == "lsf" and lsf_fp is not None:
                base_keys = tuple(
                    k for k in os.environ.get("XVERIF_LSF_ENV_KEYS", "").split(",") if k
                )
                child_env, lsf_fp = prepare_lsf_session_env(
                    child_env,
                    resolved.entry,
                    base_keys=base_keys,
                )
    except (ToolchainConfigError, ToolchainResolutionError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2
    wrapped = wrap_environment_command(
        [native, *argv],
        protocol=None,
        environment_fingerprint=lsf_fp,
    )
    if backend == "lsf":
        command = BsubRunner(
            runtime.lsf_bsub_command,
            default_bsub_args=runtime.lsf_bsub_args,
        ).build(
            wrapped,
            BsubOptions(
                queue=runtime.session_queue,
                resource=runtime.session_resource,
                resources=runtime.session_resources,
                job_name=f"xverif_{tool}_admin_{os.getpid()}",
                wall_time=lsf_wall_time_minutes(runtime.lsf_session_wall_time_sec),
                propagate_environment=bool(lsf_fp),
            ),
        )
    else:
        from xverif_loop.slurm.salloc import SallocOptions, SallocRunner

        command = SallocRunner(
            runtime.slurm_salloc_command,
            default_salloc_args=runtime.slurm_salloc_args,
        ).build(
            wrapped,
            SallocOptions(
                queue=runtime.slurm_session_partition,
                job_name=f"xverif_{tool}_admin_{os.getpid()}",
                wall_time=slurm_wall_time_minutes(
                    runtime.slurm_session_wall_time_sec
                ),
            ),
        )
    completed = subprocess.run(command, check=False, env=child_env)
    return completed.returncode


def _load_environment_for(backend: str) -> None:
    if backend == "lsf":
        load_environment_config()


def _xdebug_main(args: list[str], backend: str) -> int:
    name = f"xdebug_{backend}"
    if any(arg == "--stdio-loop" for arg in args):
        print(
            f"{name} does not expose --stdio-loop; it is an internal "
            f"{backend.upper()} protocol",
            file=sys.stderr,
        )
        return 2
    if len(args) == 1 and args[0] in {"-h", "-help"}:
        return _print_native_help("xdebug", backend)
    try:
        _load_environment_for(backend)
    except (OSError, EnvironmentConfigError) as exc:
        return _emit_transport(
            "xdebug",
            {"ok": False, "json": _native_error("xdebug", "", "CONFIG_ERROR", str(exc))},
            "json" if "--json" in args else "xout",
        )
    if args and args[0] == "log":
        return _run_passthrough("xdebug", args, backend)
    output_format = "xout"
    input_arg: str | None = None
    for arg in args:
        if arg == "--json":
            output_format = "json"
        elif arg in {"--text", "--xout"}:
            output_format = "xout"
        elif input_arg is None:
            input_arg = arg
        else:
            print(
                f"usage: {name} [--json|--text] [request.json|-]",
                file=sys.stderr,
            )
            return 2
    try:
        request = _read_request(input_arg)
        return _run_native_request("xdebug", request, output_format, backend)
    except (ConfigError, ToolchainConfigError, ManagerConfigMismatch) as exc:
        if isinstance(exc, ConfigError):
            code = "CONFIG_ERROR"
        elif isinstance(exc, ToolchainConfigError):
            code = "TOOLCHAIN_CONFIG_ERROR"
        else:
            code = "CONFIG_MISMATCH"
        return _emit_transport(
            "xdebug",
            {"ok": False, "json": _native_error("xdebug", "", code, str(exc))},
            output_format,
        )
    except Exception as exc:
        return _emit_transport(
            "xdebug",
            {"ok": False, "json": _native_error("xdebug", "", "INVALID_REQUEST", str(exc))},
            output_format,
        )


def _xcov_main(args: list[str], backend: str) -> int:
    name = f"xcov_{backend}"
    if "--stdio-loop" in args:
        print(
            f"{name} does not expose --stdio-loop; it is an internal "
            f"{backend.upper()} protocol",
            file=sys.stderr,
        )
        return 2
    if args in (["-h"], ["--help"]):
        return _print_native_help("xcov", backend)
    try:
        _load_environment_for(backend)
    except (OSError, EnvironmentConfigError) as exc:
        return _emit_transport(
            "xcov",
            {"ok": False, "json": _native_error("xcov", "", "CONFIG_ERROR", str(exc))},
            "json" if "--json" in args else "xout",
        )
    output_format = "xout"
    input_arg: str | None = None
    index = 0
    while index < len(args):
        arg = args[index]
        if arg == "--json":
            output_format = "json"
        elif arg == "--once":
            pass
        elif arg == "--request":
            index += 1
            if index >= len(args):
                print(f"{name} --request requires a file", file=sys.stderr)
                return 2
            input_arg = args[index]
        elif input_arg is None:
            input_arg = arg
        else:
            print(
                f"usage: {name} [--json] [--request FILE|FILE|-]",
                file=sys.stderr,
            )
            return 2
        index += 1
    try:
        request = _read_request(input_arg)
        return _run_native_request("xcov", request, output_format, backend)
    except (ConfigError, ToolchainConfigError, ManagerConfigMismatch) as exc:
        if isinstance(exc, ConfigError):
            code = "CONFIG_ERROR"
        elif isinstance(exc, ToolchainConfigError):
            code = "TOOLCHAIN_CONFIG_ERROR"
        else:
            code = "CONFIG_MISMATCH"
        return _emit_transport(
            "xcov",
            {"ok": False, "json": _native_error("xcov", "", code, str(exc))},
            output_format,
        )
    except Exception as exc:
        return _emit_transport(
            "xcov",
            {"ok": False, "json": _native_error("xcov", "", "INVALID_REQUEST", str(exc))},
            output_format,
        )


def xdebug_main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    return _xdebug_main(args, "lsf")


def xdebug_slurm_main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    return _xdebug_main(args, "slurm")


def xcov_main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    return _xcov_main(args, "lsf")


def xcov_slurm_main(argv: list[str] | None = None) -> int:
    args = list(sys.argv[1:] if argv is None else argv)
    return _xcov_main(args, "slurm")


if __name__ == "__main__":
    if len(sys.argv) >= 2 and sys.argv[1] == "--manager":
        raise SystemExit(manager_main(sys.argv[2:]))
    raise SystemExit("invoke xdebug_main or xcov_main through the installed entry points")
