from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys

from xcov.eda import resolve_verdi_home


def test_real_pynpi_exclusion_matrix_union_strict_and_reopen(
    xverif_fixture,
    tmp_path,
):
    resources = xverif_fixture("xcov.exclusion")
    vdb = resources / "exclusion.vdb"
    worker = Path(__file__).with_name("real_exclusion_worker.py")
    env = {
        **os.environ,
        "XVERIF_XCOV_EXPORT_ROOTS": str(tmp_path),
        "XVERIF_XCOV_VERDI_HOME": os.path.relpath(resolve_verdi_home(), tmp_path),
        "PYTHONPATH": str(Path(__file__).resolve().parents[1]),
    }

    def run(*args: str) -> dict:
        proc = subprocess.run(
            [sys.executable, str(worker), *args],
            text=True,
            capture_output=True,
            check=False,
            env=env,
            cwd=tmp_path,
        )
        assert proc.returncode == 0, proc.stdout + proc.stderr
        lines = [line for line in proc.stdout.splitlines() if line.startswith("{")]
        assert lines, proc.stdout + proc.stderr
        return json.loads(lines[-1])

    default = run("default", str(vdb), str(tmp_path))
    assert all(
        statuses == ["changed", "already_in_state", "changed"]
        for statuses in default["matrix"].values()
    )

    for filename, expected in (("persisted.el", "union"), ("edited.el", "edited"), ("current.el", "edited")):
        reopened = run("reopen", str(vdb), str(tmp_path / filename))
        assert reopened["before"] == []
        assert reopened["after"] == default[expected], filename

    reads = run("load-first", str(vdb), str(tmp_path / "assert.el"))
    assert reads["first"] == reads["second"] == default["assertion"]

    strict = run("strict", str(vdb))
    assert strict == {"covered": "failed", "uncovered": "changed"}
