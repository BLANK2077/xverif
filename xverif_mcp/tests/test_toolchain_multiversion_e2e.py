"""Process-level end-to-end tests for multi-version VCS/Verdi toolchain routing."""

from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys

import pytest

from xverif_loop.config import resolve_mcp_runtime_config
from xverif_loop.logging import resolve_logger
from xverif_loop.sessions.session_manager import McpSessionManager
from xverif_loop.toolchains import CONFIG_ENV, SCHEMA_VERSION
from xverif_mcp.adapters.xcov import XverifCoverageAdapter
from xverif_mcp.adapters.xdebug import XverifDebugAdapter

ROOT = Path(__file__).resolve().parents[2]


_STUB_LOOP_SCRIPT = """#!{python}
import json, os, sys

TOOL = {tool!r}
API_VERSION = "xdebug.v1" if TOOL == "xdebug" else "xcov.v1"
READY_PROTO = "xdebug-stdio-loop" if TOOL == "xdebug" else "xcov-stdio-loop"

def env_snapshot():
    return {{
        "argv0": sys.argv[0],
        "VERDI_HOME": os.environ.get("VERDI_HOME", ""),
        "VCS_HOME": os.environ.get("VCS_HOME", ""),
        "NOVAS_HOME": os.environ.get("NOVAS_HOME", ""),
        "LD_LIBRARY_PATH": os.environ.get("LD_LIBRARY_PATH", ""),
        "PATH": os.environ.get("PATH", ""),
        "XVERIF_HOME": os.environ.get("XVERIF_HOME", ""),
        "XVERIF_TEST_MARKER": os.environ.get("XVERIF_TEST_MARKER", ""),
    }}

if "--stdio-loop" not in sys.argv:
    if "-h" in sys.argv or "-help" in sys.argv:
        sys.stdout.write(f"{{TOOL}} stub help ({{os.environ.get('XVERIF_TEST_MARKER','')}})\\n")
        raise SystemExit(0)
    raw = sys.stdin.read().strip()
    req = json.loads(raw) if raw else {{}}
    action = req.get("action", "")
    resp = {{
        "api_version": API_VERSION,
        "ok": True,
        "action": action,
        "summary": {{"marker": os.environ.get("XVERIF_TEST_MARKER", "")}},
        "data": {{"items": [], "env": env_snapshot()}},
    }}
    sys.stdout.write(json.dumps(resp) + "\\n")
    sys.stdout.flush()
    raise SystemExit(0)

ready = {{
    "type": "ready",
    "protocol": READY_PROTO,
    "version": 1,
    "pid": os.getpid(),
}}
verified = os.environ.get("XVERIF_LSF_ENV_VERIFIED_FINGERPRINT")
if verified:
    ready["environment_fingerprint"] = verified
    ready["environment_verified"] = True
sys.stdout.write(json.dumps(ready) + "\\n")
sys.stdout.flush()

for line in sys.stdin:
    line = line.strip()
    if not line:
        continue
    req = json.loads(line)
    req_id = req.get("request_id", "req")
    action = req.get("action", "")
    target = req.get("target") or {{}}
    args = req.get("args") or {{}}

    if action == "stdio.quit":
        sys.stdout.write(json.dumps({{"id": req_id, "request_id": req_id, "ok": True, "action": "stdio.quit", "json": {{"ok": True}}}}) + "\\n")
        sys.stdout.flush()
        break

    if action == "session.open":
        if "reject_open" in str(target.get("fsdb") or target.get("daidir") or target.get("vdb") or ""):
            payload = {{
                "api_version": API_VERSION,
                "ok": False,
                "action": "session.open",
                "error": {{"code": "SIMULATED_BACKEND_OPEN_ERROR", "message": "simulated mismatch error"}},
            }}
            sys.stdout.write(json.dumps({{"id": req_id, "request_id": req_id, "ok": False, "payload_format": "json", "json": payload}}) + "\\n")
            sys.stdout.flush()
            continue
        name = args.get("name", "s")
        payload = {{
            "api_version": API_VERSION,
            "ok": True,
            "action": "session.open",
            "session": {{"session_id": name}},
            "data": {{"session": {{"session_id": name}}, "env": env_snapshot()}},
        }}
        sys.stdout.write(json.dumps({{
            "id": req_id,
            "request_id": req_id,
            "ok": True,
            "payload_format": "json",
            "json": payload,
            "xout": f"@{{TOOL}}.session.open.v1\\nsession_id: {{name}}\\n",
        }}) + "\\n")
        sys.stdout.flush()
        continue

    if action == "session.close":
        payload = {{"api_version": API_VERSION, "ok": True, "action": "session.close", "data": {{}}}}
        sys.stdout.write(json.dumps({{"id": req_id, "request_id": req_id, "ok": True, "payload_format": "json", "json": payload}}) + "\\n")
        sys.stdout.flush()
        continue

    if action in ("session.doctor", "session.status"):
        payload = {{"api_version": API_VERSION, "ok": True, "action": action, "data": {{"healthy": True, "env": env_snapshot()}}}}
        sys.stdout.write(json.dumps({{"id": req_id, "request_id": req_id, "ok": True, "payload_format": "json", "json": payload}}) + "\\n")
        sys.stdout.flush()
        continue

    payload = {{
        "api_version": API_VERSION,
        "ok": True,
        "action": action,
        "summary": {{"marker": os.environ.get("XVERIF_TEST_MARKER", "")}},
        "data": {{"env": env_snapshot()}},
    }}
    sys.stdout.write(json.dumps({{
        "id": req_id,
        "request_id": req_id,
        "ok": True,
        "payload_format": "json",
        "json": payload,
        "xout": f"@{{TOOL}}.{{action}}.v1\\nmarker: {{os.environ.get('XVERIF_TEST_MARKER', '')}}\\n",
    }}) + "\\n")
    sys.stdout.flush()
"""


def _write_stub(path: Path, tool: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(_STUB_LOOP_SCRIPT.format(python=sys.executable, tool=tool), encoding="utf-8")
    path.chmod(0o755)
    return path


def _write_sample_fsdb(path: Path, vcs_ver: str, verdi_ver: str) -> Path:
    buf = bytearray(8192)
    buf[0:12] = b"\x00\x00\x00\x00\x1c>\xd9H\x04\x03\x02\x01"
    sim = f"Chronologic Simulation VCS Release {vcs_ver}_Full64\x00".encode("ascii")
    buf[0x80 : 0x80 + len(sim)] = sim
    rel = f"Verdi_{verdi_ver}\x00".encode("ascii")
    buf[0x1362 : 0x1362 + len(rel)] = rel
    banner = f"FSDB Dumper for VCS, Release Verdi_{verdi_ver}, Linux x86_64/64bit, 09/06/2025\x00".encode("ascii")
    buf[0x1380 : 0x1380 + len(banner)] = banner
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(bytes(buf))
    return path


def _write_sample_daidir(path: Path, vcs_ver: str, verdi_ver: str) -> Path:
    (path / "debug_dump").mkdir(parents=True, exist_ok=True)
    (path / "debug_dump" / ".version").write_text(f"{vcs_ver}_Full64\n", encoding="utf-8")
    (path / "kdbresolverLog").mkdir(parents=True, exist_ok=True)
    (path / "kdbresolverLog" / "compiler.log").write_text(
        f"*design* DebussyLib (btIdent Verdi_{verdi_ver})\n", encoding="utf-8"
    )
    return path


def _write_sample_vdb(path: Path, vcs_ver: str | None) -> Path:
    path.mkdir(parents=True, exist_ok=True)
    if vcs_ver is not None:
        (path / ".vdb_version").write_text(f"{vcs_ver}\n", encoding="utf-8")
    return path


def _setup_multiversion_env(tmp_path: Path) -> tuple[Path, dict]:
    dist = tmp_path / "dist"
    versions = ("V-2023.12-SP2", "X-2025.06-SP1")
    toolchains = {}
    for ver in versions:
        _write_stub(dist / ver / "xdebug", "xdebug")
        _write_stub(dist / ver / "xcov", "xcov")
        verdi_dir = tmp_path / "eda" / "verdi" / ver
        vcs_dir = tmp_path / "eda" / "vcs" / ver
        (verdi_dir / "share/NPI/lib/LINUX64").mkdir(parents=True, exist_ok=True)
        (vcs_dir / "bin").mkdir(parents=True, exist_ok=True)
        toolchains[ver] = {
            "env": {
                "VERDI_HOME": str(verdi_dir),
                "VCS_HOME": str(vcs_dir),
                "XVERIF_TEST_MARKER": f"MARKER_{ver}",
            }
        }
    doc = {
        "schema_version": SCHEMA_VERSION,
        "dist_root": str(dist),
        "default": "X-2025.06-SP1",
        "toolchains": toolchains,
    }
    cfg_path = tmp_path / "toolchains.json"
    cfg_path.write_text(json.dumps(doc), encoding="utf-8")
    return cfg_path, doc


def test_direct_concurrent_multiversion_sessions_env_isolation_and_fallback(
    monkeypatch,
    tmp_path: Path,
) -> None:
    cfg_path, _ = _setup_multiversion_env(tmp_path)
    monkeypatch.setenv("XVERIF_TEST_TMPDIR", str(tmp_path / "state"))
    monkeypatch.setenv(CONFIG_ENV, str(cfg_path))
    # Intentionally poison host environment with stale EDA vars
    monkeypatch.setenv("VERDI_HOME", "/stale/verdi/POISON")
    monkeypatch.setenv("VCS_HOME", "/stale/vcs/POISON")
    monkeypatch.setenv("NOVAS_HOME", "/stale/verdi/POISON")
    monkeypatch.setenv("LD_LIBRARY_PATH", "/stale/verdi/POISON/share/NPI/lib/LINUX64:/usr/local/lib")

    runtime = resolve_mcp_runtime_config().with_overrides(backend="direct")
    logger = resolve_logger(runtime)
    debug_mgr = McpSessionManager(runtime=runtime, logger=logger)
    cov_mgr = McpSessionManager(
        runtime=runtime,
        backend="xcov",
        api_version="xcov.v1",
        ready_protocol="xcov-stdio-loop",
        target_key="vdb",
        recovery_tool="xverif_cov_session_open",
        logger=logger,
    )

    try:
        d_v23 = _write_sample_daidir(tmp_path / "a.daidir", "V-2023.12-SP2", "V-2023.12-SP2")
        f_x25 = _write_sample_fsdb(tmp_path / "b.fsdb", "X-2025.06-SP1", "X-2025.06-SP1")
        d_fallback = _write_sample_daidir(tmp_path / "fb.daidir", "V-2023.12-SP2", "W-2024.09-SP1")
        f_reject = _write_sample_fsdb(tmp_path / "reject_open.fsdb", "V-2023.12-SP2", "W-2024.09-SP1")

        open_v23 = debug_mgr.open_session(name="s_v23", daidir=str(d_v23))
        open_x25 = debug_mgr.open_session(name="s_x25", fsdb=str(f_x25))
        open_fb = debug_mgr.open_session(name="s_fb", daidir=str(d_fallback))

        assert open_v23["ok"] is True
        assert open_v23["session"]["toolchain"]["key"] == "V-2023.12-SP2"
        assert "warnings" not in open_v23

        assert open_x25["ok"] is True
        assert open_x25["session"]["toolchain"]["key"] == "X-2025.06-SP1"
        assert "warnings" not in open_x25

        assert open_fb["ok"] is True
        assert open_fb["session"]["toolchain"]["key"] == "V-2023.12-SP2"
        assert open_fb["session"]["toolchain"]["match_mode"] == "vcs_fallback"
        assert open_fb["warnings"]

        q_v23 = debug_mgr.query(session_id="s_v23", action="value.at", args={}, output_format="json")
        q_x25 = debug_mgr.query(session_id="s_x25", action="value.at", args={}, output_format="json")
        env_v23 = q_v23["data"]["env"]
        env_x25 = q_x25["data"]["env"]

        assert env_v23["argv0"].endswith("dist/V-2023.12-SP2/xdebug")
        assert env_v23["XVERIF_TEST_MARKER"] == "MARKER_V-2023.12-SP2"
        assert "/stale/verdi/POISON" not in env_v23["LD_LIBRARY_PATH"]
        assert "X-2025.06-SP1" not in env_v23["LD_LIBRARY_PATH"]
        assert "V-2023.12-SP2/share/NPI/lib/LINUX64" in env_v23["LD_LIBRARY_PATH"]

        assert env_x25["argv0"].endswith("dist/X-2025.06-SP1/xdebug")
        assert env_x25["XVERIF_TEST_MARKER"] == "MARKER_X-2025.06-SP1"
        assert "/stale/verdi/POISON" not in env_x25["LD_LIBRARY_PATH"]
        assert "V-2023.12-SP2" not in env_x25["LD_LIBRARY_PATH"]
        assert "X-2025.06-SP1/share/NPI/lib/LINUX64" in env_x25["LD_LIBRARY_PATH"]

        # Backend failure after fallback preserves warnings + toolchain metadata
        open_reject = debug_mgr.open_session(name="s_rej", fsdb=str(f_reject))
        assert open_reject["ok"] is False
        assert open_reject["error"]["toolchain"]["key"] == "V-2023.12-SP2"
        assert open_reject["error"]["warnings"]

        # Doctor exposes warnings too
        doc_fb = debug_mgr.doctor_session("s_fb", verbose=True)
        assert doc_fb["ok"] is True
        assert doc_fb["warnings"]
        assert doc_fb["session"]["toolchain"]["tool_bin"].endswith("dist/V-2023.12-SP2/xdebug")

        # xcov sessions (versioned VDB + pure functional VDB default fallback)
        v_v23 = _write_sample_vdb(tmp_path / "cov_v23.vdb", "V-2023.12-SP2")
        v_func = _write_sample_vdb(tmp_path / "cov_func.vdb", None)
        c1 = cov_mgr.open_session(name="c_v23", fsdb=str(v_v23))
        c2 = cov_mgr.open_session(name="c_func", fsdb=str(v_func))
        assert c1["ok"] is True and c1["session"]["toolchain"]["key"] == "V-2023.12-SP2"
        assert c2["ok"] is True and c2["session"]["toolchain"]["key"] == "X-2025.06-SP1"
        assert c2["warnings"]
        cq1 = cov_mgr.query(session_id="c_v23", action="scope.summary", args={}, output_format="json")
        cq2 = cov_mgr.query(session_id="c_func", action="scope.summary", args={}, output_format="json")
        assert cq1["data"]["env"]["argv0"].endswith("dist/V-2023.12-SP2/xcov")
        assert cq2["data"]["env"]["argv0"].endswith("dist/X-2025.06-SP1/xcov")
    finally:
        debug_mgr.close_all()
        cov_mgr.close_all()


@pytest.mark.parametrize("backend_mode", ["lsf", "slurm"])
def test_scheduled_fake_lsf_and_slurm_multiversion_routing(
    monkeypatch,
    tmp_path: Path,
    backend_mode: str,
) -> None:
    cfg_path, _ = _setup_multiversion_env(tmp_path)
    monkeypatch.setenv("XVERIF_TEST_TMPDIR", str(tmp_path / f"state_{backend_mode}"))
    monkeypatch.setenv(CONFIG_ENV, str(cfg_path))
    monkeypatch.setenv("XVERIF_MCP_BACKEND", backend_mode)
    if backend_mode == "lsf":
        monkeypatch.setenv("XVERIF_MCP_FAKE_LSF", "1")
    else:
        monkeypatch.setenv("XVERIF_MCP_FAKE_SLURM", "1")
    monkeypatch.delenv("VERDI_HOME", raising=False)
    monkeypatch.delenv("VCS_HOME", raising=False)

    runtime = resolve_mcp_runtime_config()
    logger = resolve_logger(runtime)
    mgr = McpSessionManager(runtime=runtime, logger=logger)
    try:
        f1 = _write_sample_fsdb(tmp_path / f"{backend_mode}_v23.fsdb", "V-2023.12-SP2", "V-2023.12-SP2")
        f2 = _write_sample_fsdb(tmp_path / f"{backend_mode}_x25.fsdb", "X-2025.06-SP1", "X-2025.06-SP1")
        r1 = mgr.open_session(name="s1", fsdb=str(f1))
        r2 = mgr.open_session(name="s2", fsdb=str(f2))
        assert r1["ok"] is True, r1
        assert r2["ok"] is True, r2
        q1 = mgr.query(session_id="s1", action="value.at", args={}, output_format="json")
        q2 = mgr.query(session_id="s2", action="value.at", args={}, output_format="json")
        assert q1["data"]["env"]["XVERIF_TEST_MARKER"] == "MARKER_V-2023.12-SP2"
        assert q2["data"]["env"]["XVERIF_TEST_MARKER"] == "MARKER_X-2025.06-SP1"
    finally:
        mgr.close_all()


def test_sdk_free_lsf_cli_multiversion_warnings_and_config_reload(tmp_path: Path) -> None:
    cfg_path, doc = _setup_multiversion_env(tmp_path)
    sock = tmp_path / "cli.sock"
    env = dict(os.environ)
    env.pop("VERDI_HOME", None)
    env.pop("VCS_HOME", None)
    env["PYTHON"] = sys.executable
    env["XVERIF_HOME"] = str(ROOT)
    env["XVERIF_LSF_CLI_FAKE_LSF"] = "1"
    env["XVERIF_LSF_CLI_SOCKET"] = str(sock)
    env["XVERIF_LSF_CLI_LOG_DIR"] = str(tmp_path / "cli_logs")
    env["XVERIF_LSF_CLI_IDLE_TIMEOUT_SEC"] = "30"
    env[CONFIG_ENV] = str(cfg_path)

    daidir_fb = _write_sample_daidir(tmp_path / "cli_fb.daidir", "V-2023.12-SP2", "W-2024.09-SP1")
    open_req = json.dumps({
        "api_version": "xdebug.v1",
        "action": "session.open",
        "target": {"daidir": str(daidir_fb)},
        "args": {"name": "cli_s1"},
    })
    p_open = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "--json", "-"],
        input=open_req,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        check=False,
    )
    assert p_open.returncode == 0, p_open.stderr
    # stdout must remain strict JSON while warning is emitted on stderr
    open_json = json.loads(p_open.stdout)
    assert open_json["ok"] is True
    assert open_json["data"]["env"]["XVERIF_TEST_MARKER"] == "MARKER_V-2023.12-SP2"
    assert "[xverif warning]" in p_open.stderr

    # Transient one-shot request routes by target resource
    fsdb_x25 = _write_sample_fsdb(tmp_path / "cli_x25.fsdb", "X-2025.06-SP1", "X-2025.06-SP1")
    one_shot_req = json.dumps({
        "api_version": "xdebug.v1",
        "request_id": "oneshot-1",
        "action": "value.at",
        "target": {"fsdb": str(fsdb_x25)},
        "args": {},
    })
    p_one = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "--json", "-"],
        input=one_shot_req,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        check=False,
    )
    assert p_one.returncode == 0, p_one.stderr
    assert json.loads(p_one.stdout)["data"]["env"]["XVERIF_TEST_MARKER"] == "MARKER_X-2025.06-SP1"

    # Close session so manager becomes idle
    close_req = json.dumps({
        "api_version": "xdebug.v1",
        "request_id": "close-1",
        "action": "session.close",
        "target": {"session_id": "cli_s1"},
    })
    p_close = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "--json", "-"],
        input=close_req,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        check=False,
    )
    assert p_close.returncode == 0, p_close.stderr

    # Modify toolchains.json marker and verify idle manager automatically reloads
    doc["toolchains"]["X-2025.06-SP1"]["env"]["XVERIF_TEST_MARKER"] = "MARKER_X25_UPDATED"
    cfg_path.write_text(json.dumps(doc), encoding="utf-8")
    p_one2 = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "--json", "-"],
        input=one_shot_req,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        check=False,
    )
    assert p_one2.returncode == 0, p_one2.stderr
    assert json.loads(p_one2.stdout)["data"]["env"]["XVERIF_TEST_MARKER"] == "MARKER_X25_UPDATED"


def test_mcp_adapters_one_shot_without_host_eda_env_and_single_version_compat(
    monkeypatch,
    tmp_path: Path,
) -> None:
    cfg_path, _ = _setup_multiversion_env(tmp_path)
    monkeypatch.setenv("XVERIF_TEST_TMPDIR", str(tmp_path / "state_mcp"))
    monkeypatch.delenv("VERDI_HOME", raising=False)
    monkeypatch.delenv("VCS_HOME", raising=False)
    monkeypatch.setenv(CONFIG_ENV, str(cfg_path))

    debug_adapter = XverifDebugAdapter(mode="direct")
    cov_adapter = XverifCoverageAdapter(mode="direct")
    dbg_actions = debug_adapter.actions()
    cov_actions = cov_adapter.actions()
    assert dbg_actions["ok"] is True
    assert dbg_actions["data"]["env"]["XVERIF_TEST_MARKER"] == "MARKER_X-2025.06-SP1"
    assert cov_actions["ok"] is True
    assert cov_actions["summary"]["marker"] == "MARKER_X-2025.06-SP1"

    # Unset config: explicit toolchain fails closed instead of silently ignoring
    monkeypatch.delenv(CONFIG_ENV, raising=False)
    err = debug_adapter.session_open(
        name="compat_err", fsdb=str(tmp_path / "any.fsdb"), toolchain="X-2025.06-SP1"
    )
    assert err["ok"] is False
    assert err["error"]["code"] == "TOOLCHAIN_CONFIG_REQUIRED"


def test_mcp_lsf_never_forces_env_all_and_cleans_opening_on_unexpected_error(
    monkeypatch,
    tmp_path: Path,
) -> None:
    cfg_path, _ = _setup_multiversion_env(tmp_path)
    monkeypatch.setenv("XVERIF_TEST_TMPDIR", str(tmp_path / "state_lsf_boundary"))
    monkeypatch.setenv(CONFIG_ENV, str(cfg_path))
    monkeypatch.setenv("XVERIF_MCP_BACKEND", "lsf")
    monkeypatch.setenv("XVERIF_MCP_FAKE_LSF", "1")
    # Stale SDK-free key in host env must be ignored by MCP LSF
    monkeypatch.setenv("XVERIF_LSF_ENV_KEYS", "PATH,LD_LIBRARY_PATH,STALE_VAR")

    runtime = resolve_mcp_runtime_config()
    logger = resolve_logger(runtime)
    mgr = McpSessionManager(runtime=runtime, logger=logger)
    try:
        # 1. MCP LSF must NOT force remote_env.py / '-env all'
        f1 = _write_sample_fsdb(tmp_path / "mcp_lsf.fsdb", "V-2023.12-SP2", "V-2023.12-SP2")
        r1 = mgr.open_session(name="mcp_lsf_s1", fsdb=str(f1))
        assert r1["ok"] is True, r1
        sess = mgr.sessions["mcp_lsf_s1"]
        assert sess.lsf_environment_fingerprint is None
        q1 = mgr.query(session_id="mcp_lsf_s1", action="value.at", args={}, output_format="json")
        assert q1["data"]["env"]["XVERIF_TEST_MARKER"] == "MARKER_V-2023.12-SP2"

        # 2. Unexpected exception during resolution must NOT leak self._opening
        def _boom(**_kwargs):
            raise RuntimeError("simulated unexpected detector failure")

        monkeypatch.setattr(
            "xverif_loop.sessions.session_manager.resolve_toolchain_for_session",
            _boom,
        )
        with pytest.raises(RuntimeError, match="simulated unexpected detector failure"):
            mgr.open_session(name="retryable_name", fsdb=str(f1))
        assert "retryable_name" not in mgr._opening
    finally:
        mgr.close_all()


def test_xcov_one_shot_preserves_warnings_and_scheduler_doctors_route_toolchains(
    monkeypatch,
    tmp_path: Path,
) -> None:
    from xverif_mcp.lsf import doctor as lsf_doctor
    from xverif_mcp.slurm import doctor as slurm_doctor

    cfg_path, _ = _setup_multiversion_env(tmp_path)
    monkeypatch.setenv("XVERIF_TEST_TMPDIR", str(tmp_path / "state_doctors"))
    monkeypatch.setenv(CONFIG_ENV, str(cfg_path))
    monkeypatch.delenv("VERDI_HOME", raising=False)
    monkeypatch.delenv("VCS_HOME", raising=False)

    # Pure functional VDB triggers default_fallback warning on one-shot xcov request
    v_func = _write_sample_vdb(tmp_path / "oneshot_func.vdb", None)
    cov_adapter = XverifCoverageAdapter(mode="direct")
    resp = cov_adapter.request(
        {"action": "scope.summary", "target": {"vdb": str(v_func)}},
        output_format="json",
    )
    assert resp["ok"] is True
    assert resp.get("warnings"), "expected default_fallback warning on xcov one-shot"

    # Both LSF and Slurm doctors honor XVERIF_TOOLCHAINS_CONFIG without host VERDI_HOME
    lsf_report = lsf_doctor.run(fake=True)
    assert lsf_report.get("actions_ok") is True, lsf_report
    assert lsf_report.get("toolchain") == "X-2025.06-SP1"

    slurm_report = slurm_doctor.run(fake=True)
    assert slurm_report.get("actions_ok") is True, slurm_report
    assert slurm_report.get("toolchain") == "X-2025.06-SP1"


def test_sdk_free_cli_help_no_silent_fallback_and_transient_without_request_id(
    tmp_path: Path,
) -> None:
    cfg_path, doc = _setup_multiversion_env(tmp_path)
    # Remove default -> -h must fail loudly instead of silently falling back
    no_default_doc = dict(doc)
    no_default_doc.pop("default", None)
    no_default_cfg = tmp_path / "no_default.json"
    no_default_cfg.write_text(json.dumps(no_default_doc), encoding="utf-8")

    env = dict(os.environ)
    env["PYTHON"] = sys.executable
    env["XVERIF_HOME"] = str(ROOT)
    env["XVERIF_LSF_CLI_FAKE_LSF"] = "1"
    env["XVERIF_LSF_CLI_SOCKET"] = str(tmp_path / "help_cli.sock")
    env["XVERIF_LSF_CLI_LOG_DIR"] = str(tmp_path / "help_logs")
    env["XVERIF_LSF_CLI_IDLE_TIMEOUT_SEC"] = "15"
    env[CONFIG_ENV] = str(no_default_cfg)

    p_help = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "-h"],
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        check=False,
    )
    assert p_help.returncode == 2
    assert "ERROR:" in p_help.stderr

    # With default set, transient request omitting request_id must still succeed
    env[CONFIG_ENV] = str(cfg_path)
    p_transient = subprocess.run(
        [str(ROOT / "tools" / "xdebug_lsf"), "--json", "-"],
        input=json.dumps({"api_version": "xdebug.v1", "action": "actions"}),
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
        check=False,
    )
    assert p_transient.returncode == 0, p_transient.stderr
    assert json.loads(p_transient.stdout)["ok"] is True

