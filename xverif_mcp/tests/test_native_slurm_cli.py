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
