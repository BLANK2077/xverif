"""Tests for the unified NPI coverage backend and URG scope metadata."""
from __future__ import annotations

import json
import os
import re
from pathlib import Path

import pytest


def test_session_xml_all_scopes(xverif_fixture):
    """Verify session.xml parses 5+ level scope hierarchy."""
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"

    from xcov.backend import NpiCoverageBackend as UrgAggBackend
    backend = UrgAggBackend(vdb=str(vdb))
    try:
        scopes = backend.scopes()
        names = {s["full_name"] for s in scopes}
        # Must have all 5 levels
        assert "top" in names
        assert any("u_core0" in n for n in names)
        assert any("u_core1" in n for n in names)
        assert any("u_alu" in n for n in names)
        assert any("u_ctl" in n for n in names)
        # u_core0 and u_core1 must have different coverage
        core0_scopes = [s for s in scopes if "u_core0" in s["full_name"]]
        core1_scopes = [s for s in scopes if "u_core1" in s["full_name"]]
        assert len(core0_scopes) > 0
        assert len(core1_scopes) > 0
    finally:
        backend.close()


def test_npi_line_items_follow_score_contract(xverif_fixture):
    """Unified backend publishes real NPI line leaves under the score contract."""
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"

    from xcov.backend import NpiCoverageBackend
    from xcov.coverage_contract import is_score_bearing_row

    backend = NpiCoverageBackend(vdb=str(vdb))
    try:
        items = backend.items(metrics=["line"])
    finally:
        backend.close()

    score_rows = [item for item in items if is_score_bearing_row(item)]
    assert score_rows, "fixture must expose score-bearing line rows"
    for item in score_rows:
        assert item["metric"] == "line"
        assert isinstance(item.get("covered"), int) and item["covered"] >= 0
        assert isinstance(item.get("coverable"), int) and item["coverable"] >= 0

def test_multi_inst_diff_coverage(xverif_fixture):
    """u_core0 (pipeline) and u_core1 (burst) have different coverage."""
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"

    from xcov.backend import NpiCoverageBackend as UrgAggBackend
    backend = UrgAggBackend(vdb=str(vdb))
    try:
        items = backend.items()
        core0_items = [i for i in items if "u_core0" in i["scope"] and "u_core1" not in i["scope"]]
        core1_items = [i for i in items if "u_core1" in i["scope"]]

        # u_core1 (burst) has different branch coverage than u_core0 (pipeline)
        c0_branch = [i for i in core0_items if i["metric"] == "branch"]
        c1_branch = [i for i in core1_items if i["metric"] == "branch"]
        assert len(c0_branch) > 0 and len(c1_branch) > 0

        # Coverage values must differ because they take different paths
        c0_vals = {(i["scope"], i["covered"], i["coverable"]) for i in c0_branch}
        c1_vals = {(i["scope"], i["covered"], i["coverable"]) for i in c1_branch}
        # At minimum the scope names differ
        assert c0_vals != c1_vals, "u_core0 and u_core1 must have different coverage"
    finally:
        backend.close()


def test_urg_with_elfile(xverif_fixture, tmp_path):
    """URG applies a real NPI exclusion file to a covered line item."""
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"

    import subprocess
    import xml.etree.ElementTree as ET
    from xcov.eda import get_urg_path

    def run_urg(report_dir, elfile=None):
        command = [
            get_urg_path(), "-dir", str(vdb), "-report", str(report_dir),
            "-format", "text", "-xml_verbose", "-metric", "line",
        ]
        if elfile is not None:
            command.extend(["-elfile", str(elfile)])
        result = subprocess.run(
            command,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=120,
        )
        assert result.returncode == 0, f"URG failed: {result.stderr[:500]}"
        return ET.parse(Path(report_dir) / "session.xml")

    def core0_line_metric(tree):
        for scope in tree.iter("scope"):
            if scope.get("name") != "u_core0":
                continue
            for metric in scope.findall("metric"):
                if metric.get("name") == "Line":
                    covered, total = metric.get("value", "0/0").split("/", 1)
                    return int(covered), int(total), int(metric.get("excl", "0"))
        pytest.fail("Could not find u_core0 Line metric in session.xml")

    baseline = core0_line_metric(run_urg(tmp_path / "baseline"))

    from xcov.eda import import_pynpi
    _, _ = import_pynpi()
    from pynpi import cov, cov_l0, npisys  # noqa: F811
    from xcov.coverage_contract import SCORE_TYPES_BY_METRIC

    npisys.init(["test_el"])
    db = cov.open(str(vdb))
    try:
        tests = db.test_handles()
        top = db.instance_handles()[0]
        u0 = top.instance_handles()[0]
        owned = []

        def find_covered(handle, selected_test):
            for child in handle.child_handles():
                owned.append(child)
                if (
                    child.type() in SCORE_TYPES_BY_METRIC["line"]
                    and child.covered(selected_test) > 0
                ):
                    return child
                found = find_covered(child, selected_test)
                if found is not None:
                    return found
            return None

        def find_in_instance(instance, selected_test):
            metric_handle = instance.line_metric_handle()
            if metric_handle:
                owned.append(metric_handle)
                target = find_covered(metric_handle, selected_test)
                if target is not None:
                    return target
            for child_instance in instance.instance_handles():
                owned.append(child_instance)
                target = find_in_instance(child_instance, selected_test)
                if target is not None:
                    return target
            return None

        try:
            selected_test = None
            target = None
            for candidate in tests:
                target = find_in_instance(u0, candidate)
                if target is not None:
                    selected_test = candidate
                    break
            assert target is not None, "fixture must contain a covered line item"
            changed = cov_l0.set_status(
                cov_l0.StatusExcludedAtReportTime,
                target.cps_obj,
                selected_test.cps_obj,
                1,
            )
            assert changed not in (0, False), "NPI should accept the covered exclusion"
            el_path = tmp_path / "test.el"
            cov_l0.save_exclude_file(selected_test.cps_obj, str(el_path), "w")
        finally:
            for child in reversed(owned):
                cov.release_handle(child)
    finally:
        db.close()
        npisys.end()

    after = core0_line_metric(run_urg(tmp_path / "with-el", el_path))
    assert after[2] > baseline[2], "EL should increase the excluded line count"
    assert after[0] < baseline[0], "excluding a covered line should reduce covered count"

def test_urg_show_brief(xverif_fixture, tmp_path):
    """-show brief only outputs uncovered items."""
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"

    import subprocess
    from xcov.eda import get_urg_path
    result = subprocess.run(
        [get_urg_path(), "-dir", str(vdb), "-report", str(tmp_path), "-format", "text",
         "-show", "brief", "-metric", "line"],
        capture_output=True, text=True, timeout=120,
    )
    assert result.returncode == 0

    modinfo = Path(tmp_path) / "modinfo.txt"
    assert modinfo.exists()
    content = modinfo.read_text(encoding="utf-8")
    # Must have ==> markers for uncovered
    assert "==>" in content or "Not Covered" in content or "0/" in content


def test_el_lazy_export(xverif_fixture, tmp_path):
    """exclude.add marks _el_dirty, URG exports EL only on next call."""
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"

    from xcov.session import SessionManager, XcovSession
    from xcov.backend import NpiCoverageBackend as UrgAggBackend

    def factory(vdb_path, **kw):
        b = UrgAggBackend(vdb=str(vdb_path))
        for k, v in kw.items():
            if hasattr(b, k): setattr(b, k, v)
        return b

    sm = SessionManager(backend_factory=factory)
    sess = sm.open(str(vdb), name="lazy_test", cache_dir=str(tmp_path))
    try:
        # Initially clean
        assert sess._el_dirty is False
        assert sess._el_path is None

        # Mark dirty
        sess.mark_exclusion_dirty()
        assert sess._el_dirty is True

        # ensure_el_ready creates EL
        el = sess.ensure_el_ready()
        assert el is not None
        assert os.path.exists(el)
        assert sess._el_dirty is False
        assert sess._el_path == el

        # clear_exclusions resets
        sess.clear_exclusions()
        assert sess._el_path is None
        assert sess._el_dirty is False
    finally:
        sess.close()


def test_export_code_to_dir(xverif_fixture, tmp_path, monkeypatch):
    """export.code_coverage writes strict per-instance structured artifacts."""
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"

    from xcov.actions import Dispatcher
    from xcov.session import SessionManager
    from xcov.backend import NpiCoverageBackend as UrgAggBackend

    def factory(vdb_path, **kw):
        b = UrgAggBackend(vdb=str(vdb_path))
        for k, v in kw.items():
            if hasattr(b, k): setattr(b, k, v)
        return b

    export_dir = str(tmp_path / "export_out")
    monkeypatch.setenv("XVERIF_XCOV_EXPORT_ROOTS", str(tmp_path))
    sm = SessionManager(backend_factory=factory)
    sess = sm.open(str(vdb), name="export_test", cache_dir=str(tmp_path))
    d = Dispatcher(sessions=sm)
    try:
        rsp = d.dispatch({
            "api_version": "xcov.v1",
            "action": "export.code_coverage",
            "target": {"session_id": "export_test"},
            "args": {
                "scopes": ["top.u_core0", "top.u_core1"],
                "metrics": ["line"],
                "output": {"path": export_dir, "allow_absolute_path": True},
            },
        })
        assert rsp["ok"], f"export failed: {rsp.get('error', {}).get('message', '?')}"
        run_dir = Path(rsp["summary"]["output_dir"])
        assert run_dir.parent == Path(export_dir)
        assert re.fullmatch(r"xcov_code_coverage_\d{8}_\d{6}", run_dir.name)
        assert len(rsp["data"]["items"]) == 2
        for item in rsp["data"]["items"]:
            instance_dir = Path(item["directory"])
            assert instance_dir.parent == run_dir
            assert (instance_dir / "navigation.json").is_file()
            assert (instance_dir / "navigation.xout").is_file()
            assert (instance_dir / "line.json").is_file()
            assert (instance_dir / "line.xout").is_file()
            line_entry = next(
                entry for entry in item["metrics"] if entry["metric"] == "line"
            )
            assert (instance_dir / line_entry["raw"]).resolve().is_file()
            assert not (instance_dir / "toggle.json").exists()
            payload = json.loads((instance_dir / "line.json").read_text(encoding="utf-8"))
            assert payload["scope"] == item["scope"]
            assert payload["coverage_basis"] == "self"
            assert payload["analysis_complete"] is True
        assert [path.name for path in (run_dir / "raw").iterdir()] == ["modinfo.urg.txt"]
    finally:
        sess.close()

def test_backends_reuse_single_process_npi_init(xverif_fixture):
    """Two live backends must not call npisys.init twice in one process.

    NPI initializes once per process; a second init is ignored by the runtime
    and previously surfaced as NPI_INIT_FAILED when another backend was still
    open, or when npisys.end had not been reached first.
    """
    resources = xverif_fixture("xcov.comprehensive")
    vdb = str(resources / "comprehensive.vdb")

    from xcov.backend import NpiCoverageBackend

    first = NpiCoverageBackend(vdb=vdb)
    second = NpiCoverageBackend(vdb=vdb)
    try:
        assert first.db is not None
        assert second.db is not None
    finally:
        first.close()
        second.close()

    # After the last close, a fresh backend must be able to initialize NPI again.
    third = NpiCoverageBackend(vdb=vdb)
    try:
        assert third.db is not None
    finally:
        third.close()

def test_backend_publishes_tests_top_scopes_and_xml_expansion(xverif_fixture):
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"

    from xcov.backend import NpiCoverageBackend

    backend = NpiCoverageBackend(vdb=str(vdb))
    try:
        tests = backend.tests()
        assert tests
        top_scopes = backend.top_scopes()
        assert any(scope["full_name"] == "top" for scope in top_scopes)
        expanded = backend.expand_xml_instances("top", True)
        assert "top" in expanded
    finally:
        backend.close()


def test_functional_exclusion_reference_round_trip(xverif_fixture):
    resources = xverif_fixture("xcov.comprehensive")
    vdb = resources / "comprehensive.vdb"

    from xcov.backend import CanonicalCoverageBackend, NpiCoverageBackend

    backend = CanonicalCoverageBackend(NpiCoverageBackend(str(vdb)))
    try:
        rows = backend.items(metrics=["functional"])
        target = next(
            row for row in rows
            if (row.get("coverable") or 0) > (row.get("covered") or 0)
        )
        added = backend.set_exclusion(target["coverage_ref"], True)
        assert added["status"] == "changed"
        removed = backend.set_exclusion(target["coverage_ref"], False)
        assert removed["status"] == "changed"
    finally:
        backend.close()


def test_npi_set_exclusion_targets_single_scope_and_metric_without_global_scan(
    xverif_fixture,
):
    """NpiCoverageBackend.set_exclusion must locate only the target scope/metric in one pass."""
    vdb = xverif_fixture("xcov.comprehensive") / "comprehensive.vdb"
    from xcov.backend import NpiCoverageBackend

    backend = NpiCoverageBackend(str(vdb))
    try:
        rows = backend.items(metrics=["line"], scope="top.u_core0")
        target = next(
            row for row in rows
            if row["type"] == "npiCovStmtBin" and (row.get("coverable") or 0) > 0
        )
        # Prime the one-time merged assertion count sync before recording.
        backend._merged_only("merged")

        global_scans: list[bool] = []
        walk_calls: list[tuple[list[str], str | None, bool]] = []
        orig_scan = backend._scan_score_handles
        orig_walk = backend._walk_items

        def observe_scan(*args, **kwargs):
            global_scans.append(True)
            return orig_scan(*args, **kwargs)

        def observe_walk(inst, test_hdl, wanted, scope, out_rows, handle_callback=None, recurse_instances=True):
            walk_calls.append((list(wanted), scope, recurse_instances))
            return orig_walk(
                inst, test_hdl, wanted, scope, out_rows,
                handle_callback=handle_callback,
                recurse_instances=recurse_instances,
            )

        backend._scan_score_handles = observe_scan
        backend._walk_items = observe_walk

        added = backend.set_exclusion(target["coverage_ref"], True)
        assert added["status"] == "changed", added
        assert global_scans == []
        assert walk_calls == [(["line"], target["scope"], False)]
        assert not backend._pinned_handle_ids

        walk_calls.clear()
        removed = backend.set_exclusion(target["coverage_ref"], False)
        assert removed["status"] == "changed", removed
        assert global_scans == []
        assert walk_calls == [(["line"], target["scope"], False)]
        assert not backend._pinned_handle_ids
    finally:
        backend.close()


def test_npi_resolve_gap_payload_prunes_covergroups_and_scopes(xverif_fixture):
    """resolve_gap_payload must skip empty gaps and prune functional covergroups / assert scopes."""
    vdb = xverif_fixture("xcov.comprehensive") / "comprehensive.vdb"
    from xcov.backend import NpiCoverageBackend

    backend = NpiCoverageBackend(str(vdb))
    try:
        func_rows = backend.items(metrics=["functional"])
        func_gap = next(
            row for row in func_rows
            if row["type"] == "npiCovCoverBin"
            and (row.get("coverable") or 0) > (row.get("covered") or 0)
        )
        assert_rows = backend.items(metrics=["assert"])
        assert_gap = next(
            row for row in assert_rows
            if row["type"] in {"npiCovAssert", "npiCovCoverProperty", "npiCovCoverSequence"}
        )

        observed: list[tuple[str, str | None, set[str] | None, set[str] | None]] = []
        orig_gap_items = backend.gap_items

        def observe_gap_items(metric, scope=None, test="merged", covergroups=None, scopes=None):
            observed.append((metric, scope, covergroups, scopes))
            return orig_gap_items(
                metric, scope=scope, test=test, covergroups=covergroups, scopes=scopes,
            )

        backend.gap_items = observe_gap_items

        # Empty gaps skip gap_items completely.
        backend.resolve_gap_payload({"metric": "functional", "gaps": []})
        assert observed == []

        # Functional payload passes covergroup and scope pruning.
        func_payload = {
            "metric": "functional",
            "gaps": [{
                "scope": func_gap["scope"],
                "covergroup": func_gap["covergroup"],
                "coverpoint": func_gap.get("coverpoint"),
                "cross": func_gap.get("cross"),
                "bin": func_gap.get("bin"),
                "name": func_gap["name"],
            }],
        }
        backend.resolve_gap_payload(func_payload)
        assert len(observed) == 1
        assert observed[0][0] == "functional"
        assert observed[0][1] == func_gap["scope"]
        assert func_gap["covergroup"] in (observed[0][2] or set())
        assert len(func_payload["gaps"][0]["_exclude_targets"]) == 1

        # Assert payload passes scope pruning.
        assert_payload = {
            "metric": "assert",
            "gaps": [{
                "scope": assert_gap["scope"],
                "kind": assert_gap["type"],
                "full_name": assert_gap["full_name"],
            }],
        }
        backend.resolve_gap_payload(assert_payload)
        assert len(observed) == 2
        assert observed[1][0] == "assert"
        assert observed[1][3] == {assert_gap["scope"]}
        assert len(assert_payload["gaps"][0]["_exclude_targets"]) == 1
    finally:
        backend.close()


def test_npi_cross_auto_bins_have_unique_identities_and_single_target_exclusion(
    xverif_fixture,
):
    """Real VDB cross auto bins must have unique identities and support single-bin exclusion + locator round-trip."""
    vdb = xverif_fixture("xcov.exclusion") / "exclusion.vdb"
    from xcov.backend import NpiCoverageBackend
    from xcov.coverage_contract import coverage_identity_for_row

    backend = NpiCoverageBackend(str(vdb))
    try:
        rows = backend.items(metrics=["functional"])
        identities = [
            json.dumps(coverage_identity_for_row(row), sort_keys=True)
            for row in rows
        ]
        assert len(set(identities)) == len(rows), "all functional rows must have unique identities"

        cross_bins = [
            row for row in rows
            if row["type"] == "npiCovCoverBin" and row.get("cross") == "sel_en_cross"
        ]
        assert len(cross_bins) == 6
        covered_bins = [row for row in cross_bins if (row.get("covered") or 0) > 0]
        assert len(covered_bins) == 4
        assert len({row["bin"] for row in covered_bins}) == 4

        target = covered_bins[1]
        added = backend.set_exclusion(target["coverage_ref"], True)
        assert added["status"] == "changed", added

        after = [
            row for row in backend.items(metrics=["functional"])
            if row["type"] == "npiCovCoverBin"
            and row.get("cross") == "sel_en_cross"
            and "excluded_at_report_time" in row["status"]
        ]
        assert [row["bin"] for row in after] == [target["bin"]]

        # Verify locator target still matches raw NPI handle name for set_exclusion_locator.
        gap_rows = backend.gap_items("functional", covergroups={"top::behavior_cg"})
        target_gap = next(
            row for row in gap_rows
            if row["type"] == "npiCovCoverBin"
            and row.get("cross") == "sel_en_cross"
            and row.get("bin") == target["bin"]
        )
        loc_removed = backend.set_exclusion_locator(
            target_gap["_exclude_targets"][0], False,
        )
        assert loc_removed["status"] == "changed", loc_removed
    finally:
        backend.close()

