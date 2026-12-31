"""Hermetic unit tests for session.open LSF/Slurm args and cache budget overrides."""
from __future__ import annotations

import sys
from pathlib import Path

import pytest


def test_bsub_args_parse_and_override_replaces_default_flags() -> None:
    from xverif_loop.lsf.bsub import BsubOptions, BsubRunner, parse_bsub_args

    parsed = parse_bsub_args(
        "-q bigmem -M 262144 -n 8 -m 'hostA hostB' -R 'select[mem>256000]' -R 'span[hosts=1]' -x"
    )
    assert parsed.queue == "bigmem"
    assert parsed.resources == ("select[mem>256000]", "span[hosts=1]")
    assert parsed.tokens == ("-M", "262144", "-n", "8", "-m", "hostA hostB", "-x")

    runner = BsubRunner(
        "bsub -I -M 16384 -n 2 -P old_proj",
        default_bsub_args="-m small_hosts",
    )
    # Without override, default flags from XVERIF_LSF_BSUB + XVERIF_LSF_BSUB_ARGS apply.
    default_argv = runner.build(
        ["xdebug", "--stdio-loop"],
        BsubOptions(queue="interactive", job_name="j0", wall_time="120"),
    )
    assert default_argv == [
        "bsub", "-I", "-M", "16384", "-n", "2", "-P", "old_proj",
        "-m", "small_hosts", "-J", "j0", "-q", "interactive", "-W", "120",
        "xdebug", "--stdio-loop",
    ]

    # With explicit bsub_args override, default flags are replaced while executable stays locked.
    override_argv = runner.build(
        ["xdebug", "--stdio-loop"],
        BsubOptions(
            queue=None,
            job_name="j1",
            wall_time="120",
            bsub_args="-q bigmem -M 262144 -n 8 -m bigmem_hosts -R 'rusage[mem=256000]'",
        ),
    )
    assert override_argv == [
        "bsub", "-M", "262144", "-n", "8", "-m", "bigmem_hosts", "-I",
        "-J", "j1", "-q", "bigmem", "-W", "120", "-R", "rusage[mem=256000]",
        "xdebug", "--stdio-loop",
    ]
    assert override_argv.count("-q") == 1
    assert override_argv.count("-R") == 1
    assert "old_proj" not in override_argv
    assert "small_hosts" not in override_argv

    # Python -m fake_bsub executable prefix stays locked under override.
    fake_runner = BsubRunner(f"{sys.executable} -m xverif_loop.lsf.fake_bsub -M 1024")
    fake_argv = fake_runner.build(
        ["xdebug", "--stdio-loop"],
        BsubOptions(job_name="j2", wall_time="60", bsub_args="-q gls_q -M 262144"),
    )
    assert fake_argv[:3] == [sys.executable, "-m", "xverif_loop.lsf.fake_bsub"]
    assert "1024" not in fake_argv
    assert fake_argv[fake_argv.index("-q") + 1] == "gls_q"
    assert fake_argv[fake_argv.index("-M") + 1] == "262144"


@pytest.mark.parametrize(
    "bad_args",
    [
        "",
        "   ",
        " -M 262144",
        "-M 262144 ",
        "-M 'unterminated",
        "-M 262144\n-n 4",
        "-J custom_job",
        "-W 60",
        "-env all",
        "-K",
        "-o /tmp/out",
        "-e /tmp/err",
        "-i /tmp/in",
        "-E '/bin/sh -c id'",
        "-Ep '/bin/sh -c id'",
        "-L /bin/bash",
        "-cwd /tmp",
        "-- -M 262144",
        "-q q1 -q q2",
        "-M",
        "-x /bin/sh",
        "bsub -M 262144",
        "-unknown 1",
    ],
)
def test_bsub_args_rejects_managed_unsafe_and_positional_tokens(bad_args: str) -> None:
    from xverif_loop.lsf.bsub import parse_bsub_args

    with pytest.raises(ValueError):
        parse_bsub_args(bad_args)


def test_salloc_args_parse_and_override_replaces_default_flags() -> None:
    from xverif_loop.slurm.salloc import SallocOptions, SallocRunner, parse_salloc_args

    parsed = parse_salloc_args(
        "--partition=bigmem --mem=256G -c 8 -C bigmem --exclusive"
    )
    assert parsed.partition == "bigmem"
    assert parsed.tokens == ("--mem=256G", "-c", "8", "-C", "bigmem", "--exclusive")

    runner = SallocRunner(
        "salloc --mem=16G -A default_acct",
        default_salloc_args="-c 2",
    )
    default_argv = runner.build(
        ["xdebug", "--stdio-loop"],
        SallocOptions(queue="normal", job_name="j0", wall_time="120"),
    )
    assert default_argv == [
        "salloc", "--mem=16G", "-A", "default_acct", "-c", "2",
        "--job-name", "j0", "--nodes", "1", "--ntasks", "1",
        "--partition", "normal", "--time", "120",
        "--", "xdebug", "--stdio-loop",
    ]

    override_argv = runner.build(
        ["xdebug", "--stdio-loop"],
        SallocOptions(
            queue=None,
            job_name="j1",
            wall_time="120",
            salloc_args="-p bigmem --mem=256G -c 16 --exclusive",
        ),
    )
    assert override_argv == [
        "salloc", "--mem=256G", "-c", "16", "--exclusive",
        "--job-name", "j1", "--nodes", "1", "--ntasks", "1",
        "--partition", "bigmem", "--time", "120",
        "--", "xdebug", "--stdio-loop",
    ]
    assert override_argv.count("--partition") == 1
    assert "--mem=16G" not in override_argv
    assert "default_acct" not in override_argv

    # Python -m fake_salloc executable prefix stays locked under override.
    fake_runner = SallocRunner(f"{sys.executable} -m xverif_loop.slurm.fake_salloc --mem=4G")
    fake_argv = fake_runner.build(
        ["xdebug", "--stdio-loop"],
        SallocOptions(job_name="j2", wall_time="60", salloc_args="--partition=gls --mem=256G"),
    )
    assert fake_argv[:3] == [sys.executable, "-m", "xverif_loop.slurm.fake_salloc"]
    assert "--mem=4G" not in fake_argv
    assert "--mem=256G" in fake_argv
    assert fake_argv[fake_argv.index("--partition") + 1] == "gls"


@pytest.mark.parametrize(
    "bad_args",
    [
        "",
        "   ",
        " --mem=256G",
        "--mem=256G ",
        "--mem='unterminated",
        "--mem=256G\n-c 4",
        "-J custom",
        "--job-name=custom",
        "-t 60",
        "--time=60",
        "-N 2",
        "--nodes=2",
        "-n 4",
        "--ntasks=4",
        "-- --mem=256G",
        "--export=NONE",
        "--prolog=/bin/sh",
        "-D /tmp",
        "--chdir=/tmp",
        "-o /tmp/out",
        "-p q1 --partition=q2",
        "--mem",
        "--mem=",
        "--exclusive /bin/sh",
        "salloc --mem=256G",
        "--unknown=1",
    ],
)
def test_salloc_args_rejects_managed_unsafe_and_positional_tokens(bad_args: str) -> None:
    from xverif_loop.slurm.salloc import parse_salloc_args

    with pytest.raises(ValueError):
        parse_salloc_args(bad_args)


def test_runtime_config_resolves_bsub_and_salloc_env_args(tmp_path: Path) -> None:
    from xverif_loop.config import ConfigError, resolve_mcp_runtime_config

    cfg = resolve_mcp_runtime_config(
        {
            "HOME": str(tmp_path),
            "XVERIF_LSF_BSUB_ARGS": "-q bigmem -M 262144 -R 'select[mem>256000]' -R 'span[hosts=1]'",
            "XVERIF_SLURM_SALLOC_ARGS": "--partition=slurm_big --mem=256G -c 8",
        }
    )
    assert cfg.session_queue == "bigmem"
    assert cfg.session_resources == ("select[mem>256000]", "span[hosts=1]")
    assert cfg.lsf_bsub_args == "-q bigmem -M 262144 -R 'select[mem>256000]' -R 'span[hosts=1]'"
    assert cfg.slurm_session_partition == "slurm_big"
    assert cfg.slurm_salloc_args == "--partition=slurm_big --mem=256G -c 8"

    # Conflicting queue / partition env raises typed ConfigError.
    with pytest.raises(ConfigError) as lsf_err:
        resolve_mcp_runtime_config(
            {
                "HOME": str(tmp_path),
                "XVERIF_LSF_SESSION_QUEUE": "normal",
                "XVERIF_LSF_BSUB_ARGS": "-q bigmem",
            }
        )
    assert lsf_err.value.env_name == "XVERIF_LSF_BSUB_ARGS"

    with pytest.raises(ConfigError) as slurm_err:
        resolve_mcp_runtime_config(
            {
                "HOME": str(tmp_path),
                "XVERIF_SLURM_SESSION_PARTITION": "normal",
                "XVERIF_SLURM_SALLOC_ARGS": "--partition=bigmem",
            }
        )
    assert slurm_err.value.env_name == "XVERIF_SLURM_SALLOC_ARGS"


def test_session_manager_validates_backend_mismatch_conflicts_and_cache_bounds(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    from xverif_loop.config import (
        ConfigError,
        MAX_SESSION_CACHE_BYTES,
        resolve_mcp_runtime_config,
    )
    from xverif_loop.logging import resolve_logger
    from xverif_loop.sessions.session_manager import McpSessionManager

    # Isolate from host shell env (hermetic unit test).
    for key in (
        "XDEBUG_ANALYSIS_CACHE_MAX_BYTES",
        "XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES",
        "XVERIF_TOOLCHAINS_CONFIG",
    ):
        monkeypatch.delenv(key, raising=False)

    def make_mgr(backend_mode: str, tool_backend: str = "xdebug") -> McpSessionManager:
        rt = resolve_mcp_runtime_config(
            {"HOME": str(tmp_path), "XVERIF_MCP_BACKEND": backend_mode}
        )
        return McpSessionManager(
            runtime=rt,
            backend=tool_backend,
            logger=resolve_logger(rt),
        )

    # Backend mismatch fail-closed (no silent ignore).
    for mode, kw, expected_opt in (
        ("direct", {"bsub_args": "-M 262144"}, "bsub_args"),
        ("slurm", {"bsub_args": "-M 262144"}, "bsub_args"),
        ("direct", {"salloc_args": "--mem=256G"}, "salloc_args"),
        ("lsf", {"salloc_args": "--mem=256G"}, "salloc_args"),
    ):
        rsp = make_mgr(mode).open_session(name="s0", fsdb="w.fsdb", **kw)
        assert rsp["ok"] is False
        assert rsp["error"]["code"] == "INVALID_SCHEDULER_OPTION"
        assert rsp["error"]["option"] == expected_opt

    # Conflicting queue / resource vs bsub_args or salloc_args.
    rsp_lsf_q = make_mgr("lsf").open_session(
        name="s1", fsdb="w.fsdb", queue="q1", bsub_args="-q q2 -M 262144",
    )
    assert rsp_lsf_q["ok"] is False
    assert rsp_lsf_q["error"]["code"] == "INVALID_LSF_OPTION"

    rsp_lsf_r = make_mgr("lsf").open_session(
        name="s2", fsdb="w.fsdb", resource="rusage[mem=1000]", bsub_args="-R 'rusage[mem=2000]'",
    )
    assert rsp_lsf_r["ok"] is False
    assert rsp_lsf_r["error"]["code"] == "INVALID_LSF_OPTION"

    rsp_slurm_p = make_mgr("slurm").open_session(
        name="s3", fsdb="w.fsdb", queue="p1", salloc_args="--partition=p2 --mem=256G",
    )
    assert rsp_slurm_p["ok"] is False
    assert rsp_slurm_p["error"]["code"] == "INVALID_SCHEDULER_OPTION"

    # Cache budget validation: booleans, negative, > 256 GiB, hard=0, soft>hard, and xcov rejection.
    direct_mgr = make_mgr("direct", "xdebug")
    for bad_kw in (
        {"npi_vc_cache_max_bytes": True},
        {"npi_vc_cache_max_bytes": -1},
        {"npi_vc_cache_max_bytes": MAX_SESSION_CACHE_BYTES + 1},
        {"analysis_cache_max_bytes": MAX_SESSION_CACHE_BYTES + 1},
        {"analysis_cache_hard_max_bytes": 0},
        {"analysis_cache_hard_max_bytes": MAX_SESSION_CACHE_BYTES + 1},
        {"clock_edge_cache_max_bytes": -5},
        {"clock_edge_cache_max_bytes": MAX_SESSION_CACHE_BYTES + 1},
        {
            "analysis_cache_max_bytes": 4 * 1024**3,
            "analysis_cache_hard_max_bytes": 2 * 1024**3,
        },
    ):
        rsp = direct_mgr.open_session(name="s4", fsdb="w.fsdb", **bad_kw)
        assert rsp["ok"] is False, bad_kw
        assert rsp["error"]["code"] == "INVALID_ARGUMENT", (bad_kw, rsp)

    # Single-sided soft > default hard (2 GiB) or hard < default soft (1 GiB) rejected pre-launch.
    bad_soft_only = direct_mgr.open_session(
        name="s4_soft", fsdb="w.fsdb", analysis_cache_max_bytes=4 * 1024**3,
    )
    assert bad_soft_only["ok"] is False
    assert bad_soft_only["error"]["code"] == "INVALID_ARGUMENT"
    assert bad_soft_only["error"]["invalid_arg"] == "analysis_cache_max_bytes"

    bad_hard_only = direct_mgr.open_session(
        name="s4_hard", fsdb="w.fsdb", analysis_cache_hard_max_bytes=512 * 1024 * 1024,
    )
    assert bad_hard_only["ok"] is False
    assert bad_hard_only["error"]["code"] == "INVALID_ARGUMENT"
    assert bad_hard_only["error"]["invalid_arg"] == "analysis_cache_hard_max_bytes"

    # Control chars rejected in queue / resource and env vars.
    lsf_mgr = make_mgr("lsf", "xdebug")
    for bad_val in ("big\nmem", "big\rmem", "big\x00mem"):
        r_q = lsf_mgr.open_session(name="s4_ctl", fsdb="w.fsdb", queue=bad_val)
        assert r_q["ok"] is False and r_q["error"]["code"] == "INVALID_LSF_OPTION"
        r_r = lsf_mgr.open_session(name="s4_ctl", fsdb="w.fsdb", resource=bad_val)
        assert r_r["ok"] is False and r_r["error"]["code"] == "INVALID_LSF_OPTION"
    for env_key in ("XVERIF_LSF_SESSION_QUEUE", "XVERIF_LSF_SESSION_RESOURCE", "XVERIF_SLURM_SESSION_PARTITION"):
        with pytest.raises(ConfigError):
            resolve_mcp_runtime_config({env_key: "bad\nline"})

    xcov_mgr = make_mgr("direct", "xcov")
    rsp_cov = xcov_mgr.open_session(
        name="cov0", fsdb="sim.vdb", npi_vc_cache_max_bytes=64 * 1024 * 1024,
    )
    assert rsp_cov["ok"] is False
    assert rsp_cov["error"]["code"] == "INVALID_ARGUMENT"


def test_wrapper_param_contract_and_mcp_tool_descriptions() -> None:
    from xverif_loop.wrapper import validate_method_params
    from xverif_mcp.server import mcp

    # Wrapper RPC accepts valid overrides and rejects wrong types (including bool for int).
    validate_method_params(
        "debug.session.open",
        {
            "name": "gls_big",
            "fsdb": "waves.fsdb",
            "bsub_args": "-q bigmem -M 262144 -n 8",
            "npi_vc_cache_max_bytes": 274877906944,
            "analysis_cache_max_bytes": 1073741824,
            "analysis_cache_hard_max_bytes": 17179869184,
            "clock_edge_cache_max_bytes": 1073741824,
        },
    )
    validate_method_params(
        "cov.session.open",
        {
            "name": "cov_big",
            "vdb": "merged.vdb",
            "salloc_args": "--partition=bigmem --mem=256G -c 8",
        },
    )
    with pytest.raises(TypeError):
        validate_method_params(
            "debug.session.open",
            {"name": "gls_big", "fsdb": "waves.fsdb", "npi_vc_cache_max_bytes": True},
        )

    # MCP FastMCP tool schema exposes all new parameters and clear anti-misuse descriptions.
    debug_tool = mcp._tool_manager.get_tool("xverif_debug_session_open")
    assert debug_tool is not None
    props = debug_tool.parameters["properties"]
    for param in (
        "queue",
        "resource",
        "bsub_args",
        "salloc_args",
        "npi_vc_cache_max_bytes",
        "analysis_cache_max_bytes",
        "analysis_cache_hard_max_bytes",
        "clock_edge_cache_max_bytes",
    ):
        assert param in props, param
        assert props[param].get("description"), param
    assert "NOT a total xdebug process memory cap" in props["npi_vc_cache_max_bytes"]["description"]
    assert "256 GiB" in props["npi_vc_cache_max_bytes"]["description"]
    assert "0 disables proactive soft LRU eviction" in props["analysis_cache_max_bytes"]["description"]
    assert "0 disables protocol caching" not in props["analysis_cache_max_bytes"]["description"]
    assert "256 GiB" in props["analysis_cache_hard_max_bytes"]["description"]
    assert "256 GiB" in props["clock_edge_cache_max_bytes"]["description"]

    cov_tool = mcp._tool_manager.get_tool("xverif_cov_session_open")
    assert cov_tool is not None
    cov_props = cov_tool.parameters["properties"]
    assert "bsub_args" in cov_props and cov_props["bsub_args"].get("description")
    assert "salloc_args" in cov_props and cov_props["salloc_args"].get("description")


def test_security_adversarial_bsub_and_salloc_parsing_and_prefix_locking() -> None:
    from xverif_loop.lsf.bsub import BsubOptions, BsubRunner, parse_bsub_args
    from xverif_loop.sessions.scheduler import split_scheduler_command
    from xverif_loop.slurm.salloc import SallocOptions, SallocRunner, parse_salloc_args

    # P0-1: Slurm --nice space-separated RCE must be rejected; bare --nice & --nice=<int> allowed.
    for bad_nice in (
        "--nice /bin/sh -c 'id'",
        "--nice 100",
        "--nice=abc",
        "--nice=--exclusive",
        "--mem -c",
        "--mem=-c",
    ):
        with pytest.raises(ValueError):
            parse_salloc_args(bad_nice)
    assert parse_salloc_args("--nice").tokens == ("--nice",)
    assert parse_salloc_args("--nice=500 --mem=64G").tokens == ("--nice=500", "--mem=64G")
    assert parse_salloc_args("--nice=-10").tokens == ("--nice=-10",)

    # P2-3: LSF forbids -a, -Is, -Ip, -r and leading-dash unary values (except -gpu -).
    for bad_bsub in (
        "-a esub_hack",
        "-Is",
        "-Ip",
        "-r",
        "-M -n",
        "-q -bigmem",
        "-qbigmem",
    ):
        with pytest.raises(ValueError):
            parse_bsub_args(bad_bsub)
    assert parse_bsub_args("-gpu - -M 65536").tokens == ("-gpu", "-", "-M", "65536")

    # P0-2: Executable prefix splitting locks wrapper scripts/env/python -m, never bsub -m <host>.
    assert split_scheduler_command(
        ["bsub", "-m", "small_hosts", "-M", "16384"], source="XVERIF_LSF_BSUB"
    ) == (["bsub"], ["-m", "small_hosts", "-M", "16384"])
    assert split_scheduler_command(
        ["/usr/bin/python3", "/opt/site/salloc_wrapper.py", "--mem=16G"],
        source="XVERIF_SLURM_SALLOC",
    ) == (["/usr/bin/python3", "/opt/site/salloc_wrapper.py"], ["--mem=16G"])
    assert split_scheduler_command(
        ["/usr/bin/python3", "-u", "-m", "xverif_loop.lsf.fake_bsub", "-M", "1024"],
        source="XVERIF_LSF_BSUB",
    ) == (["/usr/bin/python3", "-u", "-m", "xverif_loop.lsf.fake_bsub"], ["-M", "1024"])
    assert split_scheduler_command(
        ["env", "FOO=1", "bsub", "-M", "1024"], source="XVERIF_LSF_BSUB"
    ) == (["env", "FOO=1", "bsub"], ["-M", "1024"])
    assert split_scheduler_command(
        ["sh", "/opt/site/bsub.sh", "-M", "1024"], source="XVERIF_LSF_BSUB"
    ) == (["sh", "/opt/site/bsub.sh"], ["-M", "1024"])
    with pytest.raises(ValueError):
        split_scheduler_command(["/usr/bin/python3"], source="XVERIF_SLURM_SALLOC")
    with pytest.raises(ValueError):
        split_scheduler_command(["sh", "-c", "echo hi"], source="XVERIF_LSF_BSUB")

    # Python wrapper script stays locked under salloc_args="-c 8" (never turns into python3 -c!).
    py_salloc = SallocRunner("/usr/bin/python3 /opt/site/salloc_wrapper.py --mem=16G")
    argv = py_salloc.build(
        ["xdebug", "--stdio-loop"],
        SallocOptions(job_name="j1", wall_time="60", salloc_args="--mem=256G -c 8"),
    )
    assert argv[:4] == ["/usr/bin/python3", "/opt/site/salloc_wrapper.py", "--mem=256G", "-c"]

    # bsub -m small_hosts can be cleanly overridden by bsub_args="-m bigmem_hosts".
    host_bsub = BsubRunner("bsub -m small_hosts -M 16384")
    bargv = host_bsub.build(
        ["xdebug", "--stdio-loop"],
        BsubOptions(job_name="j2", wall_time="60", bsub_args="-m bigmem_hosts -M 262144"),
    )
    assert bargv.count("-m") == 1
    assert bargv[bargv.index("-m") + 1] == "bigmem_hosts"
    assert "small_hosts" not in bargv

    # P2-2: Managed flags in XVERIF_SLURM_SALLOC / XVERIF_LSF_BSUB rejected even with attached short flags.
    for bad_salloc_cmd in (
        "salloc -Jfoo",
        "salloc -t60",
        "salloc -pfoo",
        "salloc --partition=foo",
        "perl /opt/site/salloc.pl",
        "sg eda salloc",
        "salloc --mem=16G /bin/sh",
    ):
        with pytest.raises(ValueError):
            SallocRunner(bad_salloc_cmd).build(
                ["xdebug", "--stdio-loop"],
                SallocOptions(job_name="j1", wall_time="60", salloc_args="--mem=64G"),
            )
    for bad_bsub_cmd in (
        "bsub -W60",
        "bsub -Jfoo",
        "bsub -qfoo",
        "bsub -q q0",
        "bsub -R 'select[mem>1]'",
        "perl /opt/site/bsub.pl",
        "bsub -M 16384 /bin/sh",
    ):
        with pytest.raises(ValueError):
            BsubRunner(bad_bsub_cmd).build(
                ["xdebug", "--stdio-loop"],
                BsubOptions(queue="interactive", job_name="j1", wall_time="60"),
            )
    # P2-1: -W rejected unconditionally even with wall_time=None; -We60 allowed; -q rejected even with bsub_args.
    with pytest.raises(ValueError, match="must not set -W"):
        BsubRunner("bsub -W 60").build(["xdebug", "--stdio-loop"], BsubOptions(wall_time=None))
    with pytest.raises(ValueError, match="must not preconfigure -q"):
        BsubRunner("bsub -q q0").build(
            ["xdebug", "--stdio-loop"],
            BsubOptions(bsub_args="-M 64000"),
        )
    we_argv = BsubRunner("bsub -We60").build(["xdebug", "--stdio-loop"], BsubOptions(wall_time="60"))
    assert "-We60" in we_argv and "-W" in we_argv

    # P0-1 / P1-1 / P2-2: pypy3, python3.13t, chained env, bash -eu, compact python flags, and python -I vs bsub -I.
    assert split_scheduler_command(
        ["pypy3", "/opt/site/salloc_wrapper.py", "--mem=16G"], source="XVERIF_SLURM_SALLOC"
    ) == (["pypy3", "/opt/site/salloc_wrapper.py"], ["--mem=16G"])
    assert split_scheduler_command(
        ["python3.13t", "/opt/site/salloc_wrapper.py", "--mem=16G"], source="XVERIF_SLURM_SALLOC"
    ) == (["python3.13t", "/opt/site/salloc_wrapper.py"], ["--mem=16G"])
    assert split_scheduler_command(
        ["env", "FOO=1", "env", "BAR=2", "bsub", "-M", "1024"], source="XVERIF_LSF_BSUB"
    ) == (["env", "FOO=1", "env", "BAR=2", "bsub"], ["-M", "1024"])
    assert split_scheduler_command(
        ["bash", "-eu", "/opt/site/bsub.sh", "-M", "1024"], source="XVERIF_LSF_BSUB"
    ) == (["bash", "-eu", "/opt/site/bsub.sh"], ["-M", "1024"])
    assert split_scheduler_command(
        ["bash", "--", "/opt/site/bsub.sh", "-M", "1024"], source="XVERIF_LSF_BSUB"
    ) == (["bash", "--", "/opt/site/bsub.sh"], ["-M", "1024"])
    assert split_scheduler_command(
        ["python3", "-uB", "-mfake_mod", "-M", "1024"], source="XVERIF_LSF_BSUB"
    ) == (["python3", "-uB", "-mfake_mod"], ["-M", "1024"])
    assert split_scheduler_command(
        ["python3", "--", "/opt/site/bsub.py", "-M", "1024"], source="XVERIF_LSF_BSUB"
    ) == (["python3", "--", "/opt/site/bsub.py"], ["-M", "1024"])
    with pytest.raises(ValueError, match="unsupported env flag"):
        split_scheduler_command(["env", "-S", "bsub -M 1024"], source="XVERIF_LSF_BSUB")
    with pytest.raises(ValueError):
        split_scheduler_command(["python3", "-c", "import os"], source="XVERIF_SLURM_SALLOC")

    # P1-1: python3 -I <wrapper> must STILL emit bsub -I after the wrapper script!
    iso_argv = BsubRunner("python3 -I /opt/site/bsub_wrapper.py").build(
        ["xdebug", "--stdio-loop"], BsubOptions(queue="q1", job_name="j1", wall_time="60")
    )
    assert iso_argv[:3] == ["python3", "-I", "/opt/site/bsub_wrapper.py"]
    assert "-I" in iso_argv[3:]

    # P3-2: --exclusive=user reports clear boolean flag error instead of self-contradiction.
    with pytest.raises(ValueError, match="does not accept '=value'"):
        parse_salloc_args("--exclusive=user")


def test_effective_scheduler_args_truth_matches_argv_on_queue_or_resource_override(
    tmp_path: Path,
) -> None:
    from xverif_loop.lsf.bsub import BsubOptions, BsubRunner
    from xverif_loop.sessions.launchers import LaunchConfig, LsfLauncher
    from xverif_loop.slurm.salloc import SallocOptions, SallocRunner
    from xverif_loop.config import resolve_mcp_runtime_config
    from xverif_loop.logging import resolve_logger

    # LSF: default_bsub_args has -q default_q -R 'select[mem>32000]' -M 64000;
    # explicit queue/resource overrides must update effective_bsub_args so it never lies.
    bsub_runner = BsubRunner(
        "bsub",
        default_bsub_args="-q default_q -R 'select[mem>32000]' -M 64000",
    )
    resolved_lsf = bsub_runner.resolve(
        ["xdebug", "--stdio-loop"],
        BsubOptions(queue="bigmem", resource="rusage[mem=256000]", job_name="j1", wall_time="120"),
    )
    assert resolved_lsf.queue == "bigmem"
    assert resolved_lsf.resource == "rusage[mem=256000]"
    assert resolved_lsf.effective_bsub_args is not None
    assert "default_q" not in resolved_lsf.effective_bsub_args
    assert "select[mem>32000]" not in resolved_lsf.effective_bsub_args
    assert "bigmem" in resolved_lsf.effective_bsub_args
    assert "rusage[mem=256000]" in resolved_lsf.effective_bsub_args
    assert "-M 64000" in resolved_lsf.effective_bsub_args

    # Slurm: default_salloc_args has --partition=default_p --mem=32G; explicit queue="bigmem" updates it.
    salloc_runner = SallocRunner(
        "salloc",
        default_salloc_args="--partition=default_p --mem=32G",
    )
    resolved_slurm = salloc_runner.resolve(
        ["xdebug", "--stdio-loop"],
        SallocOptions(queue="bigmem", job_name="j2", wall_time="120"),
    )
    assert resolved_slurm.queue == "bigmem"
    assert resolved_slurm.effective_salloc_args is not None
    assert "default_p" not in resolved_slurm.effective_salloc_args
    assert "bigmem" in resolved_slurm.effective_salloc_args
    assert "--mem=32G" in resolved_slurm.effective_salloc_args

    # LsfLauncher symmetrically rejects salloc_args.
    runtime = resolve_mcp_runtime_config({
        "HOME": str(tmp_path),
        "XVERIF_MCP_LOG_DIR": str(tmp_path / "logs"),
        "XVERIF_MCP_BACKEND": "lsf",
    })
    launcher = LsfLauncher(bsub_runner)
    with pytest.raises(ValueError, match="salloc_args is not supported by the LSF backend"):
        launcher._options(
            LaunchConfig(
                alias="s0",
                xdebug_bin="xdebug",
                runtime=runtime,
                logger=resolve_logger(runtime),
                salloc_args="--mem=64G",
            )
        )


def test_sdk_free_wrapper_dispatch_extracts_and_strips_scheduler_and_cache_args(
    tmp_path: Path,
) -> None:
    from xverif_loop.config import resolve_mcp_runtime_config
    from xverif_loop.wrapper import LoopWrapperService

    runtime = resolve_mcp_runtime_config({
        "HOME": str(tmp_path),
        "XVERIF_MCP_LOG_DIR": str(tmp_path / "logs"),
        "XVERIF_MCP_BACKEND": "lsf",
    })
    service = LoopWrapperService(runtime=runtime)
    recorded: dict = {}

    def fake_debug_open(**kwargs):
        recorded["debug"] = kwargs
        return {"ok": False, "error": {"code": "SYNTHETIC_STOP", "message": "stop"}}

    def fake_cov_open(**kwargs):
        recorded["cov"] = kwargs
        return {"ok": False, "error": {"code": "SYNTHETIC_STOP", "message": "stop"}}

    service.debug.open_session = fake_debug_open  # type: ignore[method-assign]
    service.cov.open_session = fake_cov_open  # type: ignore[method-assign]

    # SDK-free native.request for xdebug session.open extracts scheduler & cache args and strips them from native_open_args.
    service.dispatch({
        "id": "r1",
        "method": "native.request",
        "params": {
            "tool": "xdebug",
            "output_format": "json",
            "request": {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": "postsim.fsdb"},
                "args": {
                    "name": "sdk_free_big",
                    "queue": "bigmem",
                    "bsub_args": "-q bigmem -M 262144 -n 8",
                    "npi_vc_cache_max_bytes": 134217728,
                    "analysis_cache_max_bytes": 4 * 1024**3,
                    "analysis_cache_hard_max_bytes": 8 * 1024**3,
                    "clock_edge_cache_max_bytes": 268435456,
                },
            },
        },
    })
    dbg = recorded["debug"]
    assert dbg["queue"] == "bigmem"
    assert dbg["bsub_args"] == "-q bigmem -M 262144 -n 8"
    assert dbg["npi_vc_cache_max_bytes"] == 134217728
    assert dbg["analysis_cache_max_bytes"] == 4 * 1024**3
    assert dbg["analysis_cache_hard_max_bytes"] == 8 * 1024**3
    assert dbg["clock_edge_cache_max_bytes"] == 268435456
    assert dbg["native_open_args"] == {"name": "sdk_free_big"}

    # UDS debug.session.open forwards all cache & scheduler params; cov.session.open rejects cache params.
    service.dispatch({
        "id": "r2",
        "method": "debug.session.open",
        "params": {
            "name": "uds_big",
            "fsdb": "postsim.fsdb",
            "bsub_args": "-q bigmem -M 262144",
            "npi_vc_cache_max_bytes": 67108864,
        },
    })
    assert recorded["debug"]["bsub_args"] == "-q bigmem -M 262144"
    assert recorded["debug"]["npi_vc_cache_max_bytes"] == 67108864

    cov_reject = service.dispatch({
        "id": "r3",
        "method": "cov.session.open",
        "params": {
            "name": "cov_bad",
            "vdb": "merged.vdb",
            "npi_vc_cache_max_bytes": 67108864,
        },
    })
    assert cov_reject["ok"] is False
    assert cov_reject["error"]["code"] == "INVALID_PARAMS"

    # Real cov manager in SDK-free native.request rejects xdebug cache arg pre-launch.
    service2 = LoopWrapperService(runtime=runtime)
    cov_native_reject = service2.dispatch({
        "id": "r4",
        "method": "native.request",
        "params": {
            "tool": "xcov",
            "output_format": "json",
            "request": {
                "api_version": "xcov.v1",
                "action": "session.open",
                "target": {"vdb": "merged.vdb"},
                "args": {
                    "name": "cov_native_bad",
                    "npi_vc_cache_max_bytes": 67108864,
                },
            },
        },
    })
    assert cov_native_reject["result"]["transport"]["ok"] is False
    assert cov_native_reject["result"]["transport"]["error"]["code"] == "INVALID_ARGUMENT"

    # P2-4: Explicit JSON null for scheduler or cache keys must be rejected, never silently dropped.
    null_bsub = service2.dispatch({
        "id": "r5",
        "method": "native.request",
        "params": {
            "tool": "xdebug",
            "output_format": "json",
            "request": {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": "w.fsdb"},
                "args": {"name": "null_sched", "bsub_args": None},
            },
        },
    })
    assert null_bsub["result"]["transport"]["ok"] is False
    assert null_bsub["result"]["transport"]["error"]["code"] == "INVALID_SCHEDULER_OPTION"

    null_cache = service2.dispatch({
        "id": "r6",
        "method": "native.request",
        "params": {
            "tool": "xcov",
            "output_format": "json",
            "request": {
                "api_version": "xcov.v1",
                "action": "session.open",
                "target": {"vdb": "m.vdb"},
                "args": {"name": "null_cache", "npi_vc_cache_max_bytes": None},
            },
        },
    })
    assert null_cache["result"]["transport"]["ok"] is False
    assert null_cache["result"]["transport"]["error"]["code"] == "INVALID_ARGUMENT"


def test_single_sided_analysis_cache_preflight_respects_toolchain_env(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    import json
    from xverif_loop.config import resolve_mcp_runtime_config
    from xverif_loop.logging import resolve_logger
    from xverif_loop.sessions.session_manager import McpSessionManager

    dist = tmp_path / "dist"
    tc_bin = dist / "V-2025" / "xdebug"
    tc_bin.parent.mkdir(parents=True)
    tc_bin.write_text("#!/bin/sh\nexit 1\n", encoding="utf-8")
    tc_bin.chmod(0o755)
    (dist / "V-2025" / "libexec").mkdir(parents=True)
    engine = dist / "V-2025" / "libexec" / "xdebug-engine"
    engine.write_text("#!/bin/sh\nexit 1\n", encoding="utf-8")
    engine.chmod(0o755)

    cfg_path = tmp_path / "toolchains.json"
    cfg_path.write_text(
        json.dumps({
            "schema_version": "xverif-toolchains.v1",
            "dist_root": str(dist),
            "default": "V-2025",
            "toolchains": {
                "V-2025": {
                    "vcs_version": "V-2025",
                    "verdi_version": "V-2025",
                    "env": {
                        "VCS_HOME": str(tmp_path / "eda" / "vcs"),
                        "VERDI_HOME": str(tmp_path / "eda" / "verdi"),
                        "XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES": str(1024**3),
                    },
                },
            },
        }),
        encoding="utf-8",
    )
    cfg_path.chmod(0o600)
    monkeypatch.setenv("XVERIF_TOOLCHAINS_CONFIG", str(cfg_path))
    monkeypatch.setenv("XDEBUG_ANALYSIS_CACHE_HARD_MAX_BYTES", str(16 * 1024**3))

    rt = resolve_mcp_runtime_config({"HOME": str(tmp_path), "XVERIF_MCP_BACKEND": "direct"})
    mgr = McpSessionManager(runtime=rt, backend="xdebug", logger=resolve_logger(rt))
    # Host env says 16 GiB hard, but toolchain env lowers hard to 1 GiB -> soft=2 GiB must be rejected pre-launch!
    rsp = mgr.open_session(
        name="tc_soft_reject",
        fsdb="w.fsdb",
        toolchain="V-2025",
        analysis_cache_max_bytes=2 * 1024**3,
    )
    assert rsp["ok"] is False
    assert rsp["error"]["code"] == "INVALID_ARGUMENT"
    assert rsp["error"]["invalid_arg"] == "analysis_cache_max_bytes"
    assert "tc_soft_reject" not in mgr._opening
    sess_logs = sorted((rt.log_root / "sessions" / "tc_soft_reject").glob("owners/*/session.ndjson"))
    assert sess_logs
    events = [
        json.loads(line)
        for p in sess_logs
        for line in p.read_text(encoding="utf-8").splitlines()
        if line.strip()
    ]
    assert any(
        e.get("phase") == "manager.open.rejected" and e.get("error_code") == "INVALID_ARGUMENT"
        for e in events
    )


def test_round3_security_hardening_fingerprints_doctor_and_xcov(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    import json
    from xverif_loop.config import ConfigError, resolve_mcp_runtime_config
    from xverif_loop.lsf.bsub import BsubOptions, BsubRunner
    from xverif_loop.sessions.scheduler import (
        active_scheduler_env_keys,
        scheduler_runtime_fingerprint,
        split_scheduler_command,
    )
    from xverif_loop.slurm.salloc import SallocOptions, SallocRunner, parse_salloc_args
    from xverif_loop.wrapper import LoopWrapperService
    from xverif_mcp.adapters.xcov import XverifCoverageAdapter

    # Isolate from host shell env and redirect HOME/log dir to tmp_path so unit tests are strictly hermetic.
    monkeypatch.setenv("HOME", str(tmp_path))
    monkeypatch.setenv("XVERIF_MCP_LOG_DIR", str(tmp_path / "doctor_logs"))
    for key in (
        "XVERIF_LSF_SESSION_QUEUE",
        "XVERIF_LSF_SESSION_RESOURCE",
        "XVERIF_LSF_SESSION_WALL_TIME_SEC",
        "XVERIF_LSF_BSUB",
        "XVERIF_LSF_BSUB_ARGS",
        "XVERIF_LSF_BKILL",
        "XVERIF_SLURM_SESSION_PARTITION",
        "XVERIF_SLURM_SESSION_WALL_TIME_SEC",
        "XVERIF_SLURM_SALLOC",
        "XVERIF_SLURM_SALLOC_ARGS",
        "XVERIF_SLURM_SCANCEL",
        "XVERIF_SLURM_SQUEUE",
        "XVERIF_TOOLCHAINS_CONFIG",
    ):
        monkeypatch.delenv(key, raising=False)

    # P1-1 / P2-1 / P2-4: Bsub default flag strictness (reject dangling --*, bad -We, control chars, bad values).
    for bad_bsub in (
        "bsub -P -I",
        "bsub -M -Is",
        "bsub -M --",
        'bsub -M ""',
        "bsub -u",
        "bsub -K",
        "bsub --comment",
        "bsub --=foo",
        "bsub ---",
        "bsub --foo=",
        "bsub --foo=-I",
        "bsub -Weabc",
        "bsub -We-I",
        'bsub -P "a\nb"',
    ):
        with pytest.raises(ValueError):
            BsubRunner(bad_bsub).build(["xdebug", "--stdio-loop"], BsubOptions(queue="q1", wall_time="60"))
    with pytest.raises(ValueError):
        BsubRunner("bsub").resolve(["xdebug"], BsubOptions(queue="q\n1"))
    with pytest.raises(ValueError):
        BsubRunner("bsub").resolve(["xdebug"], BsubOptions(resource="r\n1"))
    # Valid --key=val site flag and numeric -We1:30 allowed.
    site_bsub = BsubRunner("bsub --site-profile=bigmem -We1:30").build(
        ["xdebug", "--stdio-loop"], BsubOptions(queue="q1", wall_time="60")
    )
    assert "--site-profile=bigmem" in site_bsub and "-We1:30" in site_bsub

    # P1-2 / P2-2 / P2-4: Slurm bundled/abbreviated managed flags, invalid --=foo, --nic=abc, --exclusiv=1, newlines.
    for bad_salloc in (
        "salloc -vpgpu",
        "salloc -vJevil",
        "salloc -vt1",
        "salloc -vN2",
        "salloc -vn4",
        "salloc --part=gpu",
        "salloc --job-n=evil",
        "salloc --ti=1",
        "salloc --ntas=4",
        "salloc -G",
        "salloc --comment",
        "salloc --mem --",
        "salloc --mem -p",
        'salloc --mem ""',
        "salloc --=foo",
        "salloc ---=foo",
        "salloc --nic=abc",
        "salloc --nic=\uff11\uff10",
        "salloc --exclusiv=1",
        'salloc -A "a\nb"',
    ):
        with pytest.raises(ValueError):
            SallocRunner(bad_salloc).build(["xdebug", "--stdio-loop"], SallocOptions(wall_time="60"))
    with pytest.raises(ValueError):
        SallocRunner("salloc").resolve(["xdebug"], SallocOptions(queue="p\n1"))

    # P2-3: split_scheduler_command rejects empty executable/module/script/env-flag values.
    for bad_tokens in (
        ["python3", "-m", ""],
        ["python3", ""],
        ["sh", ""],
        ["env", ""],
        ["env", "--unset=", "bsub"],
        ["env", "--chdir=", "bsub"],
        ["env", "-u", "", "bsub"],
        ["python3", "-W", "", "/opt/wrapper.py"],
        ["-/env", "bsub"],
        [" /usr/bin/env", "bsub"],
        ["python3", "-W ", "/opt/wrapper.py"],
        ["env", "A=1\n2", "bsub"],
    ):
        with pytest.raises(ValueError):
            split_scheduler_command(bad_tokens, source="XVERIF_LSF_BSUB")

    active_lsf = active_scheduler_env_keys(
        "lsf",
        {"XVERIF_LSF_BSUB": "bsub", "XVERIF_LSF_BKILL": "bkill", "XVERIF_LOOP_FAKE_LSF": "1"},
    )
    assert active_lsf == sorted(active_lsf)

    # P3-1: Non-ASCII digits in --nice and _env_float, plus newline in XVERIF_LSF_BSUB rejected.
    with pytest.raises(ValueError):
        parse_salloc_args("--nice=\uff11\uff10\uff10")
    with pytest.raises(ConfigError):
        resolve_mcp_runtime_config({"XVERIF_MCP_REQUEST_TIMEOUT_SEC": "\uff11\uff10"})
    with pytest.raises(ConfigError):
        resolve_mcp_runtime_config({"XVERIF_LSF_BSUB": 'bsub -P "a\nb"'})

    # P3-2: Leading '-' rejected for queue/resource env and direct runner options.
    for env_k in ("XVERIF_LSF_SESSION_QUEUE", "XVERIF_LSF_SESSION_RESOURCE", "XVERIF_SLURM_SESSION_PARTITION"):
        with pytest.raises(ConfigError):
            resolve_mcp_runtime_config({env_k: "--"})
    with pytest.raises(ValueError):
        BsubRunner("bsub").resolve(["xdebug"], BsubOptions(queue="--"))
    with pytest.raises(ValueError):
        SallocRunner("salloc").resolve(["xdebug"], SallocOptions(queue="--"))

    # P2-1: scheduler_runtime_fingerprint includes bkill/scancel/squeue and fake switches.
    assert scheduler_runtime_fingerprint("lsf", {"XVERIF_LSF_BKILL": "/bin/bk1"}) != (
        scheduler_runtime_fingerprint("lsf", {"XVERIF_LSF_BKILL": "/bin/bk2"})
    )
    assert scheduler_runtime_fingerprint("lsf", {"XVERIF_LOOP_FAKE_LSF": "1"}) is not None
    assert scheduler_runtime_fingerprint("slurm", {"XVERIF_SLURM_SCANCEL": "/bin/sc1"}) != (
        scheduler_runtime_fingerprint("slurm", {"XVERIF_SLURM_SCANCEL": "/bin/sc2"})
    )
    assert scheduler_runtime_fingerprint("slurm", {"XVERIF_SLURM_SQUEUE": "/bin/sq1"}) != (
        scheduler_runtime_fingerprint("slurm", {"XVERIF_SLURM_SQUEUE": "/bin/sq2"})
    )
    assert scheduler_runtime_fingerprint("slurm", {"XVERIF_LOOP_FAKE_SLURM": "1"}) is not None

    # P3-4: Slurm LoopWrapperService never reads LSF config env keys into Slurm logs.
    monkeypatch.setenv("XVERIF_LSF_CLI_LOADED_CONFIG_PATH", "/stale/lsf.json")
    monkeypatch.setenv("XVERIF_LSF_ENV_KEYS", "STALE_LSF_KEY")
    monkeypatch.setenv("XVERIF_SLURM_SALLOC_ARGS", "--partition=bigmem --mem=256G")
    slurm_rt = resolve_mcp_runtime_config({
        "HOME": str(tmp_path),
        "XVERIF_MCP_LOG_DIR": str(tmp_path / "slurm_logs"),
        "XVERIF_MCP_BACKEND": "slurm",
    })
    svc = LoopWrapperService(runtime=slurm_rt, mode="slurm", sdk_free_scheduler_manager=True)
    log_lines = [
        json.loads(line)
        for line in svc.logger.server_log_path().read_text(encoding="utf-8").splitlines()
        if line.strip()
    ]
    loaded_evts = [e for e in log_lines if e.get("phase") == "sdk_free.slurm_environment.loaded"]
    assert loaded_evts
    assert loaded_evts[-1].get("config_path") is None
    assert "STALE_LSF_KEY" not in loaded_evts[-1].get("variable_names", [])
    assert "XVERIF_SLURM_SALLOC_ARGS" in loaded_evts[-1].get("variable_names", [])

    # P2-3 / P2-5: XverifCoverageAdapter forwards bsub_args & salloc_args and projects them hermetically (no subprocess).
    seen_cov: dict = {}

    class _FakeCovManager:
        def open_session(self, **kw):
            seen_cov.clear()
            seen_cov.update(kw)
            return {"ok": True}

    cov_adapter = XverifCoverageAdapter(runtime=slurm_rt, session_manager=_FakeCovManager())
    cov_adapter._one_shot = lambda _req: {"ok": True, "data": {"schema": {"description": "Open VDB."}}}  # type: ignore[method-assign]
    cov_adapter.session_open(name="cov1", vdb="m.vdb", salloc_args="--partition=big --mem=128G")
    assert seen_cov["salloc_args"] == "--partition=big --mem=128G"
    cov_adapter.session_open(name="cov2", vdb="m.vdb", bsub_args="-q bigmem -M 131072")
    assert seen_cov["bsub_args"] == "-q bigmem -M 131072"
    cov_schema = cov_adapter.schema("session.open")
    assert "bsub_args" in cov_schema["data"]["args_schema"]["properties"]
    assert "salloc_args" in cov_schema["data"]["args_schema"]["properties"]

    # P2-3 / P3-5: lsf/doctor.py and slurm/doctor.py pass default_bsub_args / slurm_salloc_args + multi-R into launcher.
    from xverif_mcp.lsf import doctor as lsf_doctor
    from xverif_mcp.slurm import doctor as slurm_doctor

    captured_cfgs: list = []
    captured_lsf_runners: list = []
    captured_slurm_runtimes: list = []

    class _StopLauncher:
        def start(self, cfg):
            captured_cfgs.append(cfg)
            raise RuntimeError("stop-probe")

    def _capture_lsf_launcher(bsub_runner):
        captured_lsf_runners.append(bsub_runner)
        return _StopLauncher()

    def _capture_slurm_launcher(rt_arg):
        captured_slurm_runtimes.append(rt_arg)
        return _StopLauncher()

    monkeypatch.setenv("XVERIF_LSF_BSUB_ARGS", "-q big_doc -R 'rusage[mem=64000]' -R 'span[hosts=1]'")
    monkeypatch.setattr(lsf_doctor, "LsfLauncher", _capture_lsf_launcher)
    lsf_doctor.run(fake=True)
    assert captured_lsf_runners and captured_lsf_runners[-1].default_bsub_args == (
        "-q big_doc -R 'rusage[mem=64000]' -R 'span[hosts=1]'"
    )
    assert captured_cfgs and captured_cfgs[-1].queue == "big_doc"
    assert captured_cfgs[-1].resources == ("rusage[mem=64000]", "span[hosts=1]")

    monkeypatch.setenv("XVERIF_SLURM_SALLOC_ARGS", "--partition=slurm_doc --mem=128G")
    monkeypatch.setattr(slurm_doctor, "build_launcher", _capture_slurm_launcher)
    slurm_doctor.run(fake=True)
    assert captured_slurm_runtimes and captured_slurm_runtimes[-1].slurm_salloc_args == (
        "--partition=slurm_doc --mem=128G"
    )
    assert captured_cfgs[-1].queue == "slurm_doc"
