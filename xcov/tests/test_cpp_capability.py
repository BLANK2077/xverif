"""Capability-parity checks for the C++/UCAPI backend.

These tests are intentionally outcome-oriented: they assert the capability
contracts that the Python reference exposes, not byte-identical artifacts.
"""
from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import time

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
    def __init__(self, vdb: Path, policy: str = "default"):
        self.proc = subprocess.Popen(
            [str(CPP_BINARY), "--stdio-loop"], stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            env=_env(), bufsize=1,
        )
        ready = self.proc.stdout.readline()
        assert ready.strip(), "stdio-loop did not emit a ready frame"
        opened = self.call("session.open",
                           {"name": "cap", "exclusion_policy": policy},
                           target={"vdb": str(vdb)})
        assert opened["ok"], opened

    def call_frame(self, action: str, args=None, target=None):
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
        return json.loads(line)

    def call(self, action: str, args=None, target=None):
        return self.call_frame(action, args=args, target=target)["json"]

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




def _run_backend(backend, vdb, requests, roots):
    env = _env(backend)
    env["XVERIF_XCOV_EXPORT_ROOTS"] = str(roots)
    process = subprocess.run(
        [str(ROOT / "tools" / "xcov"), "--stdio-loop"],
        input="\n".join(json.dumps(item) for item in requests) + "\n",
        capture_output=True, text=True, env=env, cwd=str(ROOT),
    )
    rows = [json.loads(line)["json"] for line in process.stdout.splitlines()
            if line.strip() and json.loads(line).get("type") != "ready"]
    return rows


def test_toggle_exports_cross_backend(loop, tmp_path, xverif_fixture):
    vdb = xverif_fixture("xcov.comprehensive") / "comprehensive.vdb"
    cpp_dir = tmp_path / "cpp-toggle"
    exported = loop.call("export.code_coverage", {
        "scopes": ["top.u_core0"], "metrics": ["toggle"],
        "output": {"path": str(cpp_dir), "allow_absolute_path": True},
    })
    assert exported["ok"], exported
    cpp_artifact = next(cpp_dir.rglob("toggle.json"))
    gap = json.loads(cpp_artifact.read_text())["gaps"][0]
    python_root = tmp_path
    responses = _run_backend("urg", vdb, [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "py"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "exclude.add", "target": {"session_id": "py"},
         "args": {"exports": [{"path": str(cpp_artifact), "items": [
             {"gap_id": gap["gap_id"], "reason": "cross"}]}]}},
    ], python_root)
    assert responses[-1]["ok"], responses[-1]

    py_dir = tmp_path / "py-toggle"
    responses = _run_backend("urg", vdb, [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "py2"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "export.code_coverage", "target": {"session_id": "py2"},
         "args": {"scopes": ["top.u_core0"], "metrics": ["toggle"],
                  "output": {"path": str(py_dir),
                             "allow_absolute_path": True}}},
        {"api_version": "xcov.v1", "request_id": "2",
         "action": "session.close", "target": {"session_id": "py2"},
         "args": {"confirm_discard_reasons": True}},
    ], python_root)
    assert responses[1]["ok"], responses[1]
    py_artifact = next(py_dir.rglob("toggle.json"))
    py_gap = json.loads(py_artifact.read_text())["gaps"][0]
    cpp_response = loop.call("exclude.add", {"exports": [{
        "path": str(py_artifact),
        "items": [{"gap_id": py_gap["gap_id"], "reason": "cross"}],
    }]})
    assert cpp_response["ok"], cpp_response
    assert cpp_response["data"]["items"][0]["status"] == "changed"


def test_path_policy_rejects_outside_roots(loop):
    response = loop.call("export.code_coverage", {
        "scopes": ["top.u_core0"], "metrics": ["line"],
        "output": {"path": "/var/tmp/xcov-cap-outside",
                   "allow_absolute_path": True},
    })
    assert not response["ok"], response
    assert response["error"]["code"] == "OUTPUT_PATH_UNSAFE"


def test_functional_exports_cross_backend(loop, tmp_path, xverif_fixture):
    vdb = xverif_fixture("xcov.comprehensive") / "comprehensive.vdb"
    cpp_dir = tmp_path / "cpp-functional"
    exported = loop.call("export.functional_coverage", {
        "output": {"path": str(cpp_dir), "allow_absolute_path": True},
    })
    assert exported["ok"], exported
    cpp_artifact = cpp_dir / "functional.json"
    cpp_gap = json.loads(cpp_artifact.read_text())["gaps"][0]
    responses = _run_backend("urg", vdb, [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "pyf"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "exclude.add", "target": {"session_id": "pyf"},
         "args": {"exports": [{"path": str(cpp_artifact), "items": [
             {"gap_id": cpp_gap["gap_id"], "reason": "fn"}]}]}},
    ], tmp_path)
    assert responses[-1]["ok"], responses[-1]

    py_dir = tmp_path / "py-functional"
    responses = _run_backend("urg", vdb, [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "pyf2"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "export.functional_coverage", "target": {"session_id": "pyf2"},
         "args": {"output": {"path": str(py_dir),
                             "allow_absolute_path": True}}},
    ], tmp_path)
    assert responses[1]["ok"], responses[1]
    py_artifact = py_dir / "functional.json"
    py_gap = json.loads(py_artifact.read_text())["gaps"][0]
    cpp_response = loop.call("exclude.add", {"exports": [{
        "path": str(py_artifact),
        "items": [{"gap_id": py_gap["gap_id"], "reason": "fn"}],
    }]})
    assert cpp_response["ok"], cpp_response
    assert cpp_response["data"]["items"][0]["status"] == "changed"


def test_line_branch_gap_counts(xverif_fixture, tmp_path, monkeypatch):
    resources = xverif_fixture("xcov.exclusion")
    database = resources / "exclusion.vdb"
    if not database.is_dir():
        pytest.skip(f"fixture VDB missing: {database}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    instance = Loop(database)
    try:
        out = tmp_path / "gaps"
        response = instance.call("export.code_coverage", {
            "scopes": ["top"], "metrics": ["line", "branch"],
            "output": {"path": str(out), "allow_absolute_path": True},
        })
        assert response["ok"], response
        for metric in ("line", "branch"):
            artifact = next(out.rglob(f"{metric}.json"))
            payload = json.loads(artifact.read_text())
            assert payload["gap_count"] == payload["coverage"]["missing"]
    finally:
        instance.close()


def test_assert_exports_cross_backend(xverif_fixture, tmp_path, monkeypatch):
    resources = xverif_fixture("xcov.exclusion")
    vdb = resources / "exclusion.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        cpp_dir = tmp_path / "cpp-assert"
        assert loop.call("export.assert", {
            "output": {"path": str(cpp_dir), "allow_absolute_path": True},
        })["ok"]
        cpp_artifact = cpp_dir / "assert.json"
        cpp_gap = json.loads(cpp_artifact.read_text())["gaps"][0]
        responses = _run_backend("urg", vdb, [
            {"api_version": "xcov.v1", "request_id": "0",
             "action": "session.open", "target": {"vdb": str(vdb)},
             "args": {"name": "pya"}},
            {"api_version": "xcov.v1", "request_id": "1",
             "action": "exclude.add", "target": {"session_id": "pya"},
             "args": {"exports": [{"path": str(cpp_artifact), "items": [
                 {"gap_id": cpp_gap["gap_id"], "reason": "as"}]}]}},
        ], tmp_path)
        assert responses[-1]["ok"], responses[-1]

        py_dir = tmp_path / "py-assert"
        responses = _run_backend("urg", vdb, [
            {"api_version": "xcov.v1", "request_id": "0",
             "action": "session.open", "target": {"vdb": str(vdb)},
             "args": {"name": "pya2"}},
            {"api_version": "xcov.v1", "request_id": "1",
             "action": "export.assert", "target": {"session_id": "pya2"},
             "args": {"output": {"path": str(py_dir),
                                 "allow_absolute_path": True}}},
        ], tmp_path)
        assert responses[1]["ok"], responses[1]
        py_artifact = py_dir / "assert.json"
        py_gap = json.loads(py_artifact.read_text())["gaps"][0]
        cpp_response = loop.call("exclude.add", {"exports": [{
            "path": str(py_artifact),
            "items": [{"gap_id": py_gap["gap_id"], "reason": "as"}],
        }]})
        assert cpp_response["ok"], cpp_response
        assert cpp_response["data"]["items"][0]["status"] == "changed"
    finally:
        loop.close()


def test_strict_covered_scope_rejected(xverif_fixture, tmp_path, monkeypatch):
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    cpp = Loop(vdb, policy="strict")
    try:
        response = cpp.call("exclude.instance.add", {"items": [{
            "scope": "top.u_core0", "reason": "strict"}]})
        assert not response["ok"], response
        assert response["error"]["code"] == "EXCLUSION_APPLY_FAILED"
    finally:
        cpp.close()
    responses = _run_backend("urg", vdb, [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "pys", "exclusion_policy": "strict"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "exclude.instance.add", "target": {"session_id": "pys"},
         "args": {"items": [{"scope": "top.u_core0", "reason": "strict"}]}},
    ], tmp_path)
    assert not responses[-1]["ok"], responses[-1]
    assert responses[-1]["error"]["code"] == "EXCLUSION_APPLY_FAILED"


def test_csv_code_cross_backend(loop, tmp_path, xverif_fixture):
    vdb = xverif_fixture("xcov.comprehensive") / "comprehensive.vdb"
    code_dir = tmp_path / "csv-cpp-code"
    exported = loop.call("export.code_coverage", {
        "scopes": ["top.u_core0"], "metrics": ["toggle"],
        "output": {"path": str(code_dir), "allow_absolute_path": True},
    })
    assert exported["ok"], exported
    artifact = next(code_dir.rglob("toggle.json"))
    gap = json.loads(artifact.read_text())["gaps"][0]
    assert loop.call("exclude.add", {"coverage_refs": [{
        "coverage_ref": gap["coverage_ref"], "reason": "csv",
    }]})["ok"]
    cpp_csv = tmp_path / "csv-cpp"
    assert loop.call("exclude.csv.export", {
        "directory": str(cpp_csv), "allow_absolute_path": True,
    })["ok"]
    responses = _run_backend("urg", vdb, [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "pycsv"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "exclude.csv.apply", "target": {"session_id": "pycsv"},
         "args": {"directory": str(cpp_csv)}},
    ], tmp_path)
    assert responses[-1]["ok"], responses[-1]

    py_csv = tmp_path / "csv-py"
    responses = _run_backend("urg", vdb, [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "pycsv2"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "exclude.add", "target": {"session_id": "pycsv2"},
         "args": {"exports": [{"path": str(artifact), "items": [
             {"gap_id": gap["gap_id"], "reason": "csv"}]}]}},
        {"api_version": "xcov.v1", "request_id": "2",
         "action": "exclude.csv.export", "target": {"session_id": "pycsv2"},
         "args": {"directory": str(py_csv),
                  "allow_absolute_path": True}},
    ], tmp_path)
    assert responses[2]["ok"], responses[2]
    assert loop.call("exclude.unload_all", {"confirm": True})["ok"]
    before = {row["metric"]: row["coverable"]
              for row in loop.call("metrics.list")["data"]["items"]}
    applied = loop.call("exclude.csv.apply", {"directory": str(py_csv)})
    assert applied["ok"], applied
    after = {row["metric"]: row["coverable"]
             for row in loop.call("metrics.list")["data"]["items"]}
    assert after["toggle"] < before["toggle"]


def test_container_csv_cross_backend(loop, tmp_path, xverif_fixture):
    vdb = xverif_fixture("xcov.comprehensive") / "comprehensive.vdb"
    cpp_csv = tmp_path / "container-cpp"
    assert loop.call("exclude.instance.add", {"items": [{
        "scope": "top.u_core0", "reason": "container"}]})["ok"]
    assert loop.call("exclude.csv.export", {
        "directory": str(cpp_csv), "allow_absolute_path": True,
    })["ok"]
    responses = _run_backend("urg", vdb, [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "pyc"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "exclude.csv.apply", "target": {"session_id": "pyc"},
         "args": {"directory": str(cpp_csv)}},
    ], tmp_path)
    assert responses[-1]["ok"], responses[-1]

    py_csv = tmp_path / "container-py"
    responses = _run_backend("urg", vdb, [
        {"api_version": "xcov.v1", "request_id": "0",
         "action": "session.open", "target": {"vdb": str(vdb)},
         "args": {"name": "pyc2"}},
        {"api_version": "xcov.v1", "request_id": "1",
         "action": "exclude.instance.add", "target": {"session_id": "pyc2"},
         "args": {"items": [{"scope": "top.u_core0", "reason": "container"}]}},
        {"api_version": "xcov.v1", "request_id": "2",
         "action": "exclude.csv.export", "target": {"session_id": "pyc2"},
         "args": {"directory": str(py_csv),
                  "allow_absolute_path": True}},
    ], tmp_path)
    assert responses[2]["ok"], responses[2]
    assert loop.call("exclude.unload_all", {"confirm": True})["ok"]
    applied = loop.call("exclude.csv.apply", {"directory": str(py_csv)})
    assert applied["ok"], applied


def test_zero_weight_summary_matches_urg(xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.zero_coverable") / "zero_coverable.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        metrics = loop.call("metrics.list")
        assert metrics["ok"], metrics
        assert "functional" not in {
            row["metric"] for row in metrics["data"]["items"]
        }
        groups = loop.call("functional_coverage.summary", {
            "group_by": "covergroup", "limits": {"max_items": 10},
        })
        assert groups["ok"], groups
        assert groups["data"]["items"]
        assert all(row["covered"] == 0 and row["coverable"] == 0 and
                   row["coverage_pct"] is None
                   for row in groups["data"]["items"])
        coverpoints = loop.call("functional_coverage.summary", {
            "group_by": "coverpoint", "limits": {"max_items": 10},
        })
        assert coverpoints["ok"], coverpoints
        assert coverpoints["data"]["items"] == []
        scope = loop.call("scope.summary", {"scope": "route_matrix"})
        assert scope["ok"], scope
        assert "functional_pct" not in scope["data"]["items"][0]
    finally:
        loop.close()


def test_functional_scope_attribution_edge(xverif_fixture, tmp_path,
                                           monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_edge_layouts") / "edge_cases.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        metrics = loop.call("metrics.list")
        assert metrics["ok"], metrics
        assert "functional" not in {
            row["metric"] for row in metrics["data"]["items"]
        }
        scope = loop.call("scope.summary", {"scope": "route_matrix"})
        assert scope["ok"], scope
        assert "functional_pct" not in scope["data"]["items"][0]
    finally:
        loop.close()


def test_functional_coverpoint_exclusion_changes_metrics(
        xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_complex") / "complex.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        def traffic():
            response = loop.call("functional_coverage.summary", {
                "group_by": "covergroup", "limits": {"max_items": 100},
            })
            assert response["ok"], response
            return next(row for row in response["data"]["items"]
                        if row["covergroup"] == "top::traffic_cg")

        before = traffic()
        added = loop.call("exclude.functional.add", {"items": [{
            "target_kind": "coverpoint", "scope": "top",
            "covergroup": "top::traffic_cg", "item": "cp_a_data",
            "reason": "cap",
        }]})
        assert added["ok"], added
        after = traffic()
        assert (after["covered"], after["coverable"]) != \
            (before["covered"], before["coverable"])
    finally:
        loop.close()


def test_fsm_gap_includes_state(xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_edge_layouts") / "edge_cases.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        out = tmp_path / "fsm"
        response = loop.call("export.code_coverage", {
            "scopes": ["route_matrix.u_only.g_lane[0].u_leaf"],
            "metrics": ["fsm"],
            "output": {"path": str(out), "allow_absolute_path": True},
        })
        assert response["ok"], response
        payload = json.loads(next(out.rglob("fsm.json")).read_text())
        assert payload["gap_count"] == 5
        assert any(gap["name"] == "ERROR" for gap in payload["gaps"])
    finally:
        loop.close()


def test_functional_scope_multi_instance_totals(xverif_fixture, tmp_path,
                                                monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_complex") / "complex.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        metrics = loop.call("metrics.list")
        assert metrics["ok"], metrics
        functional = next(row for row in metrics["data"]["items"]
                          if row["metric"] == "functional")
        assert (functional["covered"], functional["coverable"]) == (56, 84)
        groups = loop.call("functional_coverage.summary", {
            "group_by": "covergroup", "limits": {"max_items": 100},
        })
        assert groups["ok"], groups
        by_name = {row["covergroup"]: row for row in groups["data"]["items"]}
        assert (by_name["top::traffic_cg"]["covered"],
                by_name["top::traffic_cg"]["coverable"]) == (15, 19)
        assert (by_name["top::response_cg"]["covered"],
                by_name["top::response_cg"]["coverable"]) == (13, 23)
    finally:
        loop.close()


def test_toggle_gap_grouped_by_signal(xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_edge_layouts") / "edge_cases.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        out = tmp_path / "toggle"
        response = loop.call("export.code_coverage", {
            "scopes": ["route_matrix.u_only.g_lane[0].u_leaf"],
            "metrics": ["toggle"],
            "output": {"path": str(out), "allow_absolute_path": True},
        })
        assert response["ok"], response
        payload = json.loads(next(out.rglob("toggle.json")).read_text())
        assert payload["gap_count"] == 6
        by_object = {gap["object"]: gap for gap in payload["gaps"]}
        assert "data_i[3]" in by_object
        assert by_object["data_i[3]"]["missing_edges"] == ["1->0"]
    finally:
        loop.close()


def test_line_groups_use_block_context(xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_edge_layouts") / "edge_cases.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        out = tmp_path / "line"
        response = loop.call("export.code_coverage", {
            "scopes": ["route_matrix.u_only.g_lane[0].u_leaf"],
            "metrics": ["line"],
            "output": {"path": str(out), "allow_absolute_path": True},
        })
        assert response["ok"], response
        payload = json.loads(next(out.rglob("line.json")).read_text())
        assert payload["line_group_count"] == 1
        group = payload["line_groups"][0]
        assert group["context"]["covered"] == 10
        assert group["context"]["coverable"] == 14
        assert len(group["uncovered"]) == 4
        assert group["context"]["kind"] == "always"
        assert all(gap["statement"].strip() for gap in group["uncovered"])
    finally:
        loop.close()


def test_functional_cross_gap_identity(xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.large_summary") / "large_summary.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        out = tmp_path / "functional-gap"
        response = loop.call("export.functional_coverage", {
            "scope": "top.u_leaf_0000",
            "output": {"path": str(out), "allow_absolute_path": True},
        })
        assert response["ok"], response
        payload = json.loads((out / "functional.json").read_text())
        assert payload["gap_count"] == 2
        labels = {gap["bin"] for gap in payload["gaps"]}
        assert any("modes_1" in label and "active_LOAD" in label
                   for label in labels)
        assert any("modes_2" in label and "active_EXECUTE" in label
                   for label in labels)
    finally:
        loop.close()


def test_condition_groups_follow_native_expression_tree(
        xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_edge_layouts") / "edge_cases.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        out = tmp_path / "condition"
        response = loop.call("export.code_coverage", {
            "scopes": ["route_matrix.u_only.g_lane[0].u_leaf"],
            "metrics": ["condition"],
            "output": {"path": str(out), "allow_absolute_path": True},
        })
        assert response["ok"], response
        payload = json.loads(next(out.rglob("condition.json")).read_text())
        assert payload["condition_group_count"] == 17
        assert payload["gap_count"] == 23
        assert payload["unattributed_gap_count"] == 0
        assert all(group["terms"] for group in payload["condition_groups"])
    finally:
        loop.close()


def test_functional_pct_uses_count_ratio(xverif_fixture, tmp_path):
    vdb = xverif_fixture("xcov.modinfo_complex") / "complex.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    scopes = [
        "top",
        "top.u_cluster_a.g_wrapper_level.u_fabric.g_lane[0].g_even.u_worker",
    ]
    requests = [{
        "api_version": "xcov.v1", "request_id": "open",
        "action": "session.open", "target": {"vdb": str(vdb)},
        "args": {"name": "cap"},
    }] + [{
        "api_version": "xcov.v1", "request_id": f"s{i}",
        "action": "scope.summary", "target": {"session_id": "cap"},
        "args": {"scope": scope},
    } for i, scope in enumerate(scopes)]
    by_backend = {}
    for backend in ("urg", "ucapi"):
        responses = _run_backend(backend, vdb, requests, tmp_path)
        by_backend[backend] = [
            r["data"]["items"][0] for r in responses[1:]
        ]
    expected_pcts = [66.6667, 30.303]
    for index, backend in enumerate(("urg", "ucapi")):
        assert by_backend[backend][index]["functional_pct"] ==             expected_pcts[index]
    for py, cpp in zip(by_backend["urg"], by_backend["ucapi"]):
        assert py["functional_pct"] == cpp["functional_pct"]
        assert py["coverage_pct"] == cpp["coverage_pct"]


def test_strict_attempted_exclusion_is_not_exported(
        xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.exclusion") / "exclusion.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    default = Loop(vdb)
    try:
        added = default.call("exclude.instance.add", {"items": [{
            "scope": "top.u_dut", "reason": "strict-attempt",
        }]})
        assert added["ok"], added
        el = tmp_path / "covered.el"
        exported = default.call("export.exclude", {
            "output": {"path": str(el), "allow_absolute_path": True},
        })
        assert exported["ok"], exported
    finally:
        default.close()
    strict = Loop(vdb, policy="strict")
    try:
        loaded = strict.call("exclude.load", {
            "paths": [str(el)], "allow_absolute_path": True,
        })
        assert loaded["ok"], loaded
        rejected = strict.call("export.exclude", {
            "output": {"path": str(tmp_path / "blocked.el"),
                       "allow_absolute_path": True},
        })
        assert not rejected["ok"]
        assert rejected["error"]["code"] == "STRICT_ATTEMPTED_EXCLUSION"
        assert not (tmp_path / "blocked.el").exists()
    finally:
        strict.close()


def test_functional_multi_instance_group_counts(xverif_fixture, tmp_path,
                                                monkeypatch):
    vdb = xverif_fixture("xcov.functional_multi_instance") / \
        "functional_multi_instance.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        response = loop.call("functional_coverage.summary", {
            "group_by": "covergroup", "limits": {"max_items": 20},
        })
        assert response["ok"], response
        rows = {row["covergroup"]: row for row in response["data"]["items"]}
        same = rows["top::cg_same"]
        assert (same["covered"], same["coverable"]) == (3, 4)
        assert same["coverage_pct"] == 50.0
    finally:
        loop.close()


def test_large_top_functional_total_fallback(xverif_fixture, tmp_path,
                                             monkeypatch):
    vdb = xverif_fixture("xcov.large_summary") / "large_summary.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        metrics = loop.call("metrics.list")
        assert metrics["ok"], metrics
        functional = next(row for row in metrics["data"]["items"]
                          if row["metric"] == "functional")
        assert (functional["covered"], functional["coverable"]) == \
            (69000, 78000)
        scope = loop.call("scope.summary", {"scope": "top"})
        assert scope["ok"], scope
        assert scope["data"]["items"][0]["functional_pct"] == 88.4615
    finally:
        loop.close()


def test_cross_level_rows_reflect_exclusion(xverif_fixture, tmp_path,
                                            monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_complex") / "complex.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        before = loop.call("functional_coverage.summary", {
            "scope": "top", "group_by": "cross",
            "limits": {"max_items": 50},
        })
        assert before["ok"], before
        assert any(row["cross"] == "cross_a"
                   for row in before["data"]["items"])
        added = loop.call("exclude.functional.add", {"items": [{
            "target_kind": "cross", "scope": "top",
            "covergroup": "top::traffic_cg", "item": "cross_a",
            "reason": "cap",
        }]})
        assert added["ok"], added
        after = loop.call("functional_coverage.summary", {
            "scope": "top", "group_by": "cross",
            "limits": {"max_items": 50},
        })
        assert after["ok"], after
        assert not any(row["cross"] == "cross_a"
                       for row in after["data"]["items"])
    finally:
        loop.close()


def test_zero_weight_functional_gaps_are_empty(xverif_fixture, tmp_path,
                                               monkeypatch):
    vdb = xverif_fixture("xcov.zero_coverable") / "zero_coverable.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        out = tmp_path / "functional-zero"
        response = loop.call("export.functional_coverage", {
            "output": {"path": str(out), "allow_absolute_path": True},
        })
        assert response["ok"], response
        payload = json.loads((out / "functional.json").read_text())
        assert payload["gap_count"] == 0
    finally:
        loop.close()


def test_toggle_signal_ref_covers_all_edges(xverif_fixture, tmp_path,
                                            monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_edge_layouts") / "edge_cases.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        first = tmp_path / "toggle-ref-1"
        exported = loop.call("export.code_coverage", {
            "scopes": ["route_matrix.u_only.g_lane[0].u_leaf"],
            "metrics": ["toggle"],
            "output": {"path": str(first), "allow_absolute_path": True},
        })
        assert exported["ok"], exported
        payload = json.loads(next(first.rglob("toggle.json")).read_text())
        gap = next(gap for gap in payload["gaps"]
                   if len(gap.get("missing_edges", [])) > 1)
        added = loop.call("exclude.add", {"coverage_refs": [{
            "coverage_ref": gap["coverage_ref"], "reason": "all edges",
        }]})
        assert added["ok"], added
        second = tmp_path / "toggle-ref-2"
        exported = loop.call("export.code_coverage", {
            "scopes": ["route_matrix.u_only.g_lane[0].u_leaf"],
            "metrics": ["toggle"],
            "output": {"path": str(second), "allow_absolute_path": True},
        })
        assert exported["ok"], exported
        after = json.loads(next(second.rglob("toggle.json")).read_text())
        assert not any(item["object"] == gap["object"]
                       for item in after["gaps"])
    finally:
        loop.close()


def test_condition_gap_refs_are_unique(xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_edge_layouts") / "edge_cases.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        out = tmp_path / "condition-refs"
        response = loop.call("export.code_coverage", {
            "scopes": ["route_matrix.u_only.g_lane[0].u_leaf"],
            "metrics": ["condition"],
            "output": {"path": str(out), "allow_absolute_path": True},
        })
        assert response["ok"], response
        payload = json.loads(next(out.rglob("condition.json")).read_text())
        gaps = payload.get("gaps") or [
            u for g in payload.get("condition_groups", []) for u in g.get("uncovered", [])
        ]
        refs = [gap["coverage_ref"] for gap in gaps if gap.get("coverage_ref")]
        assert len(refs) == len(set(refs))
    finally:
        loop.close()


def test_strict_functional_covered_target_rejected(xverif_fixture,
                                                   tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.modinfo_complex") / "complex.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb, policy="strict")
    try:
        before = loop.call("metrics.list")
        assert before["ok"], before
        rejected = loop.call("exclude.functional.add", {"items": [{
            "target_kind": "coverpoint", "scope": "top",
            "covergroup": "top::traffic_cg", "item": "cp_a_data",
            "reason": "strict",
        }]})
        assert not rejected["ok"], rejected
        assert rejected["error"]["code"] == "EXCLUSION_APPLY_FAILED"
        assert rejected["error"].get("detail.strict_covered_target") is True
        after = loop.call("metrics.list")
        assert [(row["metric"], row["covered"], row["coverable"])
                for row in after["data"]["items"]] == \
            [(row["metric"], row["covered"], row["coverable"])
             for row in before["data"]["items"]]
    finally:
        loop.close()


def test_external_loaded_el_code_csv_replays_from_source_path(
        xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.comprehensive") / "comprehensive.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    el = tmp_path / "external.el"
    el.write_text(
        'CHECKSUM: "1 1"\n'
        'INSTANCE: top\n'
        'ANNOTATION: "external"\n'
        'Block 1 "0" "external statement"\n',
        encoding="utf-8",
    )
    loop = Loop(vdb)
    try:
        loaded = loop.call("exclude.load", {
            "paths": [str(el)], "allow_absolute_path": True,
        })
        assert loaded["ok"], loaded
        csv_dir = tmp_path / "external-csv"
        exported = loop.call("exclude.csv.export", {
            "directory": str(csv_dir), "allow_absolute_path": True,
        })
        assert exported["ok"], exported
        applied = loop.call("exclude.csv.apply", {
            "directory": str(csv_dir),
        })
        assert applied["ok"], applied
        assert "source_file=" + str(el) in (
            csv_dir / "code_exclusions.csv").read_text()
        # Without the source EL the locator is not resolvable.
        el.unlink()
        fresh = Loop(vdb)
        try:
            missing = fresh.call("exclude.csv.apply", {
                "directory": str(csv_dir),
            })
            assert not missing["ok"], missing
            assert missing["error"]["code"] == "EXCLUSION_RESOLVE_FAILED"
        finally:
            fresh.close()
    finally:
        loop.close()


def test_strict_policy_uncovered_and_mixed_scopes(
        xverif_fixture, tmp_path, monkeypatch):
    vdb = xverif_fixture("xcov.strict_policy") / "strict_policy.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb, policy="strict")
    try:
        uncovered = loop.call("exclude.instance.add", {"items": [{
            "scope": "top.u_dead", "reason": "strict uncovered",
        }]})
        assert uncovered["ok"], uncovered
        assert uncovered["data"]["items"][0]["status"] == "changed"
        mixed = loop.call("exclude.instance.add", {"items": [{
            "scope": "top.u_mixed", "reason": "strict mixed",
        }]})
        assert not mixed["ok"], mixed
        assert mixed["error"]["code"] == "EXCLUSION_APPLY_FAILED"
        mixed_scope = loop.call("scope.summary", {"scope": "top.u_mixed"})
        assert mixed_scope["ok"], mixed_scope
        assert mixed_scope["data"]["items"][0]["coverage_pct"] == 51.3889
    finally:
        loop.close()


def test_stdio_loop_echoes_request_id_on_schema_rejection() -> None:
    """A schema rejection is a normal result: echo the request id and keep serving.

    The MCP stdio-loop transport matches responses by ``request_id``. Before
    this contract was enforced the C++ loop validated the request before
    reading the id, so every rejected request answered with ``req-unknown`` and
    the transport waited until its timeout.
    """
    proc = subprocess.Popen(
        [str(CPP_BINARY), "--stdio-loop"], stdin=subprocess.PIPE,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        env=_env(), bufsize=1,
    )
    try:
        assert proc.stdout.readline().strip(), "stdio-loop did not emit a ready frame"
        for request_id in ("req-schema-a", "req-schema-b"):
            request = {
                "api_version": "xcov.v1",
                "request_id": request_id,
                "action": "exclude.remove",
                "target": {"session_id": "unused"},
                "args": {"selectors": []},
            }
            proc.stdin.write(json.dumps(request) + "\n")
            proc.stdin.flush()
            envelope = json.loads(proc.stdout.readline())
            assert envelope["request_id"] == request_id, envelope
            payload = envelope["json"]
            assert payload["ok"] is False, payload
            assert payload["error"]["code"] == "SCHEMA_INVALID", payload
            assert payload["request_id"] == request_id, payload
    finally:
        proc.stdin.close()
        proc.wait(timeout=10)


def test_export_code_coverage_emits_zero_ucapi_errors(
        xverif_fixture, tmp_path, monkeypatch):
    """Exporting all 5 code metrics must emit zero UCAPI-CVG / UCAPI-CIR errors."""
    vdb = xverif_fixture("xcov.modinfo_edge_layouts") / "edge_cases.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    monkeypatch.setenv("XVERIF_XCOV_TRACE_UCAPI_ERRORS", "1")
    out_dir = tmp_path / "trace-export"
    reqs = [
        {
            "api_version": "xcov.v1",
            "request_id": "open",
            "action": "session.open",
            "target": {"vdb": str(vdb)},
            "args": {"name": "cov0"},
        },
        {
            "api_version": "xcov.v1",
            "request_id": "exp",
            "action": "export.code_coverage",
            "target": {"session_id": "cov0"},
            "args": {
                "scopes": ["route_matrix.u_only.g_lane[0].u_leaf"],
                "metrics": ["line", "toggle", "branch", "condition", "fsm"],
                "output": {"path": str(out_dir), "allow_absolute_path": True},
            },
        },
        {
            "api_version": "xcov.v1",
            "request_id": "close",
            "action": "session.close",
            "target": {"session_id": "cov0"},
            "args": {},
        },
        {"api_version": "xcov.v1", "request_id": "quit", "action": "stdio.quit"},
    ]
    proc = subprocess.run(
        [str(CPP_BINARY), "--stdio-loop"],
        input="\n".join(json.dumps(r) for r in reqs) + "\n",
        capture_output=True, text=True, env=_env(), check=True,
    )
    assert proc.stderr.strip() == "", f"unexpected UCAPI errors:\n{proc.stderr}"
    for metric in ("line", "toggle", "branch", "condition", "fsm"):
        assert (out_dir / "instance-0001" / f"{metric}.json").is_file()


def test_toggle_single_edge_el_preserves_annotation(
        xverif_fixture, tmp_path, monkeypatch):
    """set_toggle_edge must persist ANNOTATION on the edge handle into native EL."""
    vdb = xverif_fixture("xcov.modinfo_edge_layouts") / "edge_cases.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    csv_dir = tmp_path / "toggle-csv"
    csv_dir.mkdir()
    reason = "single_edge_persistent_reason_2026"
    (csv_dir / "code_exclusions.csv").write_text(
        "# schema_version=xcov-code-exclusions.v1\n"
        "# coverage_kind=code\n"
        "scope,metric,line,object,bin,reason\n"
        f"route_matrix.u_only.g_lane[0].u_leaf,toggle,,rst_n[0],1->0,{reason}\n",
        encoding="utf-8",
    )
    (csv_dir / "functional_exclusions.csv").write_text(
        "# schema_version=xcov-functional-exclusions.v1\n"
        "# coverage_kind=functional\n"
        "scope,line,covergroup,coverpoint,cross,bin,reason\n",
        encoding="utf-8",
    )
    (csv_dir / "assertion_exclusions.csv").write_text(
        "# schema_version=xcov-assertion-exclusions.v1\n"
        "# coverage_kind=assertion\n"
        "scope,line,assertion,assertion_kind,reason\n",
        encoding="utf-8",
    )
    loop = Loop(vdb)
    try:
        applied = loop.call("exclude.csv.apply", {"directory": str(csv_dir)})
        assert applied["ok"], applied
        el_path = tmp_path / "toggle-edge.el"
        exported = loop.call("export.exclude", {
            "output": {"path": str(el_path), "allow_absolute_path": True},
        })
        assert exported["ok"], exported
        el_text = el_path.read_text(encoding="utf-8")
        assert f'ANNOTATION: "{reason}"' in el_text, el_text
    finally:
        loop.close()


def test_ucapi_cross_auto_bin_export_exclude_remove_and_csv_roundtrip(
        xverif_fixture, tmp_path, monkeypatch):
    """UCAPI must exclude, remove, export, and re-apply cross auto bins across UCAPI and EL spellings."""
    vdb = xverif_fixture("xcov.exclusion") / "exclusion.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))

    loop = Loop(vdb)
    try:
        out = tmp_path / "func-export"
        exported = loop.call("export.functional_coverage", {
            "output": {"path": str(out), "allow_absolute_path": True},
        })
        assert exported["ok"], exported
        payload = json.loads((out / "functional.json").read_text(encoding="utf-8"))
        cp_gap = next(g for g in payload["gaps"] if g.get("coverpoint") == "sel_cp")
        cross_gap = next(g for g in payload["gaps"] if g.get("cross") == "sel_en_cross")

        # 1. Exclude cross auto bin directly from exported functional.json.
        add_cross = loop.call("exclude.add", {
            "exports": [{
                "path": str(out / "functional.json"),
                "items": [{"gap_id": cross_gap["gap_id"], "reason": "cross_auto_reason"}],
            }],
        })
        assert add_cross["ok"], add_cross
        assert add_cross["data"]["items"][0]["status"] == "changed", add_cross
        cross_ref = add_cross["data"]["items"][0]["coverage_ref"]

        el_path = tmp_path / "cross.el"
        assert loop.call("export.exclude", {
            "output": {"path": str(el_path), "allow_absolute_path": True},
        })["ok"]
        el_text = el_path.read_text(encoding="utf-8")
        assert 'coveritem "sel_en_cross"' in el_text, el_text
        assert 'ANNOTATION: "cross_auto_reason"' in el_text, el_text
        assert '{{"other"},{auto[0]-auto[1]}}' in el_text, el_text

        # 2. CSV export places the cross bin into functional_exclusions.csv with cross populated.
        csv_dir = tmp_path / "csv-out"
        csv_exp = loop.call("exclude.csv.export", {
            "directory": str(csv_dir), "allow_absolute_path": True,
        })
        assert csv_exp["ok"], csv_exp
        func_csv = (csv_dir / "functional_exclusions.csv").read_text(encoding="utf-8")
        assert "top,,top::behavior_cg,,sel_en_cross,[other] [auto[0] - auto[1]],cross_auto_reason" in func_csv, func_csv
        code_csv = (csv_dir / "code_exclusions.csv").read_text(encoding="utf-8")
        assert "sel_en_cross" not in code_csv, code_csv

        # 3. Remove via coverage_ref succeeds.
        removed = loop.call("exclude.remove", {"coverage_refs": [cross_ref]})
        assert removed["ok"], removed
        assert removed["data"]["items"][0]["status"] == "changed", removed

        # 4. Atomic batch excluding coverpoint bin + dependent cross auto bin
        # succeeds (cascaded cross bin reports already_in_state, not invalid).
        batch = loop.call("exclude.add", {
            "exports": [{
                "path": str(out / "functional.json"),
                "items": [
                    {"gap_id": cp_gap["gap_id"], "reason": "cp_reason"},
                    {"gap_id": cross_gap["gap_id"], "reason": "cross_reason"},
                ],
            }],
        })
        assert batch["ok"], batch
        statuses = [item["status"] for item in batch["data"]["items"]]
        assert statuses == ["changed", "already_in_state"], batch
    finally:
        loop.close()

    # 5. Fresh session applies EL brace-syntax cross auto bin from CSV and is idempotent.
    el_csv_dir = tmp_path / "el-csv"
    el_csv_dir.mkdir()
    (el_csv_dir / "code_exclusions.csv").write_text(
        "# schema_version=xcov-code-exclusions.v1\n"
        "# coverage_kind=code\n"
        "scope,metric,line,object,bin,reason\n",
        encoding="utf-8",
    )
    (el_csv_dir / "assertion_exclusions.csv").write_text(
        "# schema_version=xcov-assertion-exclusions.v1\n"
        "# coverage_kind=assertion\n"
        "scope,line,assertion,assertion_kind,reason\n",
        encoding="utf-8",
    )
    (el_csv_dir / "functional_exclusions.csv").write_text(
        "# schema_version=xcov-functional-exclusions.v1\n"
        "# coverage_kind=functional\n"
        "scope,line,covergroup,coverpoint,cross,bin,reason\n"
        'top,,top::behavior_cg,,sel_en_cross,"{{""other""},{auto[0]-auto[1]}}",el_brace_reason\n',
        encoding="utf-8",
    )
    loop2 = Loop(vdb)
    try:
        applied1 = loop2.call("exclude.csv.apply", {"directory": str(el_csv_dir)})
        assert applied1["ok"], applied1
        cross_after = loop2.call("functional_coverage.summary", {"group_by": "cross"})
        assert cross_after["ok"], cross_after
        row = cross_after["data"]["items"][0]
        assert row["cross"] == "sel_en_cross"
        assert row["covered"] == 4 and row["coverable"] == 4 and row["missing"] == 0, row
        # Idempotent second apply succeeds via functional_target_exists.
        applied2 = loop2.call("exclude.csv.apply", {"directory": str(el_csv_dir)})
        assert applied2["ok"], applied2
        assert applied1["data"]["items"][0]["coverage_ref"] is not None
        assert applied1["data"]["items"][0]["status"] == "changed"
        assert applied2["data"]["items"][0]["status"] == "already_in_state"
    finally:
        loop2.close()


def test_cpp_export_fresh_session_navigation_branch_fsm_toggle_and_xout(
    xverif_fixture, tmp_path, monkeypatch,
):
    """Covers P0-1 & Pillars 1-2 root-cause contracts on comprehensive.vdb."""
    vdb = xverif_fixture("xcov.comprehensive") / "comprehensive.vdb"
    if not vdb.is_dir():
        pytest.skip(f"fixture VDB missing: {vdb}")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    loop = Loop(vdb)
    try:
        # 1. Immediately export on a brand-new session BEFORE any summary query.
        out_dir = tmp_path / "fresh_code"
        exported = loop.call("export.code_coverage", {
            "scopes": [
                "top",
                "top.u_core0.g_pipe.u_proc.u_alu",
                "top.u_core0.g_pipe.u_proc.u_ctl",
            ],
            "metrics": ["line", "toggle", "branch", "condition", "fsm"],
            "output": {"path": str(out_dir), "allow_absolute_path": True},
        })
        assert exported["ok"], exported
        dirs = {row["scope"]: Path(row["directory"]) for row in exported["data"]["items"]}

        # P0-1: navigation.{json,xout} must hydrate selected and children metrics.
        nav = json.loads((dirs["top"] / "navigation.json").read_text())
        assert nav["selected"], nav
        assert "line" in nav["selected"] and nav["selected"]["line"]["coverable"] > 0
        assert nav["children"] and all(ch["metrics"] for ch in nav["children"]), nav

        # P1-B5: branch decision_path extracts nested components & RTL terms.
        alu_branch = json.loads((dirs["top.u_core0.g_pipe.u_proc.u_alu"] / "branch.json").read_text())
        assert alu_branch["schema"] == "xcov.code_coverage.branch.v2"
        dg0 = alu_branch["decision_groups"][0]
        assert [n["expression"] for n in dg0["decision_path"]] == ["(!rst_n)", "op"]
        assert [n["kind"] for n in dg0["decision_path"]] == ["if", "case"]
        assert all(t["expression"] != t["marker"] for t in dg0["terms"]), dg0["terms"]
        assert any("OR_OP:" in t["expression"] for t in dg0["terms"])

        # P1-B6: fsm distinguishes state vs transition bins and counts.
        ctl_fsm = json.loads((dirs["top.u_core0.g_pipe.u_proc.u_ctl"] / "fsm.json").read_text())
        assert ctl_fsm["schema"] == "xcov.code_coverage.fsm.v2"
        assert ctl_fsm["state_gap_count"] >= 1
        assert ctl_fsm["transition_gap_count"] >= 1
        assert any(g["object_kind"] == "state" and g["type"] == "npiCovStateBin" for g in ctl_fsm["gaps"])
        assert any(g["object_kind"] == "transition" and g["type"] == "npiCovTransBin" for g in ctl_fsm["gaps"])

        # P1-B7: toggle double-edge merges coverable=2, cleans name/full_name, marks port.
        alu_toggle = json.loads((dirs["top.u_core0.g_pipe.u_proc.u_alu"] / "toggle.json").read_text())
        assert alu_toggle["schema"] == "xcov.code_coverage.toggle.v2"
        double_edge = next(g for g in alu_toggle["gaps"] if len(g["missing_edges"]) == 2)
        assert double_edge["coverable"] == 2
        assert double_edge["object_kind"] == "port"
        assert " -> " not in double_edge["name"]
        assert " -> " not in double_edge["full_name"]

        # P1-B9: exclude.functional.add emits full container identity ref.
        func_add = loop.call("exclude.functional.add", {
            "items": [{
                "scope": "top",
                "target_kind": "coverpoint",
                "covergroup": "top::top_cg",
                "item": "cp_op",
                "reason": "test container ref",
            }],
        })
        assert func_add["ok"], func_add
        assert func_add["data"]["items"][0]["status"] == "changed", func_add
        assert func_add["data"]["items"][0]["coverage_ref"] == (
            "container:coverpoint:top:top::top_cg:cp_op"
        )

        # P1-B10: exclude.csv.compile reports per-EL record_count.
        csv_dir = tmp_path / "csv_compile"
        exp_csv = loop.call("exclude.csv.export", {
            "directory": str(csv_dir), "allow_absolute_path": True,
        })
        assert exp_csv["ok"], exp_csv
        el_dir = tmp_path / "el_compile"
        compiled = loop.call("exclude.csv.compile", {
            "directory": str(csv_dir),
            "output_directory": str(el_dir),
            "allow_absolute_path": True,
        })
        assert compiled["ok"], compiled
        published = {
            Path(row["path"]).name: row["record_count"]
            for row in compiled["data"]["items"]
            if row["status"] == "published"
        }
        assert published["container.el"] == 1 and published["code.el"] == 0, published

        # P1-B1 & P1-B2: C++ XOUT float precision and semantic column ordering.
        xout_frame = loop.call_frame("code_coverage.summary", {})
        xout_text = xout_frame["xout"]
        assert "000000000" not in xout_text and "999999999" not in xout_text
        header_line = next(
            ln.strip() for ln in xout_text.splitlines() if ln.strip().startswith("metric ")
        )
        assert header_line.split() == ["metric", "covered", "coverable", "missing", "coverage_pct"]

        # P1-B3 & P1-B4: OUTPUT_PATH_UNSAFE & SESSION_NOT_FOUND structured fields.
        unsafe = loop.call("export.code_coverage", {
            "scopes": ["top"],
            "output": {"path": "../unsafe_dir"},
        })
        assert not unsafe["ok"]
        assert unsafe["error"]["code"] == "OUTPUT_PATH_UNSAFE"
        assert unsafe["error"]["invalid_arg"] == "args.output.path"
        assert unsafe["error"]["next_actions"]

        # R2-P1-1: Single-line multi-branch arms decode distinct decision_values.
        ctl_branch = json.loads(
            (dirs["top.u_core0.g_pipe.u_proc.u_ctl"] / "branch.json").read_text()
        )
        ctl_branch_xout = (
            dirs["top.u_core0.g_pipe.u_proc.u_ctl"] / "branch.xout"
        ).read_text()
        ternary_dg = next(
            dg for dg in ctl_branch["decision_groups"]
            if any(n["kind"] == "ternary" for n in dg["decision_path"])
        )
        same_line_terms = [
            t for t in ternary_dg["terms"] if "valid_in ?" in t["expression"]
        ]
        assert len(same_line_terms) == 2, same_line_terms
        assert same_line_terms[0]["expression"] != same_line_terms[1]["expression"]
        assert {t["decision_values"][-1] for t in same_line_terms} == {"0", "1"}
        assert any("valid_in=" in u.get("branch_condition", "") for u in ternary_dg["uncovered"])
        assert "valid_in=" in ctl_branch_xout

        # R2-P1-3: functional.xout has canonical 6-column aligned table.
        func_dir = tmp_path / "func_out"
        func_exp = loop.call("export.functional_coverage", {
            "output": {"path": str(func_dir), "allow_absolute_path": True},
        })
        assert func_exp["ok"], func_exp
        func_xout = (func_dir / "functional.xout").read_text()
        func_hdr = next(
            ln.strip() for ln in func_xout.splitlines() if ln.strip().startswith("gap_id ")
        )
        assert func_hdr.split() == [
            "gap_id", "scope", "covergroup", "coverpoint", "cross", "bin",
        ]

        # R2-P1-2 & R2-P0-1: exclude.csv.apply returns canonical registered
        # toggle coverage_ref, survives exclude.instance.remove replay, and
        # round-trips cleanly through exclude.remove(coverage_ref).
        core0_dir = tmp_path / "core0_toggle"
        core0_exp = loop.call("export.code_coverage", {
            "scopes": ["top.u_core0"],
            "metrics": ["toggle"],
            "output": {"path": str(core0_dir), "allow_absolute_path": True},
        })
        assert core0_exp["ok"], core0_exp
        core0_tgl_path = Path(core0_exp["data"]["items"][0]["directory"]) / "toggle.json"
        core0_tgl = json.loads(core0_tgl_path.read_text())
        single_edge_gap = next(
            g for g in core0_tgl["gaps"] if len(g["missing_edges"]) == 1
        )
        canonical_ref = single_edge_gap["coverage_ref"]
        csv_tgl_dir = tmp_path / "csv_toggle_apply"
        csv_tgl_dir.mkdir()
        (csv_tgl_dir / "code_exclusions.csv").write_text(
            "# schema_version=xcov-code-exclusions.v1\n"
            "# coverage_kind=code\n"
            "scope,metric,line,object,bin,reason\n"
            f"top.u_core0,toggle,,{single_edge_gap['object']},{single_edge_gap['missing_edges'][0]},csv toggle test\n",
            encoding="utf-8",
        )
        (csv_tgl_dir / "functional_exclusions.csv").write_text(
            "# schema_version=xcov-functional-exclusions.v1\n"
            "# coverage_kind=functional\n"
            "scope,line,covergroup,coverpoint,cross,bin,reason\n",
            encoding="utf-8",
        )
        (csv_tgl_dir / "assertion_exclusions.csv").write_text(
            "# schema_version=xcov-assertion-exclusions.v1\n"
            "# coverage_kind=assertion\n"
            "scope,line,assertion,assertion_kind,reason\n",
            encoding="utf-8",
        )
        (csv_tgl_dir / "container_exclusions.csv").write_text(
            "# schema_version=xcov-container-exclusions.v1\n"
            "# coverage_kind=container\n"
            "target_kind,scope,covergroup,item,expansion_root,reason\n",
            encoding="utf-8",
        )
        applied_tgl = loop.call("exclude.csv.apply", {
            "directory": str(csv_tgl_dir),
        })
        assert applied_tgl["ok"], applied_tgl
        applied_item = applied_tgl["data"]["items"][0]
        assert applied_item["status"] == "changed", applied_item
        assert applied_item["coverage_ref"] == canonical_ref, (
            applied_item["coverage_ref"], canonical_ref,
        )

        # Instance add + remove must replay CSV toggle cleanly (R2-P0-1).
        inst_add = loop.call("exclude.instance.add", {
            "items": [{
                "scope": "top.u_core0.g_pipe.u_proc.u_alu",
                "recursive": False,
                "reason": "coexist test",
            }],
        })
        assert inst_add["ok"], inst_add
        inst_rm = loop.call("exclude.instance.remove", {
            "items": [{
                "scope": "top.u_core0.g_pipe.u_proc.u_alu",
                "recursive": False,
            }],
        })
        assert inst_rm["ok"], inst_rm

        # Canonical ref from exclude.csv.apply round-trips through exclude.remove.
        rm_tgl = loop.call("exclude.remove", {
            "coverage_refs": [applied_item["coverage_ref"]],
        })
        assert rm_tgl["ok"], rm_tgl
        assert rm_tgl["data"]["items"][0]["status"] == "changed", rm_tgl

        # R3-P1-2 & R3-P1-3: UNKNOWN_ACTION and scope.summary SCOPE_NOT_FOUND
        # expose structured recovery fields (invalid_arg, received, expected).
        unk_err = loop.call("no.such.action", {})
        assert not unk_err["ok"]
        assert unk_err["error"]["code"] == "UNKNOWN_ACTION"
        assert unk_err["error"]["invalid_arg"] == "action"
        assert unk_err["error"]["received"] == "no.such.action"
        assert unk_err["error"]["expected"]
        assert unk_err["error"]["correct_example"] == {
            "api_version": "xcov.v1", "action": "actions",
        }

        snf_err = loop.call("scope.summary", {"scope": "top.no_such_scope"})
        assert not snf_err["ok"]
        assert snf_err["error"]["code"] == "SCOPE_NOT_FOUND"
        assert snf_err["error"]["invalid_arg"] == "args.scope"
        assert snf_err["error"]["received"] == "top.no_such_scope"
        assert snf_err["error"]["expected"]
        assert snf_err["error"]["next_actions"]
    finally:
        loop.close()
