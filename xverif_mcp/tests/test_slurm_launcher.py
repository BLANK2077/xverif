"""Process-level contracts for the Slurm launcher and managed sessions."""

from __future__ import annotations

import json
from pathlib import Path

import pytest

from xverif_loop.config import resolve_mcp_runtime_config
from xverif_loop.logging import resolve_logger
from xverif_loop.sessions.launchers import (
    LaunchConfig,
    LauncherTerminationError,
    SlurmLauncher,
)
from xverif_loop.sessions.session_manager import McpSessionManager
from xverif_loop.slurm.salloc import SallocRunner


def _runtime(tmp_path: Path, **extra: str):
    env = {
        "HOME": str(tmp_path),
        "XVERIF_MCP_LOG_DIR": str(tmp_path / "logs"),
        "XVERIF_MCP_BACKEND": "slurm",
        "XVERIF_MCP_FAKE_SLURM": "1",
    }
    env.update(extra)
    return resolve_mcp_runtime_config(env)


def _make_fake_loop(dirpath: Path) -> str:
    path = dirpath / "fake_xdebug"
    path.write_text(
        "#!/usr/bin/env python3\n"
        + "\n".join([
            "import json, sys, os",
            'print(json.dumps({"type":"ready","protocol":"xdebug-stdio-loop","version":1,"pid":os.getpid()}))',
            "sys.stdout.flush()",
            "for line in sys.stdin:",
            "    line = line.strip()",
            "    if not line: continue",
            "    try: req = json.loads(line)",
            "    except Exception: continue",
            '    rid = req.get("request_id", req.get("id", "unknown"))',
            '    action = req.get("action", "")',
            '    if action == "stdio.quit": sys.exit(0)',
            '    name = req.get("args", {}).get("name", "test")',
            '    result = {"ok": True, "action": action,',
            '              "session": {"session_id": name, "mode": "waveform"},',
            '              "summary": {"status": "ok"}}',
            '    print(json.dumps({"id": rid, "ok": True, "payload_format": "json", "json": result}))',
            "    sys.stdout.flush()",
        ])
        + "\n"
    )
    path.chmod(0o755)
    return str(path)


def test_slurm_launcher_start_and_verified_terminate(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    runtime = _runtime(tmp_path)
    logger = resolve_logger(runtime)
    fake_loop = _make_fake_loop(tmp_path)
    scancel_log = tmp_path / "scancel.log"
    monkeypatch.setenv("FAKE_SALLOC_JOB_ID", "4242")
    monkeypatch.setenv("FAKE_SCANCEL_LOG", str(scancel_log))
    launcher = SlurmLauncher(SallocRunner(runtime.slurm_salloc_command))
    handle = launcher.start(
        LaunchConfig(
            alias="slurm_case",
            xdebug_bin=fake_loop,
            runtime=runtime,
            logger=logger,
            job_name="xverif_test_slurm",
            queue="debug",
            wall_time="120",
        )
    )
    try:
        handle.wait_ready("xdebug-stdio-loop", 5.0)
        assert handle.job_id == "4242"
        assert any("--partition" in arg for arg in handle.argv)
    finally:
        result = launcher.terminate(handle)
    assert result["ok"] is True
    assert result["scheduler"]["stage"] == "scancel"
    assert result["scheduler"]["verification"]["verified_gone"] is True
    assert "4242" in scancel_log.read_text(encoding="utf-8")


def test_slurm_launcher_reports_still_present_job(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    runtime = _runtime(tmp_path)
    logger = resolve_logger(runtime)
    fake_loop = _make_fake_loop(tmp_path)
    monkeypatch.setenv("FAKE_SALLOC_JOB_ID", "5151")
    monkeypatch.setenv("FAKE_SQUEUE_OUTPUT", "5151")
    launcher = SlurmLauncher(SallocRunner(runtime.slurm_salloc_command))
    cfg = LaunchConfig(
        alias="slurm_still",
        xdebug_bin=fake_loop,
        runtime=runtime,
        logger=logger,
        job_name="xverif_still_present",
    )
    handle = launcher.start(cfg)
    handle.wait_ready("xdebug-stdio-loop", 5.0)
    with pytest.raises(LauncherTerminationError) as caught:
        launcher.terminate(handle)
    assert caught.value.result["scheduler"]["status"] == "still_present"


def test_slurm_launcher_name_fallback_without_job_id(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    runtime = _runtime(tmp_path)
    logger = resolve_logger(runtime)
    fake_loop = _make_fake_loop(tmp_path)
    scancel_log = tmp_path / "scancel_name.log"
    monkeypatch.setenv("FAKE_SALLOC_EXIT_BEFORE_READY", "1")
    monkeypatch.setenv("FAKE_SCANCEL_LOG", str(scancel_log))
    launcher = SlurmLauncher(SallocRunner(runtime.slurm_salloc_command))
    cfg = LaunchConfig(
        alias="slurm_name",
        xdebug_bin=fake_loop,
        runtime=runtime,
        logger=logger,
        job_name="xverif_name_fallback",
    )
    handle = launcher.start(cfg)
    with pytest.raises(Exception):
        handle.wait_ready("xdebug-stdio-loop", 2.0)
    result = launcher.terminate(handle)
    assert result["ok"] is True
    assert result["scheduler"]["target_type"] == "job_name"
    assert "--name=xverif_name_fallback" in scancel_log.read_text(encoding="utf-8")


def test_slurm_session_manager_opens_and_closes(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    runtime = _runtime(tmp_path)
    logger = resolve_logger(runtime)
    fake_loop = _make_fake_loop(tmp_path)
    monkeypatch.setenv("FAKE_SALLOC_JOB_ID", "7777")
    manager = McpSessionManager(
        runtime=runtime,
        xdebug_bin=fake_loop,
        backend="xdebug",
        logger=logger,
    )
    opened = manager.open_session(name="s0", fsdb="t.fsdb")
    assert opened["ok"], opened
    assert opened["session"]["launcher"] == "slurm"
    session = manager.managed_session("s0")
    assert session is not None and session.handle is not None
    assert session.handle.job_id == "7777"
    closed = manager.close_session("s0")
    assert closed["ok"], closed
    assert closed["data"]["cleanup"]["scheduler_job"] == "confirmed"


def test_slurm_resource_option_is_rejected_before_start(tmp_path: Path) -> None:
    runtime = _runtime(tmp_path)
    logger = resolve_logger(runtime)
    manager = McpSessionManager(
        runtime=runtime,
        xdebug_bin="/bin/true",
        backend="xdebug",
        logger=logger,
    )
    result = manager.open_session(
        name="s1",
        fsdb="t.fsdb",
        resource="select[mem>1]",
    )
    assert result["ok"] is False
    assert result["error"]["code"] == "INVALID_SCHEDULER_OPTION"


def test_slurm_salloc_args_override_end_to_end(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    runtime = _runtime(
        tmp_path,
        XVERIF_SLURM_SALLOC_ARGS="--partition=default_p --mem=32G",
    )
    logger = resolve_logger(runtime)
    fake_loop = _make_fake_loop(tmp_path)
    monkeypatch.setenv("FAKE_SALLOC_JOB_ID", "8899")
    manager = McpSessionManager(
        runtime=runtime,
        xdebug_bin=fake_loop,
        backend="xdebug",
        logger=logger,
    )
    manager.launcher = SlurmLauncher(
        SallocRunner(
            runtime.slurm_salloc_command + " --mem=16G",
            default_salloc_args=runtime.slurm_salloc_args,
        )
    )
    opened = manager.open_session(
        name="slurm_bigmem",
        fsdb="postsim.fsdb",
        salloc_args="--partition=bigmem --mem=256G -c 8 --exclusive",
    )
    opened_no_part = manager.open_session(
        name="slurm_mem_only",
        fsdb="postsim2.fsdb",
        salloc_args="--mem=128G",
    )
    try:
        assert opened["ok"] is True, opened
        session = manager.managed_session("slurm_bigmem")
        assert session is not None and session.handle is not None
        argv = session.handle.argv
        assert argv.count("--partition") == 1
        assert argv[argv.index("--partition") + 1] == "bigmem"
        assert "default_p" not in " ".join(argv)
        assert "--mem=16G" not in argv
        assert "--mem=32G" not in argv
        assert "--mem=256G" in argv
        assert "-c" in argv and argv[argv.index("-c") + 1] == "8"
        assert "--exclusive" in argv

        assert opened_no_part["ok"] is True, opened_no_part
        s2 = manager.managed_session("slurm_mem_only")
        assert s2 is not None and s2.handle is not None
        assert "--partition" not in s2.handle.argv
        assert "default_p" not in " ".join(s2.handle.argv)
        assert "--mem=128G" in s2.handle.argv

        scheduler = opened["session"]["scheduler"]
        assert scheduler["mode"] == "slurm"
        assert scheduler["requested"]["salloc_args"] == (
            "--partition=bigmem --mem=256G -c 8 --exclusive"
        )
        assert scheduler["effective"]["queue"] == "bigmem"
        assert scheduler["submitted"]["queue"] == "bigmem"
        assert scheduler["submitted"]["salloc_args"] == (
            "--partition=bigmem --mem=256G -c 8 --exclusive"
        )

        rejected = manager.open_session(
            name="slurm_bad_bsub",
            fsdb="postsim.fsdb",
            bsub_args="-q bigmem",
        )
        assert rejected["ok"] is False
        assert rejected["error"]["code"] == "INVALID_SCHEDULER_OPTION"
    finally:
        closed = manager.close_all()
        assert closed["ok"] is True, closed
