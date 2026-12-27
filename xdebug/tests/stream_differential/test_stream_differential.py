from __future__ import annotations

import os
import subprocess
from pathlib import Path
from typing import Any, Iterator

import pytest

from runner import CliRunner, HybridCliRunner
from synthetic.test_stream_v1_real_waveform import (
    test_stream_v1_cache_scope_repository_contract as run_cache_contract,
)
from synthetic.test_stream_v1_real_waveform import (
    test_stream_v1_real_waveform_actions as run_action_matrix,
)


def _make_jobs() -> int:
    raw = os.environ.get("XVERIF_MAKE_JOBS", "").strip()
    if raw.isdigit() and int(raw) > 0:
        return int(raw)
    return max(1, min(os.cpu_count() or 1, 8))


@pytest.fixture(scope="session")
def stream_differential_binary(repo_root: Path, xdebug_root: Path) -> Path:
    dist_dir = xdebug_root / "build" / "tests" / "stream-differential-dist"
    subprocess.run(
        [
            "make",
            "-C",
            str(xdebug_root),
            f"-j{_make_jobs()}",
            "stream-differential-test-dist",
            f"STREAM_DIFFERENTIAL_DIST={dist_dir}",
        ],
        cwd=repo_root,
        check=True,
    )
    binary = dist_dir / "xdebug"
    engine = dist_dir / "libexec" / "xdebug-engine"
    assert binary.is_file(), f"missing differential frontend: {binary}"
    assert engine.is_file(), f"missing differential engine: {engine}"
    return binary


@pytest.fixture
def differential_cli_runner(
    repo_root: Path,
    isolated_home: Path,
    stream_differential_binary: Path,
) -> Iterator[HybridCliRunner]:
    runner = HybridCliRunner(
        stream_differential_binary,
        cwd=repo_root,
        base_env={
            "HOME": str(isolated_home),
            "XVERIF_HOME": str(repo_root),
            "XVERIF_TEST_TMPDIR": str(isolated_home.parent),
        },
    )
    try:
        yield runner
    finally:
        runner.close()


@pytest.mark.synthetic
@pytest.mark.waveform
@pytest.mark.stream
@pytest.mark.regression
@pytest.mark.slow
def test_stream_differential_action_matrix(
    differential_cli_runner: CliRunner,
    xdebug_root: Path,
    artifact_root: Path,
    tmp_path: Path,
    xverif_fixture: Any,
) -> None:
    run_action_matrix(
        differential_cli_runner,
        xdebug_root,
        artifact_root,
        tmp_path,
        xverif_fixture,
    )


@pytest.mark.synthetic
@pytest.mark.waveform
@pytest.mark.stream
@pytest.mark.regression
@pytest.mark.slow
def test_stream_differential_cache_contract(
    differential_cli_runner: CliRunner,
    xdebug_root: Path,
    artifact_root: Path,
    tmp_path: Path,
    xverif_fixture: Any,
) -> None:
    run_cache_contract(
        differential_cli_runner,
        xdebug_root,
        artifact_root,
        tmp_path,
        xverif_fixture,
    )
