"""Process tests for the native-compatible SDK-free LSF frontends."""

from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import stat
import subprocess
import time


ROOT = Path(__file__).resolve().parents[2]


def _fake_tool(path: Path, *, tool: str) -> None:
    api_version = f"{tool}.v1"
    protocol = f"{tool}-stdio-loop"
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        f"""#!/usr/bin/env python3
import hashlib, json, os, sys

def environment_fingerprint():
    verified = os.environ.get("XVERIF_LSF_ENV_VERIFIED_FINGERPRINT")
    if verified:
        return verified
    raw_keys = os.environ.get("XVERIF_LSF_ENV_KEYS", "")
    if not raw_keys:
        return None
    payload = bytearray()
    for name in sorted(name for name in raw_keys.split(",") if name):
        name_bytes = name.encode("utf-8")
        payload.extend(str(len(name_bytes)).encode("ascii"))
        payload.extend(b":")
        payload.extend(name_bytes)
        if name not in os.environ:
            payload.extend(b"0")
            continue
        value_bytes = os.environ[name].encode("utf-8")
        payload.extend(b"1")
        payload.extend(str(len(value_bytes)).encode("ascii"))
        payload.extend(b":")
        payload.extend(value_bytes)
    return hashlib.sha256(payload).hexdigest()

if len(sys.argv) > 1 and sys.argv[1] == "log":
    print("{tool} fake log " + " ".join(sys.argv[2:]))
    raise SystemExit(0)
if "--stdio-loop" not in sys.argv:
    if any(arg in sys.argv for arg in ("-h", "-help", "--help")):
        print("{tool} fake help")
        raise SystemExit(0)
    raise SystemExit(2)

ready = {{"type":"ready","protocol":{protocol!r},"version":1,"pid":os.getpid()}}
fingerprint = environment_fingerprint()
if fingerprint:
    ready["environment_fingerprint"] = fingerprint
print(json.dumps(ready), flush=True)
for line in sys.stdin:
    request = json.loads(line)
    action = request.get("action", "")
    request_id = request.get("request_id", "req")
    if action == "stdio.quit":
        payload = {{"ok": True, "api_version": {api_version!r}, "action": action}}
        envelope = {{"id": request_id, "request_id": request_id, "ok": True,
                    "payload_format": "json", "json": payload}}
        print(json.dumps(envelope), flush=True)
        raise SystemExit(0)
    if action == "session.open":
        name = request.get("args", {{}}).get("name", "case")
        payload = {{"ok": True, "api_version": {api_version!r}, "action": action,
                   "session": {{"session_id": name}},
                   "data": {{"session": {{"session_id": name}}}},
                   "summary": {{"status": "opened"}}}}
    elif action == "session.close":
        payload = {{"ok": True, "api_version": {api_version!r}, "action": action,
                   "summary": {{"removed": True}}}}
    else:
        payload = {{"ok": True, "api_version": {api_version!r}, "action": action,
                   "summary": {{"fake": True}},
                   "data": {{"tool": {tool!r},
                            "request_args": request.get("args", {{}}),
                            "environment_marker": os.environ.get("SDK_FREE_TEST_MARKER")}}}}
    xout = "@{tool}.v1 ok action=" + action + "\\n"
    envelope = {{"id": request_id, "request_id": request_id, "ok": True,
                "payload_format": "json" if request.get("payload_format") == "json" else "xout",
                "json": payload, "xout": xout}}
    print(json.dumps(envelope), flush=True)
""",
        encoding="utf-8",
    )
    path.chmod(path.stat().st_mode | stat.S_IEXEC)


def _environment(tmp_path: Path) -> dict[str, str]:
    home = tmp_path / "home"
    xverif_home = tmp_path / "xverif-home"
    _fake_tool(xverif_home / "tools" / "xdebug", tool="xdebug")
    _fake_tool(xverif_home / "tools" / "xcov", tool="xcov")
    env = dict(os.environ)
    env.update({
        "HOME": str(home),
        "XVERIF_HOME": str(xverif_home),
        "XVERIF_LSF_CLI_SOCKET": str(tmp_path / "manager.sock"),
        "XVERIF_LSF_CLI_LOG_DIR": str(tmp_path / "logs"),
        "XVERIF_LSF_CLI_FAKE_LSF": "1",
        "XVERIF_LSF_CLI_IDLE_TIMEOUT_SEC": "1",
        "XVERIF_LSF_CLI_STARTUP_TIMEOUT_SEC": "10",
        "XVERIF_LSF_CLI_REQUEST_TIMEOUT_SEC": "10",
        "PYTHON": os.environ.get("PYTHON", os.sys.executable),
        "PYTHONPATH": os.pathsep.join([
            str(ROOT / "xverif_mcp" / "src"),
            str(ROOT),
            env.get("PYTHONPATH", ""),
        ]),
    })
    return env


def _write_env_config(path: Path, marker: str) -> None:
    path.write_text(json.dumps({
        "schema_version": "xverif-lsf-env.v1",
        "variables": {"SDK_FREE_TEST_MARKER": marker},
    }), encoding="utf-8")
    path.chmod(0o600)


def _run(tool: str, request: dict, env: dict[str, str], *extra: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(ROOT / "tools" / f"{tool}_lsf"), "--json", *extra, "-"],
        input=json.dumps(request) + "\n",
        text=True,
        encoding="utf-8",
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        cwd=ROOT,
        timeout=20,
        check=False,
    )


def test_native_lsf_frontends_reject_public_stdio_loop(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    for tool in ("xdebug", "xcov"):
        result = subprocess.run(
            [str(ROOT / "tools" / f"{tool}_lsf"), "--stdio-loop"],
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            cwd=ROOT,
            timeout=10,
            check=False,
        )
        assert result.returncode == 2
        assert "internal LSF protocol" in result.stderr
    assert not Path(env["XVERIF_LSF_CLI_SOCKET"]).exists()


def test_native_lsf_xdebug_and_xcov_open_query_close(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    cases = {
        "xdebug": {
            "api_version": "xdebug.v1",
            "target": {"fsdb": "waves.fsdb"},
        },
        "xcov": {
            "api_version": "xcov.v1",
            "target": {"vdb": "merged.vdb"},
        },
    }
    for tool, base in cases.items():
        name = f"{tool}_case"
        opened = _run(tool, {
            **base,
            "request_id": f"{tool}-open",
            "action": "session.open",
            "args": {"name": name},
        }, env)
        assert opened.returncode == 0, opened.stderr + opened.stdout
        assert json.loads(opened.stdout)["session"]["session_id"] == name

        action = "value.at" if tool == "xdebug" else "code_coverage.summary"
        queried = _run(tool, {
            "api_version": base["api_version"],
            "request_id": f"{tool}-query",
            "action": action,
            "target": {"session_id": name},
            "args": {},
        }, env)
        assert queried.returncode == 0, queried.stderr + queried.stdout
        assert json.loads(queried.stdout)["action"] == action

        closed = _run(tool, {
            "api_version": base["api_version"],
            "request_id": f"{tool}-close",
            "action": "session.close",
            "target": {"session_id": name},
            "args": {},
        }, env)
        assert closed.returncode == 0, closed.stderr + closed.stdout
        assert json.loads(closed.stdout)["action"] == "session.close"

    socket_path = Path(env["XVERIF_LSF_CLI_SOCKET"])
    deadline = time.monotonic() + 5
    while socket_path.exists() and time.monotonic() < deadline:
        time.sleep(0.05)
    assert not socket_path.exists()


def test_native_lsf_stateless_requests_use_temporary_loops(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    for tool in ("xdebug", "xcov"):
        result = _run(tool, {
            "api_version": f"{tool}.v1",
            "request_id": f"{tool}-actions",
            "action": "actions",
        }, env)
        assert result.returncode == 0, result.stderr + result.stdout
        payload = json.loads(result.stdout)
        assert payload["ok"] is True
        assert payload["action"] == "actions"

    guide = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "xdebug-guide",
        "action": "actions",
        "args": {"output": {"view": "guide"}},
    }, env)
    assert guide.returncode == 0, guide.stderr + guide.stdout
    assert json.loads(guide.stdout)["data"]["request_args"] == {
        "output": {"view": "guide"},
    }


def test_native_lsf_xout_and_file_inputs_match_native_surface(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    request = {
        "api_version": "xdebug.v1",
        "request_id": "xout-file",
        "action": "actions",
    }
    request_path = tmp_path / "request.json"
    request_path.write_text(json.dumps(request), encoding="utf-8")
    debug = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), str(request_path)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        cwd=ROOT,
        timeout=20,
        check=False,
    )
    assert debug.returncode == 0, debug.stderr
    assert debug.stdout == "@xdebug.v1 ok action=actions\n"

    request["api_version"] = "xcov.v1"
    request_path.write_text(json.dumps(request), encoding="utf-8")
    cov = subprocess.run(
        [str(ROOT / "tools" / "xcov_lsf"), "--request", str(request_path)],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        cwd=ROOT,
        timeout=20,
        check=False,
    )
    assert cov.returncode == 0, cov.stderr
    assert cov.stdout == "@xcov.v1 ok action=actions\n"


def test_native_lsf_help_is_local_and_xdebug_log_uses_lsf(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    socket_path = Path(env["XVERIF_LSF_CLI_SOCKET"])
    for tool, help_arg in (("xdebug", "-h"), ("xcov", "--help")):
        helped = subprocess.run(
            [str(ROOT / "tools" / f"{tool}_lsf"), help_arg],
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            cwd=ROOT,
            timeout=10,
            check=False,
        )
        assert helped.returncode == 0, helped.stderr
        assert helped.stdout == f"{tool} fake help\n"
        assert not socket_path.exists()

    logged = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "log", "doctor", "--session", "s0"],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        cwd=ROOT,
        timeout=20,
        check=False,
    )
    assert logged.returncode == 0, logged.stderr
    assert "xdebug fake log doctor --session s0" in logged.stdout
    assert not socket_path.exists()


def test_native_lsf_concurrent_first_calls_share_one_manager(tmp_path: Path) -> None:
    env = _environment(tmp_path)

    def call(index: int) -> subprocess.CompletedProcess[str]:
        return _run("xdebug", {
            "api_version": "xdebug.v1",
            "request_id": f"parallel-{index}",
            "action": "actions",
        }, env)

    with ThreadPoolExecutor(max_workers=4) as pool:
        results = list(pool.map(call, range(4)))
    for result in results:
        assert result.returncode == 0, result.stderr + result.stdout
        assert json.loads(result.stdout)["action"] == "actions"


def test_native_lsf_config_reaches_both_compute_node_backends(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    config = tmp_path / "xverif_lsf.env.json"
    _write_env_config(config, "captured-terminal")
    env["XVERIF_LSF_CLI_CONFIG"] = str(config)
    env["FAKE_BSUB_REQUIRE_ENV_ALL"] = "1"
    env["SDK_FREE_TEST_MARKER"] = "ambient"
    for tool in ("xdebug", "xcov"):
        result = _run(tool, {
            "api_version": f"{tool}.v1",
            "request_id": f"{tool}-env",
            "action": "actions",
        }, env)
        assert result.returncode == 0, result.stderr + result.stdout
        assert json.loads(result.stdout)["data"]["environment_marker"] == "captured-terminal"


def test_native_lsf_rejects_compute_node_environment_mismatch(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    config = tmp_path / "xverif_lsf.env.json"
    _write_env_config(config, "expected")
    env["XVERIF_LSF_CLI_CONFIG"] = str(config)
    env["FAKE_BSUB_REQUIRE_ENV_ALL"] = "1"
    env["FAKE_BSUB_MUTATE_ENV"] = "SDK_FREE_TEST_MARKER"
    result = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "mismatch-open",
        "action": "session.open",
        "target": {"fsdb": "waves.fsdb"},
        "args": {"name": "mismatch_case"},
    }, env)
    assert result.returncode == 1
    payload = json.loads(result.stdout)
    assert payload["error"]["code"] == "LSF_ENV_MISMATCH"


def test_native_lsf_config_change_refuses_live_manager_session(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    config = tmp_path / "xverif_lsf.env.json"
    _write_env_config(config, "first")
    env["XVERIF_LSF_CLI_CONFIG"] = str(config)
    env["FAKE_BSUB_REQUIRE_ENV_ALL"] = "1"
    opened = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "config-open",
        "action": "session.open",
        "target": {"fsdb": "waves.fsdb"},
        "args": {"name": "config_case"},
    }, env)
    assert opened.returncode == 0, opened.stderr + opened.stdout

    _write_env_config(config, "second")
    mismatched = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "config-query",
        "action": "value.at",
        "target": {"session_id": "config_case"},
        "args": {},
    }, env)
    assert mismatched.returncode == 1
    assert json.loads(mismatched.stdout)["error"]["code"] == "CONFIG_MISMATCH"

    _write_env_config(config, "first")
    closed = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "config-close",
        "action": "session.close",
        "target": {"session_id": "config_case"},
        "args": {},
    }, env)
    assert closed.returncode == 0, closed.stderr + closed.stdout

def test_native_lsf_rejects_positional_and_missing_request_argument(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    positional = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "--json", "a", "b"],
        text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env=env, cwd=ROOT, timeout=10, check=False,
    )
    assert positional.returncode == 2
    assert "usage" in positional.stderr.lower()

    missing = subprocess.run(
        [str(ROOT / "tools" / "xcov_lsf"), "--request"],
        text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env=env, cwd=ROOT, timeout=10, check=False,
    )
    assert missing.returncode == 2
    assert "requires a file" in missing.stderr.lower()


def test_native_lsf_accepts_xout_and_once(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    request = {
        "api_version": "xdebug.v1",
        "request_id": "xout-open",
        "action": "session.open",
        "target": {"fsdb": "waves.fsdb"},
        "args": {"name": "xout_case"},
    }
    xout = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "--xout", "-"],
        input=json.dumps(request) + "\n",
        text=True, encoding="utf-8", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env=env, cwd=ROOT, timeout=20, check=False,
    )
    assert xout.returncode == 0, xout.stderr + xout.stdout
    assert xout.stdout.startswith("@xdebug.")

    cov_request = {
        "api_version": "xcov.v1",
        "request_id": "once-open",
        "action": "session.open",
        "target": {"vdb": "merged.vdb"},
        "args": {"name": "once_case"},
    }
    once = subprocess.run(
        [str(ROOT / "tools" / "xcov_lsf"), "--once", "--json", "-"],
        input=json.dumps(cov_request) + "\n",
        text=True, encoding="utf-8", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env=env, cwd=ROOT, timeout=20, check=False,
    )
    assert once.returncode == 0, once.stderr + once.stdout
    assert json.loads(once.stdout)["action"] == "session.open"


def test_native_lsf_rejects_non_object_json_request(tmp_path: Path) -> None:
    env = _environment(tmp_path)
    result = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "--json", "-"],
        input="[1]\n",
        text=True, encoding="utf-8", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        env=env, cwd=ROOT, timeout=20, check=False,
    )
    assert result.returncode != 0
    combined = (result.stdout + result.stderr).lower()
    assert "invalid" in combined or "object" in combined


def test_native_lsf_bsub_args_cache_overrides_and_fingerprint_reload(
    tmp_path: Path,
) -> None:
    env = _environment(tmp_path)
    for stray in (
        "XVERIF_LSF_SESSION_QUEUE",
        "XVERIF_LSF_SESSION_RESOURCE",
        "XVERIF_LSF_BSUB",
        "XVERIF_LSF_BSUB_ARGS",
        "XDEBUG_ANALYSIS_CACHE_MAX_BYTES",
        "XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES",
    ):
        env.pop(stray, None)
    capture = tmp_path / "open_args.json"
    cov_capture = tmp_path / "cov_open_args.json"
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

    # Invalid XVERIF_LSF_BSUB_ARGS fails fast on client with CONFIG_ERROR (no crashing daemon).
    bad_env = dict(env, XVERIF_LSF_BSUB_ARGS="-W 60")
    bad = _run("xdebug", {
        "api_version": "xdebug.v1",
        "action": "session.open",
        "target": {"fsdb": "w.fsdb"},
        "args": {"name": "bad_cfg"},
    }, bad_env)
    assert bad.returncode == 1
    assert json.loads(bad.stdout)["error"]["code"] == "CONFIG_ERROR"

    # Valid XVERIF_LSF_BSUB_ARGS + per-session bsub_args & 4 cache overrides work E2E;
    # scheduler args are stripped from native session.open while cache args are forwarded.
    env_a = dict(env, XVERIF_LSF_BSUB_ARGS="-q default_q -M 16384")
    opened = _run("xdebug", {
        "api_version": "xdebug.v1",
        "action": "session.open",
        "target": {"fsdb": "postsim.fsdb"},
        "args": {
            "name": "lsf_e2e",
            "bsub_args": "-q bigmem -M 262144 -n 8",
            "npi_vc_cache_max_bytes": 134217728,
            "analysis_cache_max_bytes": 4 * 1024**3,
            "analysis_cache_hard_max_bytes": 8 * 1024**3,
            "clock_edge_cache_max_bytes": 268435456,
        },
    }, env_a)
    assert opened.returncode == 0, opened.stderr + opened.stdout
    native_args = json.loads(capture.read_text(encoding="utf-8"))
    assert "bsub_args" not in native_args and "queue" not in native_args
    assert native_args["npi_vc_cache_max_bytes"] == 134217728
    assert native_args["analysis_cache_max_bytes"] == 4 * 1024**3
    assert native_args["analysis_cache_hard_max_bytes"] == 8 * 1024**3
    assert native_args["clock_edge_cache_max_bytes"] == 268435456

    # Changing XVERIF_LSF_BSUB_ARGS while session is live triggers CONFIG_MISMATCH (never silently ignored).
    env_b = dict(env, XVERIF_LSF_BSUB_ARGS="-q other_q -M 32768")
    mismatch = _run("xdebug", {
        "api_version": "xdebug.v1",
        "action": "value.at",
        "target": {"session_id": "lsf_e2e"},
        "args": {},
    }, env_b)
    assert mismatch.returncode == 1
    assert json.loads(mismatch.stdout)["error"]["code"] == "CONFIG_MISMATCH"

    closed = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "lsf-close-1",
        "action": "session.close",
        "target": {"session_id": "lsf_e2e"},
        "args": {},
    }, env_a)
    assert closed.returncode == 0, closed.stderr + closed.stdout

    # After closing live session, changing XVERIF_LSF_BSUB_ARGS evicts the idle manager & reloads cleanly!
    reloaded = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "lsf-reload-open",
        "action": "session.open",
        "target": {"fsdb": "postsim2.fsdb"},
        "args": {"name": "lsf_reloaded"},
    }, env_b)
    assert reloaded.returncode == 0, reloaded.stderr + reloaded.stdout
    closed2 = _run("xdebug", {
        "api_version": "xdebug.v1",
        "request_id": "lsf-close-2",
        "action": "session.close",
        "target": {"session_id": "lsf_reloaded"},
        "args": {},
    }, env_b)
    assert closed2.returncode == 0, closed2.stderr + closed2.stdout

    # P2-2: Invalid idle timeout returns CONFIG_ERROR directly without crashing daemon.
    bad_idle = _run("xdebug", {
        "api_version": "xdebug.v1",
        "action": "session.open",
        "target": {"fsdb": "w.fsdb"},
        "args": {"name": "bad_idle"},
    }, dict(env, XVERIF_LSF_CLI_IDLE_TIMEOUT_SEC="abc"))
    assert bad_idle.returncode == 1
    assert json.loads(bad_idle.stdout)["error"]["code"] == "CONFIG_ERROR"

    # Passthrough rejects invalid XVERIF_LSF_BSUB_ARGS with exit code 2 (no traceback).
    bad_pt = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "log", "doctor"],
        text=True, capture_output=True, env=bad_env, cwd=ROOT, timeout=20, check=False,
    )
    assert bad_pt.returncode == 2
    assert "ERROR:" in bad_pt.stderr

    # xcov_lsf strips & uses bsub_args cleanly without leaking to native xcov.
    cov_open = _run("xcov", {
        "api_version": "xcov.v1",
        "request_id": "cov-lsf-open",
        "action": "session.open",
        "target": {"vdb": "merged.vdb"},
        "args": {"name": "cov_lsf_bsub", "bsub_args": "-q bigmem -M 131072"},
    }, env_b)
    assert cov_open.returncode == 0, cov_open.stderr + cov_open.stdout
    native_cov_args = json.loads(cov_capture.read_text(encoding="utf-8"))
    assert "bsub_args" not in native_cov_args and "queue" not in native_cov_args
    assert native_cov_args["name"] == "cov_lsf_bsub"
    cov_close = _run("xcov", {
        "api_version": "xcov.v1",
        "request_id": "cov-lsf-close",
        "action": "session.close",
        "target": {"session_id": "cov_lsf_bsub"},
        "args": {},
    }, env_b)
    assert cov_close.returncode == 0, cov_close.stderr + cov_close.stdout

