"""Shutdown contract for the MCP stdio server.

An MCP client that terminates the server must not leave the stateful sessions
(or their LSF jobs) behind, and the cleanup must run exactly once.
"""

from __future__ import annotations

import json
import os
import signal
import subprocess
import sys
import time
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]


def _read_ndjson(path: Path) -> list[dict]:
    assert path.exists(), path
    return [
        json.loads(line)
        for line in path.read_text(encoding="utf-8").splitlines()
        if line.strip()
    ]


def _server_events(log_root: Path) -> list[dict]:
    events: list[dict] = []
    for path in sorted((log_root / "owners").glob("*/logs/server.ndjson")):
        events.extend(_read_ndjson(path))
    return events


def test_cleanup_stateful_sessions_runs_exactly_once(monkeypatch) -> None:
    from xverif_mcp import server

    calls: list[str] = []

    class _Adapter:
        def __init__(self, name: str) -> None:
            self.mode = name

        def close_all(self) -> None:
            calls.append(self.mode)

    monkeypatch.setattr(server, "debug", _Adapter("xdebug"))
    monkeypatch.setattr(server, "cov", _Adapter("xcov"))
    monkeypatch.setattr(server, "_CLEANUP_COMPLETED", False)

    server._cleanup_stateful_sessions()
    server._cleanup_stateful_sessions()

    assert calls == ["xdebug", "xcov"]


def test_cleanup_stateful_sessions_reports_adapter_failure(monkeypatch) -> None:
    from xverif_mcp import server

    events: list[tuple[str, bool]] = []

    class _Broken:
        mode = "xdebug"

        def close_all(self) -> None:
            raise RuntimeError("boom")

    class _Logger:
        def try_server(self, phase, ok=True, **fields):  # type: ignore[no-untyped-def]
            events.append((phase, ok))
            return True

    monkeypatch.setattr(server, "debug", _Broken())
    monkeypatch.setattr(server, "cov", _Broken())
    monkeypatch.setattr(server, "MCP_LOGGER", _Logger())
    monkeypatch.setattr(server, "_CLEANUP_COMPLETED", False)

    server._cleanup_stateful_sessions()

    assert ("mcp.shutdown.cleanup_failed", False) in events


def test_mcp_server_cleans_up_and_exits_on_sigterm(tmp_path) -> None:
    log_root = tmp_path / "mcp-logs"
    env = dict(os.environ)
    env["XVERIF_MCP_LOG_DIR"] = str(log_root)
    env["XVERIF_HOME"] = str(REPO_ROOT)
    env["PYTHONPATH"] = os.pathsep.join(
        p for p in (
            str(REPO_ROOT / "xverif_mcp" / "src"),
            str(REPO_ROOT),
            os.environ.get("PYTHONPATH", ""),
        ) if p
    )
    proc = subprocess.Popen(
        [
            sys.executable,
            "-c",
            "from xverif_mcp.server import main; raise SystemExit(main())",
        ],
        env=env,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        # Wait until the SIGTERM handler is provably installed before signalling.
        deadline = time.monotonic() + 60.0
        while time.monotonic() < deadline:
            if any(
                event.get("phase") == "mcp.shutdown.handlers_installed"
                for event in _server_events(log_root)
            ):
                break
            if proc.poll() is not None:
                pytest.fail(f"server exited early: {proc.communicate()}")
            time.sleep(0.1)
        else:  # pragma: no cover - timeout path
            pytest.fail("server never published its shutdown handler")
        proc.send_signal(signal.SIGTERM)
        proc.wait(timeout=60)
    finally:
        if proc.poll() is None:  # pragma: no cover - defensive
            proc.kill()
            proc.wait(timeout=30)

    assert proc.returncode == 128 + signal.SIGTERM, proc.stderr.read() if proc.stderr else ""
    phases = [event.get("phase") for event in _server_events(log_root)]
    assert "mcp.shutdown.cleanup_end" in phases
    assert "mcp.shutdown.cleanup_timeout" not in phases


def test_xverif_mcp_wrapper_execs_python_and_forwards_sigterm(tmp_path) -> None:
    log_root = tmp_path / "mcp-logs"
    env = dict(os.environ)
    env["XVERIF_MCP_LOG_DIR"] = str(log_root)
    env["PYTHON"] = sys.executable
    env.pop("PYTHONPATH", None)
    proc = subprocess.Popen(
        [str(REPO_ROOT / "tools" / "xverif-mcp")],
        env=env,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    try:
        deadline = time.monotonic() + 60.0
        while time.monotonic() < deadline:
            if any(
                event.get("phase") == "mcp.shutdown.handlers_installed"
                for event in _server_events(log_root)
            ):
                break
            if proc.poll() is not None:
                pytest.fail(f"server exited early: {proc.communicate()}")
            time.sleep(0.1)
        else:  # pragma: no cover - timeout path
            pytest.fail("wrapper never reached the MCP server")
        cmdline = Path(f"/proc/{proc.pid}/cmdline").read_bytes()
        assert b"xverif_mcp.server" in cmdline
        proc.send_signal(signal.SIGTERM)
        proc.wait(timeout=60)
    finally:
        if proc.poll() is None:  # pragma: no cover - defensive
            proc.kill()
            proc.wait(timeout=30)
    assert proc.returncode == 128 + signal.SIGTERM, proc.stderr.read() if proc.stderr else ""
    phases = [event.get("phase") for event in _server_events(log_root)]
    assert "mcp.shutdown.cleanup_end" in phases


def test_cleanup_stateful_sessions_waits_for_in_progress_cleanup(monkeypatch) -> None:
    import threading
    from xverif_mcp import server

    started = threading.Event()
    finished = threading.Event()
    waiter_saw_finished = False

    class _SlowAdapter:
        mode = "xdebug"

        def close_all(self) -> None:
            started.set()
            time.sleep(0.2)
            finished.set()

    class _NoopAdapter:
        mode = "xcov"

        def close_all(self) -> None:
            return None

    monkeypatch.setattr(server, "debug", _SlowAdapter())
    monkeypatch.setattr(server, "cov", _NoopAdapter())
    monkeypatch.setattr(server, "_CLEANUP_COMPLETED", False)
    monkeypatch.setattr(server, "_CLEANUP_EVENT", None)

    t1 = threading.Thread(target=server._cleanup_stateful_sessions)
    t1.start()
    assert started.wait(timeout=2.0)

    def _reentrant() -> None:
        nonlocal waiter_saw_finished
        server._cleanup_stateful_sessions(wait_timeout_sec=2.0)
        waiter_saw_finished = finished.is_set()

    t2 = threading.Thread(target=_reentrant)
    t2.start()
    t1.join(timeout=3.0)
    t2.join(timeout=3.0)
    assert waiter_saw_finished is True


def test_lsf_run_bkill_treats_already_finished_as_idempotent(tmp_path) -> None:
    import sys
    from xverif_loop.config import resolve_mcp_runtime_config
    from xverif_loop.logging import resolve_logger
    from xverif_loop.sessions.launchers import _run_bkill

    bkill_script = tmp_path / "bkill_already_finished.py"
    bkill_script.write_text(
        f"#!{sys.executable}\n"
        "import sys\n"
        "sys.stderr.write('Job <999>: Job has already finished\\n')\n"
        "sys.exit(255)\n",
        encoding="utf-8",
    )
    bkill_script.chmod(0o755)
    env = {
        "XVERIF_MCP_BACKEND": "lsf",
        "XVERIF_LSF_BKILL": str(bkill_script),
        "XVERIF_MCP_LOG_DIR": str(tmp_path / "logs"),
    }
    runtime = resolve_mcp_runtime_config(env)
    logger = resolve_logger(runtime)
    result = _run_bkill(job_id="999", alias="s0", runtime=runtime, logger=logger)
    assert result["ok"] is True
    assert result["status"] == "already_finished"
