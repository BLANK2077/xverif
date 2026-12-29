"""Slurm doctor for the SDK-free / MCP loop integration."""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import sys
import time
from typing import Dict, List, Optional

from xverif_loop.config import (
    default_xdebug_bin,
    resolve_mcp_runtime_config,
    slurm_wall_time_minutes,
)
from xverif_loop.logging import resolve_logger
from xverif_loop.sessions.launchers import (
    DirectLauncher,
    LaunchConfig,
    SlurmLauncher,
    build_launcher,
)
from xverif_loop.slurm.salloc import SallocRunner, parse_slurm_job_id
from xverif_loop.toolchains import (
    ToolchainConfigError,
    ToolchainResolutionError,
    load_toolchains_config,
    resolve_toolchain_for_one_shot,
)


def _check_mcp_sdk() -> str:
    try:
        from mcp.server.fastmcp import FastMCP  # noqa: F401
        return "ok"
    except Exception as exc:
        return f"missing: {exc}"


def _check_xdebug_bin() -> str:
    xbin = default_xdebug_bin()
    if os.path.isfile(xbin) and os.access(xbin, os.X_OK):
        return xbin
    found = shutil.which("xdebug")
    return found or f"missing: {xbin}"


def _command_status(command: str, fake: bool) -> str:
    if fake:
        return "fake"
    return "ok" if shutil.which(command) else "missing"


def run(fake: bool = False) -> Dict[str, object]:
    started = time.time()
    environment = dict(os.environ)
    if fake:
        environment["XVERIF_MCP_BACKEND"] = "slurm"
        environment["XVERIF_MCP_FAKE_SLURM"] = "1"
    runtime = resolve_mcp_runtime_config(environment)
    logger = resolve_logger(runtime)
    xdebug_bin = default_xdebug_bin()
    child_env: Optional[Dict[str, str]] = None
    toolchain_key: Optional[str] = None
    try:
        tc_cfg = load_toolchains_config(environment)
        if tc_cfg is not None:
            resolved = resolve_toolchain_for_one_shot(
                config=tc_cfg,
                backend="xdebug",
                base_env=environment,
            )
            xdebug_bin = resolved.tool_bin
            child_env = resolved.env
            toolchain_key = resolved.key
    except (ToolchainConfigError, ToolchainResolutionError) as exc:
        return {
            "python_version": sys.version.split()[0],
            "mcp_sdk_import": _check_mcp_sdk(),
            "mode": runtime.backend,
            "xdebug_bin": _check_xdebug_bin(),
            "error": {"code": "DOCTOR_FAILED", "error_type": type(exc).__name__, "message": str(exc)},
            "elapsed_ms": int((time.time() - started) * 1000),
        }

    out: Dict[str, object] = {
        "python_version": sys.version.split()[0],
        "mcp_sdk_import": _check_mcp_sdk(),
        "mode": runtime.backend,
        "xdebug_bin": xdebug_bin if toolchain_key is not None else _check_xdebug_bin(),
    }
    if toolchain_key is not None:
        out["toolchain"] = toolchain_key
    try:
        launcher = build_launcher(runtime)
        out["salloc"] = _command_status("salloc", runtime.fake_slurm)
        out["scancel"] = _command_status("scancel", runtime.fake_slurm)
        out["squeue"] = _command_status("squeue", runtime.fake_slurm)
        cfg = LaunchConfig(
            alias="doctor",
            xdebug_bin=xdebug_bin,
            tool_bin=xdebug_bin,
            runtime=runtime,
            logger=logger,
            queue=runtime.slurm_session_partition,
            job_name=f"xverif_slurm_doctor_{os.getpid()}",
            wall_time=slurm_wall_time_minutes(
                runtime.slurm_session_wall_time_sec
            ),
            startup_timeout_sec=30.0,
            env=child_env,
        )
        handle = launcher.start(cfg)
        try:
            out["process_started"] = True
            ready = handle.wait_ready("xdebug-stdio-loop", 30.0)
            out["ready_pid"] = int(ready.get("pid") or 0)
            time.sleep(0.5)
            for line in list(handle.stderr_tail):
                jid = parse_slurm_job_id(line)
                if jid:
                    out["job_id"] = jid
                    break
            out["job_name"] = cfg.job_name
            rsp = handle.request({
                "request_id": "doctor-actions",
                "api_version": "xdebug.v1",
                "action": "actions",
            }, timeout_sec=30.0)
            out["actions_ok"] = rsp.get("ok", False)
            rsp2 = handle.request({
                "request_id": "doctor-quit",
                "api_version": "xdebug.v1",
                "action": "stdio.quit",
            }, timeout_sec=10.0)
            out["quit_ok"] = rsp2.get("ok", False)
            stderr_text = "\n".join(list(handle.stderr_tail)[-5:])
            out["stderr_evidence"] = {
                "line_count": len(stderr_text.splitlines()),
                "sha256": hashlib.sha256(
                    stderr_text.encode("utf-8", errors="replace")
                ).hexdigest(),
            }
        finally:
            launcher.terminate(handle)
    except Exception as exc:
        out["error"] = {"code": "DOCTOR_FAILED", "error_type": type(exc).__name__}
    out["elapsed_ms"] = int((time.time() - started) * 1000)
    return out


def main(argv: Optional[List[str]] = None) -> int:
    fake = "--fake" in (argv or sys.argv[1:])
    result = run(fake=fake)
    print("xverif_slurm_doctor:")
    for key, value in result.items():
        if isinstance(value, (dict, list)):
            value = json.dumps(value, ensure_ascii=False, sort_keys=True)
        print(f"  {key}: {value}")
    return 0 if "error" not in result else 1


if __name__ == "__main__":
    raise SystemExit(main())
