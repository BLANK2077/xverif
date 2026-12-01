"""Capability-parity checks for the C++/UCAPI backend.

These tests are intentionally outcome-oriented: they assert the capability
contracts that the Python reference exposes, not byte-identical artifacts.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[2]
CPP_BINARY = ROOT / "xcov" / "bin" / "xcov"


def _env(backend: str = "ucapi") -> dict:
    env = os.environ.copy()
    env["XVERIF_HOME"] = str(ROOT)
    env["XVERIF_XCOV_BACKEND"] = backend
    env["XVERIF_XCOV_LOG_DIR"] = os.environ.get("XVERIF_XCOV_LOG_DIR", "")
    return env


class Loop:
    def __init__(self, vdb: Path):
        self.proc = subprocess.Popen(
            [str(CPP_BINARY), "--stdio-loop"], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            env=_env(), bufsize=1,
        )
        ready = self.proc.stdout.readline()
        assert ready.strip(), "stdio-loop did not emit a ready frame"
        opened = self.call("session.open", {"name": "cap"},
                           target={"vdb": str(vdb)})
        assert opened["ok"], opened

    def call(self, action: str, args=None, target=None):
        request = {
            "api_version": "xcov.v1", "request_id": "r",
            "action": action,
            "target": target or {"session_id": "cap"},
            "args": args or {},
        }
        self.proc.stdin.write(json.dumps(request) + "\n")
        self.proc.stdin.flush()
        line = self.proc.stdout.readline()
        assert line.strip(), "stdio-loop closed without a response"
        return json.loads(line)["json"]

    def close(self):
        try:
            self.call("session.close", {"confirm_discard_reasons": True})
        finally:
            self.proc.stdin.close()
            self.proc.wait(timeout=10)


@pytest.fixture()
def loop(xverif_fixture, tmp_path):
    if not CPP_BINARY.is_file():
        pytest.skip(f"C++ binary not built: {CPP_BINARY}")
    resources = xverif_fixture("xcov.comprehensive")
    database = resources / "comprehensive.vdb"
    if not database.is_dir():
        pytest.skip(f"fixture VDB missing: {database}")
    previous = os.environ.get("XVERIF_XCOV_EXPORT_ROOTS")
    os.environ["XVERIF_XCOV_EXPORT_ROOTS"] = str(tmp_path)
    instance = Loop(database)
    try:
        yield instance
    finally:
        instance.close()
        if previous is None:
            os.environ.pop("XVERIF_XCOV_EXPORT_ROOTS", None)
        else:
            os.environ["XVERIF_XCOV_EXPORT_ROOTS"] = previous


def test_functional_levels(loop):
    rows = loop.call("functional_coverage.summary", {
        "group_by": "coverpoint", "limits": {"max_items": 20},
    })
    assert rows["ok"], rows
    by_name = {row["coverpoint"]: row for row in rows["data"]["items"]}
    assert by_name["cp_data"]["covered"] == 2
    assert by_name["cp_data"]["coverable"] == 3
    cross = loop.call("functional_coverage.summary", {
        "group_by": "cross", "limits": {"max_items": 20},
    })
    assert cross["ok"], cross
    assert cross["data"]["items"] == [{
        "cross": "cr_result", "covered": 2, "coverable": 6,
        "missing": 4, "coverage_pct": 33.3333,
    }]


def test_code_export_gap_id_and_raw(loop, tmp_path):
    out = tmp_path / "code"
    response = loop.call("export.code_coverage", {
        "scopes": ["top.u_core0"], "metrics": ["toggle"],
        "output": {"path": str(out), "allow_absolute_path": True},
    })
    assert response["ok"], response
    assert (out / "raw" / "modinfo.urg.txt").is_file()
    artifact = next(out.rglob("toggle.json"))
    payload = json.loads(artifact.read_text())
    assert payload["gaps"][0]["gap_id"] == "T0001"


def test_exports_round_trip(loop, tmp_path):
    out = tmp_path / "exports"
    exported = loop.call("export.code_coverage", {
        "scopes": ["top.u_core0"], "metrics": ["toggle"],
        "output": {"path": str(out), "allow_absolute_path": True},
    })
    assert exported["ok"], exported
    artifact = next(out.rglob("toggle.json"))
    gap = json.loads(artifact.read_text())["gaps"][0]
    response = loop.call("exclude.add", {"exports": [{
        "path": str(artifact),
        "items": [{"gap_id": gap["gap_id"], "reason": "cap"}],
    }]})
    assert response["ok"], response
    assert response["data"]["items"][0]["status"] == "changed"


def test_coverpoint_el_round_trip(loop, tmp_path):
    response = loop.call("exclude.functional.add", {"items": [{
        "target_kind": "coverpoint", "scope": "top",
        "covergroup": "top::top_cg", "item": "cp_data", "reason": "cap",
    }]})
    assert response["ok"], response
    path = tmp_path / "cp.el"
    exported = loop.call("export.exclude", {
        "output": {"path": str(path), "allow_absolute_path": True},
    })
    assert exported["ok"], exported
    text = path.read_text()
    assert "coveritem \"cp_data\"" in text
    loop.call("exclude.unload_all", {"confirm": True})
    loaded = loop.call("exclude.load", {
        "paths": [str(path)], "allow_absolute_path": True,
    })
    assert loaded["ok"], loaded


def test_path_policy_rejects_outside_roots(loop):
    response = loop.call("export.code_coverage", {
        "scopes": ["top.u_core0"], "metrics": ["line"],
        "output": {"path": "/var/tmp/xcov-cap-outside",
                   "allow_absolute_path": True},
    })
    assert not response["ok"], response
    assert response["error"]["code"] == "OUTPUT_PATH_UNSAFE"
