"""UDS JSONL tests for the SDK-free loop wrapper."""

from __future__ import annotations

import json
import shlex
import socket
import stat
import sys
import threading
import time
from pathlib import Path

import pytest

from xverif_loop.wrapper import LoopWrapperServer, LoopWrapperService, send_requests


def _make_fake_loop(path: Path, *, protocol: str, api_version: str, slow_query: bool = False) -> str:
    path.write_text(
        f"""#!/usr/bin/env python3
import json, os, sys, time

print(json.dumps({{"type":"ready","protocol":{protocol!r},"version":1,"pid":os.getpid()}}))
sys.stdout.flush()

for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    req = json.loads(line)
    rid = req.get("request_id", req.get("id", "unknown"))
    action = req.get("action", "")
    output = req.get("output", {{}})
    wants_json = (output.get("format") == "json" or
                  output.get("response_format") == "json" or
                  req.get("payload_format") == "json")
    if action == "stdio.quit":
        rsp = {{"id": rid, "ok": True, "payload_format": "json", "json": {{"ok": True, "action": "stdio.quit"}}}}
        print(json.dumps(rsp)); sys.stdout.flush(); sys.exit(0)
    if action == "session.open":
        name = req.get("args", {{}}).get("name", "fake")
        if {api_version!r} == "xcov":
            result = {{
                "ok": True,
                "api_version": "xcov.v1",
                "request_id": rid,
                "action": action,
                "summary": {{
                    "total_count": 1,
                    "returned_count": 1,
                    "response_truncated": False,
                    "scan_complete": True,
                    "analysis_complete": True,
                    "truncation_scopes": [],
                }},
                "data": {{
                    "session": {{
                        "session_id": name,
                        "state": "alive",
                        "vdb": req.get("target", {{}}).get("vdb"),
                        "test_count": 1,
                        "top_scope_count": 1,
                        "worker": "fake",
                    }},
                    "resource_snapshot": {{
                        "vdb": req.get("target", {{}}).get("vdb"),
                        "run_manifest": None,
                    }},
                }},
                "warnings": [],
            }}
        else:
            result = {{"ok": True, "action": action,
                       "session": {{"session_id": name, "mode": "fake"}},
                       "summary": {{"status": "opened"}}}}
    else:
        if {slow_query!r}:
            time.sleep(999)
        if {api_version!r} == "xcov":
            result = {{
                "ok": True,
                "api_version": "xcov.v1",
                "request_id": rid,
                "action": action,
                "summary": {{
                    "total_count": 0,
                    "returned_count": 0,
                    "response_truncated": False,
                    "scan_complete": True,
                    "analysis_complete": True,
                    "truncation_scopes": [],
                }},
                "data": {{"echo_args": req.get("args", {{}})}},
                "warnings": [],
            }}
        else:
            result = {{"ok": True, "action": action, "summary": {{"echo_args": req.get("args", {{}})}}}}
    if {api_version!r} == "xcov":
        rsp = {{"id": rid, "ok": True, "payload_format": "xout",
               "json": result, "xout": "@xcov.v1 ok action=" + action + " request_id=unit\\n"}}
    elif wants_json:
        rsp = {{"id": rid, "ok": True, "payload_format": "json", "json": result}}
    else:
        rsp = {{"id": rid, "ok": True, "payload_format": "xout", "xout": "@{api_version}." + action + ".v1\\n"}}
    print(json.dumps(rsp)); sys.stdout.flush()
""",
        encoding="utf-8",
    )
    path.chmod(0o755)
    return str(path)


def _start_server(tmp_path: Path, service: LoopWrapperService) -> tuple[LoopWrapperServer, threading.Thread, str]:
    sock = str(tmp_path / "wrapper.sock")
    server = LoopWrapperServer(sock, service=service)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    server.wait_until_ready(timeout_sec=5.0)
    return server, thread, sock


def _send_raw(socket_path: str, payload: str) -> dict:
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as sock:
        sock.connect(socket_path)
        reader = sock.makefile("r", encoding="utf-8")
        writer = sock.makefile("w", encoding="utf-8")
        writer.write(payload + "\n")
        writer.flush()
        return json.loads(reader.readline())


def _read_ndjson(path: Path) -> list[dict]:
    assert path.exists(), path
    return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]


def _session_log(root: Path, alias: str, name: str) -> list[dict]:
    paths = sorted(
        (root / "sessions" / alias).glob(f"owners/*/{name}.ndjson")
    )
    assert paths
    return [event for path in paths for event in _read_ndjson(path)]


def _server_log(root: Path) -> list[dict]:
    events: list[dict] = []
    for name in ("server.ndjson", "uds.ndjson"):
        for path in sorted((root / "owners").glob(f"*/logs/{name}")):
            events.extend(_read_ndjson(path))
    return events


def _wait_for_phase(proc, log_root: Path, phase: str, *, timeout: float = 60.0) -> None:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if any(event.get("phase") == phase for event in _server_log(log_root)):
            return
        if proc.poll() is not None:
            pytest.fail(f"manager exited early: {proc.communicate()}")
        time.sleep(0.05)
    pytest.fail(f"manager never logged {phase}")


def _spawn_manager(sock: str, log_root: Path):
    import os
    import subprocess

    env = dict(os.environ)
    env["XVERIF_LOOP_LOG_DIR"] = str(log_root)
    env["XVERIF_LOOP_BACKEND"] = "direct"
    env["PYTHONPATH"] = os.pathsep.join(
        p for p in (
            str(Path(__file__).resolve().parents[1] / "src"),
            os.environ.get("PYTHONPATH", ""),
        ) if p
    )
    return subprocess.Popen(
        [
            sys.executable,
            "-c",
            "from xverif_loop.wrapper import server_main; "
            "raise SystemExit(server_main())",
            "--socket",
            sock,
        ],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )


def test_loop_wrapper_manager_runs_cleanup_on_sigterm(tmp_path):
    """A SIGTERM manager must clean up and exit instead of dying abruptly."""

    import signal

    log_root = tmp_path / "logs"
    sock = str(tmp_path / "wrapper.sock")
    proc = _spawn_manager(sock, log_root)
    try:
        _wait_for_phase(proc, log_root, "uds.listen.ready")
        assert Path(sock).exists(), "manager socket was not published"

        proc.send_signal(signal.SIGTERM)
        proc.wait(timeout=30)
    finally:
        if proc.poll() is None:  # pragma: no cover - defensive
            proc.kill()
            proc.wait(timeout=30)

    assert proc.returncode == 0
    assert not Path(sock).exists(), "shutdown must remove the published socket"
    phases = [event.get("phase") for event in _server_log(log_root)]
    assert "uds.shutdown.signal" in phases
    assert "uds.shutdown.cleanup.begin" in phases
    assert "uds.shutdown.cleanup.end" in phases


def test_loop_wrapper_cleanup_is_idempotent_on_repeated_signals(tmp_path):
    import signal

    log_root = tmp_path / "logs"
    sock = str(tmp_path / "wrapper.sock")
    proc = _spawn_manager(sock, log_root)
    try:
        _wait_for_phase(proc, log_root, "uds.listen.ready")
        assert Path(sock).exists()
        proc.send_signal(signal.SIGTERM)
        proc.send_signal(signal.SIGTERM)
        proc.wait(timeout=30)
    finally:
        if proc.poll() is None:  # pragma: no cover - defensive
            proc.kill()
            proc.wait(timeout=30)

    phases = [event.get("phase") for event in _server_log(log_root)]
    assert phases.count("uds.shutdown.cleanup.begin") == 1
    assert phases.count("uds.shutdown.cleanup.end") == 1


def test_loop_wrapper_releases_active_request_after_dispatch_exception(tmp_path, monkeypatch):
    monkeypatch.setenv("XVERIF_LOOP_LOG_DIR", str(tmp_path / "logs"))
    service = LoopWrapperService(mode="direct", xdebug_bin="false", xcov_bin="false")

    def crash(request):
        raise RuntimeError("dispatch exploded")

    monkeypatch.setattr(service, "dispatch", crash)
    server = LoopWrapperServer(str(tmp_path / "wrapper.sock"), service=service)
    left, right = socket.socketpair()
    errors: list[BaseException] = []

    def run_client() -> None:
        try:
            server._handle_client(left)
        except BaseException as exc:  # noqa: BLE001 - captured for assertion
            errors.append(exc)

    thread = threading.Thread(target=run_client, daemon=True)
    thread.start()
    try:
        right.sendall(b'{"id":"a","method":"server.ping","params":{}}\n')
        right.shutdown(socket.SHUT_WR)
        thread.join(timeout=5)
        assert not thread.is_alive()
    finally:
        right.close()
    assert len(errors) == 1
    assert server._active_requests == 0


def test_loop_wrapper_socket_and_parent_permissions_are_owner_only(tmp_path, monkeypatch):
    monkeypatch.setenv("XVERIF_LOOP_LOG_DIR", str(tmp_path / "logs"))
    socket_dir = tmp_path / "private" / "loop"
    socket_path = socket_dir / "wrapper.sock"
    service = LoopWrapperService(mode="direct", xdebug_bin="false", xcov_bin="false")
    server = LoopWrapperServer(str(socket_path), service=service)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        server.wait_until_ready(timeout_sec=5.0)
        assert stat.S_IMODE(socket_dir.stat().st_mode) == 0o700
        assert stat.S_IMODE(socket_path.stat().st_mode) == 0o600
    finally:
        server.shutdown()
        thread.join(timeout=5)


def test_loop_wrapper_prunes_finished_client_threads(tmp_path, monkeypatch):
    monkeypatch.setenv("XVERIF_LOOP_LOG_DIR", str(tmp_path / "logs"))
    service = LoopWrapperService(mode="direct", xdebug_bin="false", xcov_bin="false")
    server, thread, sock = _start_server(tmp_path, service)
    try:
        for index in range(5):
            response = send_requests(
                sock,
                [{"id": f"ping-{index}", "method": "server.ping", "params": {}}],
            )[0]
            assert response["ok"] is True
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline and server._threads:
            time.sleep(0.05)
        assert server._threads == []
    finally:
        server.shutdown()
        thread.join(timeout=5)


@pytest.mark.parametrize("kind", ("file", "symlink"))
def test_loop_wrapper_rejects_unsafe_existing_socket_path(tmp_path, monkeypatch, kind):
    monkeypatch.setenv("XVERIF_LOOP_LOG_DIR", str(tmp_path / "logs"))
    target = tmp_path / "target"
    target.write_text("do not delete")
    socket_path = tmp_path / "wrapper.sock"
    if kind == "file":
        socket_path.write_text("do not delete")
    else:
        socket_path.symlink_to(target)
    server = LoopWrapperServer(str(socket_path), service=LoopWrapperService(mode="direct"))
    with pytest.raises(RuntimeError, match="SOCKET_PATH_UNSAFE"):
        server.serve_forever()
    assert target.read_text() == "do not delete"


def test_loop_wrapper_reports_bad_requests(tmp_path, monkeypatch):
    monkeypatch.setenv("XVERIF_LOOP_LOG_DIR", str(tmp_path / "logs"))
    debug = _make_fake_loop(tmp_path / "fake_xdebug", protocol="xdebug-stdio-loop", api_version="xdebug")
    cov = _make_fake_loop(tmp_path / "fake_xcov", protocol="xcov-stdio-loop", api_version="xcov")
    service = LoopWrapperService(mode="direct", xdebug_bin=debug, xcov_bin=cov)
    server, thread, sock = _start_server(tmp_path, service)
    try:
        invalid = _send_raw(sock, "{private-invalid-json")
        assert invalid["ok"] is False
        assert invalid["error"]["code"] == "INVALID_JSON"
        assert invalid["error"]["message"] == (
            "request must be one strict JSON object"
        )
        non_finite = _send_raw(
            sock,
            '{"id":"private-request-id","method":"server.ping",'
            '"params":{"value":NaN}}',
        )
        assert non_finite["ok"] is False
        assert non_finite["error"]["code"] == "INVALID_JSON"
        unknown = send_requests(sock, [{"id": "u", "method": "missing.method", "params": {}}])[0]
        assert unknown["ok"] is False
        assert unknown["error"]["code"] == "UNKNOWN_METHOD"
        missing = send_requests(
            sock,
            [{
                "id": "m",
                "method": "debug.query",
                "params": {"session_id": "d0"},
            }],
        )[0]
        assert missing["ok"] is False
        assert missing["error"]["code"] == "INVALID_PARAMS"
        unsupported_output = send_requests(sock, [{
            "id": "o",
            "method": "debug.query",
            "params": {
                "session_id": "d0",
                "action": "value.at",
                "output": {"response_format": "json"},
            },
        }])[0]
        assert unsupported_output["ok"] is False
        assert unsupported_output["error"]["code"] == "INVALID_PARAMS"
        for method, params in (
            ("debug.session.doctor", {"session": "d0"}),
            ("debug.session.close", {"name": "d0"}),
            ("debug.query", {"session": "d0", "action": "value.at"}),
            ("cov.session.doctor", {"session": "c0"}),
            ("cov.session.close", {"name": "c0"}),
            ("cov.session.kill", {"session": "c0"}),
            ("cov.query", {"session": "c0", "action": "code_coverage.summary"}),
        ):
            legacy = send_requests(
                sock,
                [{"id": "legacy", "method": method, "params": params}],
            )[0]
            assert legacy["ok"] is False
            assert legacy["error"]["code"] == "INVALID_PARAMS"
            assert "unexpected params" in legacy["error"]["message"]
        invalid_shutdown = send_requests(
            sock,
            [{
                "id": "shutdown-invalid",
                "method": "server.shutdown",
                "params": False,
            }],
        )[0]
        assert invalid_shutdown["ok"] is False
        assert invalid_shutdown["error"]["code"] == "INVALID_REQUEST"
        still_running = send_requests(
            sock,
            [{"id": "still-running", "method": "server.ping", "params": {}}],
        )[0]
        assert still_running["ok"] is True
    finally:
        server.shutdown()
        thread.join(timeout=5)


@pytest.mark.parametrize(
    "request_payload",
    [
        False,
        [],
        {"id": "case", "method": "server.ping"},
        {"id": "case", "params": {}},
        {"method": "server.ping", "params": {}},
        {
            "id": "case",
            "method": "server.ping",
            "params": {},
            "unknown": True,
        },
        {"id": 1, "method": "server.ping", "params": {}},
        {"id": False, "method": "server.ping", "params": {}},
        {"id": "case", "method": False, "params": {}},
        {"id": "case", "method": "server.ping", "params": False},
        {"id": "case", "method": "server.ping", "params": []},
    ],
)
def test_loop_wrapper_envelope_is_exact_and_closed(request_payload):
    service = LoopWrapperService(
        mode="direct",
        xdebug_bin="false",
        xcov_bin="false",
    )
    rsp = service.dispatch(request_payload)
    assert rsp["ok"] is False
    assert rsp["error"]["code"] == "INVALID_REQUEST"


@pytest.mark.parametrize(
    ("method", "params"),
    [
        ("server.ping", {"unknown": True}),
        ("debug.session.list", {"verbose": 1}),
        ("debug.session.list", {"include_tombstones": "false"}),
        ("debug.session.open", {"name": 1, "fsdb": "wave.fsdb"}),
        ("debug.session.open", {"name": "case", "fsdb": False}),
        ("debug.session.open", {"name": "case", "fsdb": ""}),
        (
            "debug.query",
            {"session_id": "case", "action": "value.at", "args": False},
        ),
        (
            "debug.query",
            {"session_id": "case", "action": "value.at", "args": []},
        ),
        (
            "debug.query",
            {"session_id": "case", "action": "value.at", "args": None},
        ),
        (
            "debug.query",
            {"session_id": "case", "action": "value.at", "limits": False},
        ),
        (
            "debug.query",
            {
                "session_id": "case",
                "action": "value.at",
                "output_format": 1,
            },
        ),
        (
            "debug.query",
            {
                "session_id": "case",
                "action": "value.at",
                "output_format": "yaml",
            },
        ),
        (
            "cov.query",
            {
                "session_id": "case",
                "action": "code_coverage.summary",
                "args": False,
            },
        ),
        (
            "cov.session.doctor",
            {"session_id": 1, "verbose": False},
        ),
        ("cov.session.gc", {"verbose": 0}),
    ],
)
def test_loop_wrapper_method_params_use_exact_types(method, params):
    service = LoopWrapperService(
        mode="direct",
        xdebug_bin="false",
        xcov_bin="false",
    )
    rsp = service.dispatch(
        {"id": "contract", "method": method, "params": params},
    )
    assert rsp["ok"] is False
    assert rsp["error"]["code"] == "INVALID_PARAMS"


def test_loop_wrapper_query_timeout_returns_error(tmp_path, monkeypatch):
    monkeypatch.setenv("XVERIF_LOOP_LOG_DIR", str(tmp_path / "logs"))
    debug = _make_fake_loop(
        tmp_path / "fake_xdebug",
        protocol="xdebug-stdio-loop",
        api_version="xdebug",
        slow_query=True,
    )
    cov = _make_fake_loop(tmp_path / "fake_xcov", protocol="xcov-stdio-loop", api_version="xcov")
    service = LoopWrapperService(
        mode="direct",
        xdebug_bin=debug,
        xcov_bin=cov,
        startup_timeout_sec=2.0,
        request_timeout_sec=0.2,
    )
    server, thread, sock = _start_server(tmp_path, service)
    try:
        open_rsp = send_requests(sock, [
            {"id": "open", "method": "debug.session.open", "params": {"name": "slow", "fsdb": "wave.fsdb"}}
        ])[0]
        assert open_rsp["ok"] is True
        query_rsp = send_requests(sock, [
            {"id": "query", "method": "debug.query", "params": {
                "session_id": "slow", "action": "value.at", "args": {"signal": "clk"}, "output_format": "json"}}
        ], timeout_sec=2.0)[0]
        assert query_rsp["ok"] is False
        assert query_rsp["error"]["code"] == "SESSION_LOST"
    finally:
        server.shutdown()
        thread.join(timeout=5)


def test_loop_wrapper_logs_invalid_json_and_redacts_paths(tmp_path, monkeypatch):
    log_root = tmp_path / "logs"
    private_dir = tmp_path / "very" / "private"
    private_dir.mkdir(parents=True)
    private_fsdb = private_dir / "wave.fsdb"
    monkeypatch.setenv("XVERIF_LOOP_LOG_DIR", str(log_root))
    debug = _make_fake_loop(tmp_path / "fake_xdebug", protocol="xdebug-stdio-loop", api_version="xdebug")
    cov = _make_fake_loop(tmp_path / "fake_xcov", protocol="xcov-stdio-loop", api_version="xcov")
    service = LoopWrapperService(mode="direct", xdebug_bin=debug, xcov_bin=cov)
    server, thread, sock = _start_server(tmp_path, service)
    try:
        invalid = _send_raw(sock, "{private-invalid-json")
        assert invalid["ok"] is False
        non_finite = _send_raw(
            sock,
            '{"id":"private-request-id","method":"server.ping",'
            '"params":{"value":NaN}}',
        )
        assert non_finite["ok"] is False
        opened = send_requests(sock, [
            {"id": "open", "method": "debug.session.open", "params": {"name": "redact", "fsdb": str(private_fsdb)}}
        ])[0]
        assert opened["ok"] is True
    finally:
        server.shutdown()
        thread.join(timeout=5)

    uds_text = "\n".join(
        path.read_text(encoding="utf-8")
        for path in sorted(log_root.glob("owners/*/logs/uds.ndjson"))
    )
    session_text = "\n".join(
        path.read_text(encoding="utf-8")
        for path in sorted(
            (log_root / "sessions" / "redact").glob(
                "owners/*/session.ndjson"
            )
        )
    )
    assert "uds.request.invalid_json" in uds_text
    assert "private-invalid-json" not in uds_text
    assert "private-request-id" not in uds_text
    assert "wave.fsdb" in session_text
    assert str(private_dir) not in session_text
    assert str(tmp_path) not in uds_text


def test_loop_wrapper_fake_lsf_logs_job_and_cleanup(tmp_path, monkeypatch):
    log_root = tmp_path / "logs"
    monkeypatch.setenv("XVERIF_LOOP_LOG_DIR", str(log_root))
    monkeypatch.setenv("XVERIF_LOOP_FAKE_LSF", "1")
    monkeypatch.setenv("FAKE_BSUB_STDOUT_NOISE_BEFORE_READY", "1")
    monkeypatch.setenv(
        "XVERIF_LSF_BKILL",
        shlex.join([sys.executable, "-c", "raise SystemExit(0)"]),
    )
    debug = _make_fake_loop(tmp_path / "fake_xdebug", protocol="xdebug-stdio-loop", api_version="xdebug")
    cov = _make_fake_loop(tmp_path / "fake_xcov", protocol="xcov-stdio-loop", api_version="xcov")
    service = LoopWrapperService(
        mode="lsf",
        xdebug_bin=debug,
        xcov_bin=cov,
        startup_timeout_sec=3.0,
        request_timeout_sec=3.0,
    )
    server, thread, sock = _start_server(tmp_path, service)
    try:
        responses = send_requests(sock, [
            {"id": "open", "method": "debug.session.open", "params": {"name": "lsfcase", "fsdb": "wave.fsdb"}},
            {
                "id": "close",
                "method": "debug.session.close",
                "params": {"session_id": "lsfcase"},
            },
        ], timeout_sec=10.0)
        assert [r["ok"] for r in responses] == [True, True]
    finally:
        server.shutdown()
        thread.join(timeout=5)

    lsf_events = _session_log(log_root, "lsfcase", "lsf")
    phases = [e["phase"] for e in lsf_events]
    assert "launcher.lsf.start" in phases
    assert "bsub.start" in phases
    assert "job_id.detected" in phases
    assert any(e.get("job_id") == "123" for e in lsf_events)
    assert any(e["phase"].startswith("bkill.") for e in lsf_events)

def test_loop_wrapper_session_open_requires_target_and_close_validates_mode():
    service = LoopWrapperService(mode="direct", xdebug_bin="false", xcov_bin="false")
    missing_target = service.dispatch({
        "id": "open",
        "method": "debug.session.open",
        "params": {"name": "case"},
    })
    assert missing_target["ok"] is False
    assert missing_target["error"]["code"] == "INVALID_PARAMS"
    assert "provide one of" in missing_target["error"]["message"]

    invalid_close = service.dispatch({
        "id": "close",
        "method": "debug.session.close",
        "params": {"session_id": "all", "mode": "yaml"},
    })
    assert invalid_close["ok"] is False
    assert invalid_close["error"]["code"] in {"INVALID_ARGUMENT", "INVALID_PARAMS"}


def test_loop_wrapper_native_request_rejects_bad_tool_and_format():
    service = LoopWrapperService(mode="direct", xdebug_bin="false", xcov_bin="false")
    bad_tool = service.dispatch({
        "id": "native",
        "method": "native.request",
        "params": {
            "tool": "xdbg",
            "request": {"action": "session.ping", "args": {}},
            "output_format": "json",
        },
    })
    assert bad_tool["ok"] is False
    assert bad_tool["error"]["code"] == "INVALID_PARAMS"

    bad_format = service.dispatch({
        "id": "native",
        "method": "native.request",
        "params": {
            "tool": "xdebug",
            "request": {"action": "session.ping", "args": {}},
            "output_format": "yaml",
        },
    })
    assert bad_format["ok"] is False
    assert bad_format["error"]["code"] == "INVALID_PARAMS"


def test_loop_wrapper_shutdown_and_idle_shutdown_are_explicit():
    service = LoopWrapperService(
        mode="direct",
        xdebug_bin="false",
        xcov_bin="false",
        sdk_free_scheduler_manager=True,
    )
    shutdown = service.dispatch({
        "id": "shutdown",
        "method": "server.shutdown",
        "params": {},
    })
    assert shutdown["ok"] is True
    assert shutdown["result"]["shutdown"] is True

    idle = service.dispatch({
        "id": "idle",
        "method": "server.shutdown_if_idle",
        "params": {},
    })
    assert idle["ok"] is True
    assert idle["result"]["shutdown"] is True


def test_loop_wrapper_native_session_open_without_name_is_transient():
    service = LoopWrapperService(mode="direct", xdebug_bin="false", xcov_bin="false")
    response = service.dispatch({
        "id": "transient",
        "method": "native.request",
        "params": {
            "tool": "xdebug",
            "request": {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "args": {},
            },
            "output_format": "json",
        },
    })
    if response["ok"] is False:
        assert response["error"]["code"] != "SESSION_OPEN_FAILED"
