#!/usr/bin/env python3
"""Semantic probe for the merged-coverage matrix fixture."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET


FUNCTIONAL_SCOPE_TYPES = {
    "Cover Group",
    "Covergroup Variant",
    "Coverage Instance",
    "Coverage Point",
    "Cross Coverage",
}
EXPECTED_VDBS = (
    "full_case1",
    "full_case2",
    "full_case1_repeat",
    "full_combined",
    "full_merged",
    "full_merged_same",
    "code_case1",
    "code_case2",
    "code_combined",
    "code_merged",
    "code_merged_same",
    "func_case1",
    "func_case2",
    "func_combined",
    "func_merged",
    "func_merged_same",
    "mixed_merged",
)


def _urg() -> Path:
    raw = os.environ.get("VCS_HOME")
    if not raw or raw != raw.strip():
        raise RuntimeError("VCS_HOME is required for the coverage-matrix probe")
    home = Path(raw).resolve(strict=True)
    urg = (home / "bin" / "urg").resolve(strict=True)
    urg.relative_to(home)
    if not urg.is_file() or not os.access(urg, os.X_OK):
        raise RuntimeError("VCS_HOME/bin/urg is not executable")
    return urg


def _summary(resources: Path, name: str) -> ET.Element:
    vdb = resources / f"{name}.vdb"
    with tempfile.TemporaryDirectory(prefix=f"xcov-matrix-{name}-") as tmp:
        report = Path(tmp) / "report"
        report.mkdir()
        argv = [
            str(_urg()), "-full64", "-dir", str(vdb.resolve()),
            "-report", str(report), "-xml_verbose", "-format", "text",
            "-show", "summary",
        ]
        completed = subprocess.run(
            argv,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=600,
            check=False,
        )
        if completed.returncode != 0:
            raise RuntimeError(
                f"URG probe failed for {name}: "
                f"{completed.stdout[-2000:]}"
            )
        return ET.parse(report / "session.xml").getroot()


def _instance_ratio(root: ET.Element, metric_name: str) -> tuple[int, int] | None:
    for scope in root.iter("scope"):
        if scope.get("type") != "instance" or scope.get("name") != "top":
            continue
        for metric in scope.findall("metric"):
            if metric.get("name") != metric_name:
                continue
            raw = metric.get("value", "")
            covered, _, coverable = raw.partition("/")
            if not covered or not coverable:
                raise RuntimeError(f"invalid {metric_name} ratio: {raw!r}")
            return int(covered), int(coverable)
    return None


def _group_ratio(root: ET.Element) -> tuple[int, int] | None:
    for scope in root.iter("scope"):
        if scope.get("type") != "Groups":
            continue
        for attr in scope.findall("attr"):
            if (attr.get("type") or attr.get("name")) != "Group Summary":
                continue
            raw = attr.get("value", "")
            covered, _, coverable = raw.partition("/")
            if not covered or not coverable:
                raise RuntimeError(f"invalid Group Summary ratio: {raw!r}")
            return int(covered), int(coverable)
    return None


def _has_scope_type(root: ET.Element, wanted: set[str]) -> bool:
    return any(scope.get("type") in wanted for scope in root.iter("scope"))


def probe(resources: Path) -> None:
    for name in EXPECTED_VDBS:
        vdb = resources / f"{name}.vdb"
        if not vdb.is_dir() or not any(vdb.iterdir()):
            raise RuntimeError(f"missing fixture database: {vdb}")

    full = {name: _summary(resources, name) for name in (
        "full_case1", "full_case2", "full_combined", "full_merged",
        "full_merged_same",
    )}
    case1_line = _instance_ratio(full["full_case1"], "Line")
    case2_line = _instance_ratio(full["full_case2"], "Line")
    merged_line = _instance_ratio(full["full_merged"], "Line")
    combined_line = _instance_ratio(full["full_combined"], "Line")
    same_line = _instance_ratio(full["full_merged_same"], "Line")
    if case1_line is None or case2_line is None or merged_line is None:
        raise RuntimeError("full matrix is missing Line coverage")
    if not (case1_line[0] < merged_line[0] and case2_line[0] < merged_line[0]):
        raise RuntimeError(
            f"full merge is not a strict union: {case1_line} {case2_line} "
            f"{merged_line}"
        )
    if merged_line != combined_line:
        raise RuntimeError(
            f"external/internal full merge disagree: {merged_line} != "
            f"{combined_line}"
        )
    if same_line != case1_line:
        raise RuntimeError(
            f"same-case full merge is not idempotent: {same_line} != "
            f"{case1_line}"
        )
    case1_group = _group_ratio(full["full_case1"])
    case2_group = _group_ratio(full["full_case2"])
    merged_group = _group_ratio(full["full_merged"])
    if case1_group is None or case2_group is None or merged_group is None:
        raise RuntimeError("full matrix is missing Group Summary coverage")
    if not (case1_group[0] < merged_group[0] and case2_group[0] < merged_group[0]):
        raise RuntimeError(
            f"full functional merge is not a strict union: {case1_group} "
            f"{case2_group} {merged_group}"
        )

    code = {name: _summary(resources, name) for name in (
        "code_case1", "code_case2", "code_merged", "code_merged_same",
    )}
    for name, root in code.items():
        if _has_scope_type(root, FUNCTIONAL_SCOPE_TYPES):
            raise RuntimeError(f"code-only database has functional scopes: {name}")
        if _group_ratio(root) is not None:
            raise RuntimeError(f"code-only database has Group Summary: {name}")
    code_case1 = _instance_ratio(code["code_case1"], "Line")
    code_case2 = _instance_ratio(code["code_case2"], "Line")
    code_merged = _instance_ratio(code["code_merged"], "Line")
    if code_case1 is None or code_case2 is None or code_merged is None:
        raise RuntimeError("code-only matrix is missing Line coverage")
    if not (code_case1[0] < code_merged[0] and code_case2[0] < code_merged[0]):
        raise RuntimeError(
            f"code merge is not a strict union: {code_case1} {code_case2} "
            f"{code_merged}"
        )
    if _instance_ratio(code["code_merged_same"], "Line") != code_case1:
        raise RuntimeError("same-case code merge is not idempotent")

    func = {name: _summary(resources, name) for name in (
        "func_case1", "func_case2", "func_merged", "func_merged_same",
    )}
    for name, root in func.items():
        if _has_scope_type(root, {"instance"}):
            raise RuntimeError(f"functional-only database has instance scopes: {name}")
        if _instance_ratio(root, "Line") is not None:
            raise RuntimeError(f"functional-only database has Line coverage: {name}")
    func_case1 = _group_ratio(func["func_case1"])
    func_case2 = _group_ratio(func["func_case2"])
    func_merged = _group_ratio(func["func_merged"])
    if func_case1 is None or func_case2 is None or func_merged is None:
        raise RuntimeError("functional-only matrix is missing Group Summary")
    if not (func_case1[0] < func_merged[0] and func_case2[0] < func_merged[0]):
        raise RuntimeError(
            f"functional merge is not a strict union: {func_case1} "
            f"{func_case2} {func_merged}"
        )
    if _group_ratio(func["func_merged_same"]) != func_case1:
        raise RuntimeError("same-case functional merge is not idempotent")

    mixed = _summary(resources, "mixed_merged")
    if not _has_scope_type(mixed, {"instance"}):
        raise RuntimeError("mixed merge is missing code instance scopes")
    if not _has_scope_type(mixed, FUNCTIONAL_SCOPE_TYPES):
        raise RuntimeError("mixed merge is missing functional scopes")
    if _instance_ratio(mixed, "Line") is None or _group_ratio(mixed) is None:
        raise RuntimeError("mixed merge is missing code or functional scores")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--resources", type=Path, required=True)
    args = parser.parse_args()
    probe(args.resources.resolve(strict=True))
    print("coverage matrix probe passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
