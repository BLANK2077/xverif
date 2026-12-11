from __future__ import annotations

import sys
from pathlib import Path

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "code_coverage"))

import check_thresholds  # noqa: E402
import coverage_report  # noqa: E402
import extract_uncovered  # noqa: E402
import run_code_coverage  # noqa: E402


def test_extract_uncovered_ranges_and_cpp_group() -> None:
    assert extract_uncovered._ranges([3, 4, 5, 9, 10]) == ["3-5", "9-10"]
    assert extract_uncovered._ranges([]) == []
    assert extract_uncovered._group_cpp("src/waveform/axi/a.cpp") == "src/waveform"
    assert extract_uncovered._group_cpp("src/actions/x.cpp") == "src/actions"


def _python_summary(percent: float = 80.0) -> dict:
    covered = int(percent)
    return {
        "files": {
            "xbit/src/xbit/a.py": {
                "summary": {
                    "covered_lines": covered,
                    "num_statements": 100,
                    "covered_branches": 1,
                    "num_branches": 2,
                },
                "missing_lines": [1] * (100 - covered),
            },
            "xloc/xloc/b.py": {
                "summary": {
                    "covered_lines": 4,
                    "num_statements": 4,
                    "covered_branches": 0,
                    "num_branches": 0,
                },
                "missing_lines": [],
            },
            "tests/test_x.py": {
                "summary": {
                    "covered_lines": 0,
                    "num_statements": 10,
                    "covered_branches": 0,
                    "num_branches": 0,
                },
                "missing_lines": [1] * 10,
            },
        },
        "totals": {
            "covered_lines": covered + 4,
            "num_statements": 104,
            "covered_branches": 1,
            "num_branches": 2,
        },
    }


def _cpp_summary(percent: float = 75.0) -> dict:
    covered = int(percent)
    return {
        "line_covered": covered,
        "line_total": 100,
        "branch_covered": 3,
        "branch_total": 6,
        "files": [
            {
                "file": "xdebug/src/a.cpp",
                "line_covered": covered,
                "line_total": 100,
                "branch_covered": 3,
                "branch_total": 6,
            }
        ],
    }


def _component_from_python(data: dict) -> dict:
    return coverage_report.python_component(data).to_dict()


def _summary_doc(
    *,
    profile: str = "fast",
    python_percent: float = 80.0,
    cpp_percent: float = 75.0,
) -> dict:
    components = {
        "python": coverage_report.python_component(_python_summary(python_percent)),
    }
    if profile == "full":
        components["xdebug-cpp"] = coverage_report.cpp_component(_cpp_summary(cpp_percent))
        components["xcov-cpp"] = coverage_report.cpp_component(_cpp_summary(cpp_percent))
    else:
        components["xdebug-cpp"] = coverage_report.cpp_component(_cpp_summary(cpp_percent))
    return coverage_report.build_summary(
        profile=profile,
        gate="fast" if profile == "fast" else "nightly",
        generated_at="2026-12-07T00:00:00+00:00",
        components=components,
        status="ok",
        hotspots=[],
    )


def test_python_component_totals_and_packages() -> None:
    component = coverage_report.python_component(_python_summary(80.0))

    assert component.line.covered == 84
    assert component.line.total == 104
    assert component.branch.percent == 50.0
    assert component.packages["xbit"]["line"]["percent"] == 80.0
    assert component.packages["xloc"]["line"]["percent"] == 100.0
    assert component.packages["xverif_mcp"]["files"] == 0


def test_cpp_component_prefers_top_level_totals() -> None:
    component = coverage_report.cpp_component(_cpp_summary(75.0))

    assert component.line.percent == 75.0
    assert component.branch.percent == 50.0


def test_cpp_component_gcovr_v8_lines_array() -> None:
    component = coverage_report.cpp_component(
        {
            "gcovr/format_version": "0.13",
            "files": [
                {
                    "file": "src/a.cpp",
                    "lines": [
                        {
                            "line_number": 1,
                            "count": 2,
                            "branches": [{"count": 2}, {"count": 0}],
                        },
                        {"line_number": 2, "count": 0, "branches": []},
                    ],
                    "functions": [
                        {"demangled_name": "f", "lineno": 1, "execution_count": 2}
                    ],
                }
            ],
        }
    )

    assert component.line.covered == 1
    assert component.line.total == 2
    assert component.branch.covered == 1
    assert component.branch.total == 2


def test_cpp_component_falls_back_to_files() -> None:
    component = coverage_report.cpp_component(
        {
            "files": [
                {"file": "a.cpp", "line_covered": 1, "line_total": 2},
                {"file": "b.cpp", "line_covered": 3, "line_total": 4},
            ]
        }
    )

    assert component.line.covered == 4
    assert component.line.total == 6
    assert component.line.percent == 66.67


def test_cpp_component_empty_is_na() -> None:
    component = coverage_report.cpp_component({"files": []})

    assert component.line.percent is None
    assert component.branch.percent is None


def test_merge_baseline_keeps_other_profile() -> None:
    fast = _summary_doc(profile="fast")
    full = _summary_doc(profile="full")

    baseline = coverage_report.merge_baseline(None, profile="fast", summary=fast)
    baseline = coverage_report.merge_baseline(baseline, profile="full", summary=full)

    assert set(baseline["profiles"]) == {"fast", "full"}
    assert baseline["profiles"]["fast"]["required_components"] == ["python", "xdebug-cpp"]
    assert baseline["profiles"]["full"]["required_components"] == [
        "python",
        "xdebug-cpp",
        "xcov-cpp",
    ]


def test_thresholds_pass_at_baseline() -> None:
    summary = _summary_doc()
    baseline = coverage_report.merge_baseline(None, profile="fast", summary=summary)

    ok, rows = check_thresholds.compare_report_to_baseline(summary, baseline)

    assert ok is True
    assert all(row["status"] == "pass" for row in rows)


def test_thresholds_fail_when_dropped() -> None:
    baseline_summary = _summary_doc(python_percent=80.0)
    baseline = coverage_report.merge_baseline(
        None, profile="fast", summary=baseline_summary
    )
    current = _summary_doc(python_percent=79.0)

    ok, rows = check_thresholds.compare_report_to_baseline(current, baseline)

    assert ok is False
    assert any(row["status"] == "fail" and row["component"] == "python" for row in rows)


def test_thresholds_fail_on_missing_required_component() -> None:
    baseline_summary = _summary_doc()
    baseline = coverage_report.merge_baseline(
        None, profile="fast", summary=baseline_summary
    )
    current = _summary_doc()
    del current["components"]["xdebug-cpp"]

    ok, rows = check_thresholds.compare_report_to_baseline(current, baseline)

    assert ok is False
    assert any(row["component"] == "xdebug-cpp" and row["status"] == "fail" for row in rows)


def test_thresholds_warn_on_missing_optional_component() -> None:
    summary = _summary_doc()
    baseline = coverage_report.merge_baseline(None, profile="fast", summary=summary)
    baseline["profiles"]["fast"]["optional_components"] = ["xcov-cpp"]

    ok, rows = check_thresholds.compare_report_to_baseline(summary, baseline)

    assert ok is True
    assert any(row["component"] == "xcov-cpp" and row["status"] == "warn" for row in rows)


def test_thresholds_fail_when_profile_missing() -> None:
    summary = _summary_doc(profile="full")
    baseline = coverage_report.merge_baseline(
        None, profile="fast", summary=_summary_doc(profile="fast")
    )

    ok, rows = check_thresholds.compare_report_to_baseline(summary, baseline)

    assert ok is False
    assert rows[0]["status"] == "fail"


def test_run_cli_defaults_and_invalid_profile() -> None:
    args = run_code_coverage.parse_args([])

    assert args.profile == "fast"
    assert args.no_cpp is False
    with pytest.raises(SystemExit):
        run_code_coverage.parse_args(["--profile", "nightly"])


def test_makefiles_expose_coverage_switch() -> None:
    for relative in ("xdebug/Makefile", "xcov/Makefile"):
        text = (ROOT / relative).read_text(encoding="utf-8")
        assert "COVERAGE ?= 0" in text, relative
        assert "--coverage" in text, relative
        assert "$(COVERAGE_CXXFLAGS)" in text, relative


FAST_ENHANCED_SUITES = {
    "xbit.unit",
    "xentry.unit",
    "xcov.unit",
    "xdebug.testinfra_legacy",
    "xwaveform.cli",
    "xsva.cli",
    "xverif_mcp.runtime_package",
    "xdebug.action_runtime_catalog",
    "xdebug.cpp_unit",
    "xdebug.contract",
    "xdebug.session",
    "xdebug.counter_statistics",
    "xdebug.synthetic_existing",
    "xdebug.stream",
    "xdebug.value_reader",
    "xdebug.npi_fsdb_sva",
    "xdebug.vf_switch",
    "xdebug.design_semantics",
}


def test_catalog_fast_enhancement() -> None:
    catalog = yaml.safe_load((ROOT / "testinfra" / "catalog.v1.yaml").read_text(encoding="utf-8"))
    suites = {item["id"]: item for item in catalog["suites"]}

    for suite_id in FAST_ENHANCED_SUITES:
        assert "fast" in suites[suite_id].get("gates", []), suite_id
    assert "npi" in suites["xdebug.cpp_unit"]["capabilities"]

    tool_suite = suites["tools.code_coverage"]
    assert tool_suite["hermetic"] is True
    assert tool_suite["level"] == "unit"
    assert tool_suite["runner"]["path"] == "tools/code_coverage/tests"
