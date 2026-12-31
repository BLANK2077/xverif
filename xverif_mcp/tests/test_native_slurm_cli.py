"""Process tests for the native-compatible SDK-free Slurm frontends."""

from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess

from test_native_lsf_cli import _fake_tool


ROOT = Path(__file__).resolve().parents[2]


def _environment(tmp_path: Path) -> dict[str, str]:
    home = tmp_path / "home"
    xverif_home = tmp_path / "xverif-home"
    _fake_tool(xverif_home / "tools" / "xdebug", tool="xdebug")
    _fake_tool(xverif_home / "tools" / "xcov", tool="xcov")
    env = dict(os.environ)
    env.update({
        "HOME": str(home),
        "XVERIF_HOME": str(xverif_home),
        "XVERIF_SLURM_CLI_SOCKET": str(tmp_path / "manager.sock"),
        "XVERIF_SLURM_CLI_LOG_DIR": str(tmp_path / "logs"),
        "XVERIF_SLURM_CLI_FAKE_SLURM": "1",
        "XVERIF_SLURM_CLI_IDLE_TIMEOUT_SEC": "1",
        "XVERIF_SLURM_CLI_STARTUP_TIMEOUT_SEC": "10",
        "XVERIF_SLURM_CLI_REQUEST_TIMEOUT_SEC": "10",
        "PYTHON": os.environ.get("PYTHON", os.sys.executable),
        "PYTHONPATH": os.pathsep.join([
            str(ROOT / "xverif_mcp" / "src"),
            str(ROOT),
            env.get("PYTHONPATH", ""),
        ]),
    })
    return env


def _run(tool: str, request: dict, env: dict[str, str], *extra: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(ROOT / "tools" / f"{tool}_slurm"), "--json", *extra, "-"],
        input=json.dumps(request) + "\n",
        text=True,
        encoding="utf-8",
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        cwd=ROOT,
        timeout=30,
        check=False,
    )


def test_native_slurm_frontends_reject_public_stdio_loop(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    for tool in ("xdebug", "xcov"):
        result = subprocess.run(
            [str(ROOT / "tools" / f"{tool}_slurm"), "--stdio-loop"],
            text=True,
            capture_output=True,
            env=env,
            cwd=ROOT,
            timeout=20,
            check=False,
        )
        assert result.returncode == 2
        assert "SLURM" in result.stderr


def test_native_slurm_xdebug_and_xcov_round_trip(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    open_request = {
        "request_id": "open-1",
        "api_version": "xdebug.v1",
        "action": "session.open",
        "target": {"fsdb": "t.fsdb"},
        "args": {"name": "slurm_case"},
    }
    result = _run("xdebug", open_request, env)
    assert result.returncode == 0, result.stderr
    payload = json.loads(result.stdout)
    assert payload["ok"] is True

    query_request = {
        "request_id": "q-1",
        "api_version": "xcov.v1",
        "action": "session.open",
        "target": {"vdb": "t.vdb"},
        "args": {"name": "slurm_cov"},
    }
    result = _run("xcov", query_request, env)
    assert result.returncode == 0, result.stderr
    assert json.loads(result.stdout)["ok"] is True


def test_native_slurm_log_passthrough_uses_salloc(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    completed = subprocess.run(
        [str(ROOT / "tools" / "xdebug_slurm"), "log", "doctor"],
        text=True,
        capture_output=True,
        env=env,
        cwd=ROOT,
        timeout=30,
        check=False,
    )
    assert completed.returncode == 0, completed.stderr
    assert "xdebug fake log doctor" in completed.stdout


def test_native_slurm_salloc_args_cache_overrides_and_fingerprint_reload(
    tmp_path: Path,
) -> None:
    env = _environment(tmp_path)
    for stray in (
        "XVERIF_SLURM_SESSION_PARTITION",
        "XVERIF_SLURM_SALLOC",
        "XVERIF_SLURM_SALLOC_ARGS",
        "XDEBUG_ANALYSIS_CACHE_MAX_BYTES",
        "XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES",
    ):
        env.pop(stray, None)
    capture = tmp_path / "slurm_open_args.json"
    cov_capture = tmp_path / "slurm_cov_open_args.json"
    for tool_name, api_ver, proto, cap_path in (
        ("xdebug", "xdebug.v1", "xdebug-stdio-loop", capture),
        ("xcov", "xcov.v1", "xcov-stdio-loop", cov_capture),
    ):
        tool_path = Path(env["XVERIF_HOME"]) / "tools" / tool_name
        tool_path.write_text(
            f"""#!/usr/bin/env python3
import json, os, sys
if "--stdio-loop" not in sys.argv:
    raise SystemExit(0)
print(json.dumps({{"type": "ready", "protocol": {proto!r}, "version": 1, "pid": os.getpid()}}), flush=True)
for line in sys.stdin:
    req = json.loads(line)
    act = req.get("action", "")
    rid = req.get("request_id", "r")
    if act == "stdio.quit":
        print(json.dumps({{"id": rid, "ok": True, "payload_format": "json", "json": {{"ok": True}}}}), flush=True)
        raise SystemExit(0)
    if act == "session.open":
        with open({str(cap_path)!r}, "w", encoding="utf-8") as fh:
            json.dump(req.get("args", {{}}), fh)
        payload = {{"ok": True, "api_version": {api_ver!r}, "action": act,
                    "session": {{"session_id": req["args"]["name"]}},
                    "data": {{"session": {{"session_id": req["args"]["name"]}}}},
                    "summary": {{"status": "opened"}}}}
    else:
        payload = {{"ok": True, "api_version": {api_ver!r}, "action": act, "summary": {{"ok": True}}}}
    print(json.dumps({{"id": rid, "ok": True, "payload_format": "json", "json": payload}}), flush=True)
""",
            encoding="utf-8",
        )
        tool_path.chmod(0o755)

    # Invalid XVERIF_SLURM_SALLOC_ARGS returns CONFIG_ERROR directly.
    bad_env = dict(env, XVERIF_SLURM_SALLOC_ARGS="--nice /bin/sh")
    bad = _run("xdebug", {
        "api_version": "xdebug.v1",
        "action": "session.open",
        "target": {"fsdb": "w.fsdb"},
        "args": {"name": "slurm_bad_cfg"},
    }, bad_env)
    assert bad.returncode == 1
    assert json.loads(bad.stdout)["error"]["code"] == "CONFIG_ERROR"

    # Valid XVERIF_SLURM_SALLOC_ARGS + per-session salloc_args & cache overrides work E2E.
    env_a = dict(env, XVERIF_SLURM_SALLOC_ARGS="--partition=small --mem=16G")
    opened = _run("xdebug", {
        "api_version": "xdebug.v1",
        "action": "session.open",
        "target": {"fsdb": "postsim.fsdb"},
        "args": {
            "name": "slurm_e2e",
            "salloc_args": "--partition=bigmem --mem=256G -c 8 --nice=100",
            "npi_vc_cache_max_bytes": 67108864,
            "analysis_cache_max_bytes": 2 * 1024**3,
            "analysis_cache_hard_max_bytes": 16 * 1024**3,
        },
    }, env_a)
    assert opened.returncode == 0, opened.stderr + opened.stdout
    native_args = json.loads(capture.read_text(encoding="utf-8"))
    assert "salloc_args" not in native_args and "queue" not in native_args
    assert native_args["npi_vc_cache_max_bytes"] == 67108864
    assert native_args["analysis_cache_hard_max_bytes"] == 16 * 1024**3

    # Changing XVERIF_SLURM_SALLOC_ARGS while session is live triggers CONFIG_MISMATCH.
    env_b = dict(env, XVERIF_SLURM_SALLOC_ARGS="--partition=bigmem --mem=256G")
    mismatch = _run("xdebug", {
        "api_version": "xdebug.v1",
        "action": "value.at",
        "target": {"session_id": "slurm_e2e"},
        "args": {},
    }, env_b)
    assert mismatch.returncode == 1
    assert json.loads(mismatch.stdout)["error"]["code"] == "CONFIG_MISMATCH"

    closed = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "slurm-close-1",
        "action": "session.close",
        "target": {"session_id": "slurm_e2e"},
        "args": {},
    }, env_a)
    assert closed.returncode == 0, closed.stderr + closed.stdout

    # After closing live session, changing XVERIF_SLURM_SALLOC_ARGS evicts the idle manager & reloads cleanly!
    reloaded = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "slurm-reload-open",
        "action": "session.open",
        "target": {"fsdb": "postsim2.fsdb"},
        "args": {"name": "slurm_reloaded"},
    }, env_b)
    assert reloaded.returncode == 0, reloaded.stderr + reloaded.stdout
    closed2 = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "slurm-close-2",
        "action": "session.close",
        "target": {"session_id": "slurm_reloaded"},
        "args": {},
    }, env_b)
    assert closed2.returncode == 0, closed2.stderr + closed2.stdout

    # P2-2: Invalid idle timeout returns CONFIG_ERROR directly without crashing daemon.
    bad_idle = _run("xdebug", {
        "api_version": "xdebug.v1",
        "action": "session.open",
        "target": {"fsdb": "w.fsdb"},
        "args": {"name": "slurm_bad_idle"},
    }, dict(env, XVERIF_SLURM_CLI_IDLE_TIMEOUT_SEC="0"))
    assert bad_idle.returncode == 1
    assert json.loads(bad_idle.stdout)["error"]["code"] == "CONFIG_ERROR"

    # Passthrough rejects invalid XVERIF_SLURM_SALLOC_ARGS with exit code 2 (no traceback).
    bad_pt = subprocess.run(
        [str(ROOT / "tools" / "xdebug_slurm"), "log", "doctor"],
        text=True, capture_output=True, env=bad_env, cwd=ROOT, timeout=20, check=False,
    )
    assert bad_pt.returncode == 2
    assert "ERROR:" in bad_pt.stderr

    # xcov_slurm strips & uses salloc_args cleanly without leaking to native xcov.
    cov_open = _run("xcov", {
        "api_version": "xcov.v1",
        "request_id": "cov-slurm-open",
        "action": "session.open",
        "target": {"vdb": "merged.vdb"},
        "args": {"name": "cov_slurm_salloc", "salloc_args": "--partition=bigmem --mem=128G"},
    }, env_b)
    assert cov_open.returncode == 0, cov_open.stderr + cov_open.stdout
    native_cov_args = json.loads(cov_capture.read_text(encoding="utf-8"))
    assert "salloc_args" not in native_cov_args and "queue" not in native_cov_args
    assert native_cov_args["name"] == "cov_slurm_salloc"
    cov_close = _run("xcov", {
        "api_version": "xcov.v1",
        "request_id": "cov-slurm-close",
        "action": "session.close",
        "target": {"session_id": "cov_slurm_salloc"},
        "args": {},
    }, env_b)
    assert cov_close.returncode == 0, cov_close.stderr + cov_close.stdout
