"""Contracts for the parallel Slurm scheduler backend."""

from __future__ import annotations

from pathlib import Path

import pytest

from xverif_loop.config import ConfigError, resolve_mcp_runtime_config
from xverif_loop.slurm.salloc import (
    SallocOptions,
    SallocRunner,
    is_slurm_framing,
    parse_slurm_job_id,
    slurm_job_gone,
)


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


def test_slurm_backend_config_and_fake_defaults(tmp_path: Path) -> None:
    runtime = _runtime(tmp_path)
    assert runtime.backend == "slurm"
    assert runtime.fake_slurm is True
    assert runtime.slurm_salloc_command.split()[-1] == "xverif_loop.slurm.fake_salloc"
    assert runtime.slurm_scancel_command.split()[-1] == "xverif_loop.slurm.fake_scancel"
    assert runtime.slurm_squeue_command.split()[-1] == "xverif_loop.slurm.fake_squeue"
    assert runtime.slurm_session_partition is None
    assert runtime.slurm_session_wall_time_sec == 7200.0
    assert runtime.scancel_timeout_sec == 30.0


def test_slurm_backend_rejects_invalid_settings(tmp_path: Path) -> None:
    with pytest.raises(ConfigError, match="XVERIF_SLURM_SESSION_WALL_TIME_SEC"):
        _runtime(tmp_path, XVERIF_SLURM_SESSION_WALL_TIME_SEC="0")
    with pytest.raises(ValueError, match="preconfigure"):
        SallocRunner("salloc -p debug").build(["tool"])
    with pytest.raises(ConfigError, match="XVERIF_SLURM_SESSION_PARTITION"):
        _runtime(tmp_path, XVERIF_SLURM_SESSION_PARTITION=" debug")


def test_salloc_argv_is_exact_and_resource_is_rejected() -> None:
    runner = SallocRunner("salloc")
    assert runner.build(["tool", "--stdio-loop"]) == [
        "salloc", "--nodes", "1", "--ntasks", "1", "--", "tool", "--stdio-loop",
    ]
    assert runner.build(
        ["tool"],
        SallocOptions(
            queue="debug",
            job_name="xverif_job",
            wall_time="120",
        ),
    ) == [
        "salloc", "--job-name", "xverif_job",
        "--nodes", "1", "--ntasks", "1",
        "--partition", "debug", "--time", "120",
        "--", "tool",
    ]
    with pytest.raises(ValueError, match="resource"):
        runner.build(["tool"], SallocOptions(resource="select[mem>1]"))
    with pytest.raises(ValueError, match="preconfigure"):
        SallocRunner("salloc -p debug").build(["tool"])


@pytest.mark.parametrize(
    ("line", "expected"),
    [
        ("salloc: Pending job allocation 42", "42"),
        ("salloc: Granted job allocation 42", "42"),
        ("salloc: job 42 queued and waiting for resources", "42"),
        ("salloc: job 42 has been allocated resources", "42"),
        ("salloc: Relinquishing job allocation 42", None),
        ("salloc: error: invalid partition specified: nope", None),
        ("hello", None),
    ],
)
def test_slurm_job_id_parsing(line: str, expected: str | None) -> None:
    assert parse_slurm_job_id(line) == expected


def test_slurm_framing_detection() -> None:
    assert is_slurm_framing("salloc: Pending job allocation 7")
    assert is_slurm_framing("salloc: Nodes node01 are ready for job")
    assert is_slurm_framing("salloc: error: Job submit/allocate failed: nope")
    assert not is_slurm_framing('{"type":"ready"}')


def test_slurm_job_gone_semantics() -> None:
    assert slurm_job_gone(0, "", "") is True
    assert slurm_job_gone(0, "42\n", "") is False
    assert slurm_job_gone(1, "", "slurm_load_jobs error: Invalid job id specified") is True
    assert slurm_job_gone(1, "", "network error") is None
