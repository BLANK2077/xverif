"""Code coverage collection helpers for the xverif repository.

The module only contains pure functions and data structures so it can be unit
tested without running any EDA tool.  Python data comes from ``coverage json``
and C++ data comes from ``gcovr --json``.
"""

from __future__ import annotations

import json
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any


SCHEMA_VERSION = 1

# Production Python package roots, relative to the repository root.  The order
# matters only for prefix matching; longer prefixes are checked first.
PYTHON_PACKAGE_PREFIXES: tuple[tuple[str, str], ...] = (
    ("xverif_mcp/src/xverif_mcp/", "xverif_mcp"),
    ("xverif_mcp/src/xverif_loop/", "xverif_loop"),
    ("xverif_mcp/src/mcp_ssh/", "mcp_ssh"),
    ("xwaveform/src/xwaveform/", "xwaveform"),
    ("xbit/src/xbit/", "xbit"),
    ("xentry/src/xentry/", "xentry"),
    ("xloc/xloc/", "xloc"),
    ("xsva/xsva/", "xsva"),
    ("xcov/xcov/", "xcov"),
)

PYTHON_PACKAGES: tuple[str, ...] = tuple(name for _, name in PYTHON_PACKAGE_PREFIXES)

PROFILE_REQUIRED_COMPONENTS: dict[str, tuple[str, ...]] = {
    "fast": ("python", "xdebug-cpp"),
    "full": ("python", "xdebug-cpp", "xcov-cpp"),
}

PROFILE_COMPONENTS: dict[str, tuple[str, ...]] = {
    "fast": ("python", "xdebug-cpp"),
    "full": ("python", "xdebug-cpp", "xcov-cpp"),
}


@dataclass
class Metric:
    covered: int = 0
    total: int = 0

    @property
    def percent(self) -> float | None:
        if self.total <= 0:
            return None
        return round(100.0 * self.covered / self.total, 2)

    def to_dict(self) -> dict[str, Any]:
        return {
            "covered": int(self.covered),
            "total": int(self.total),
            "percent": self.percent,
        }


@dataclass
class Component:
    line: Metric = field(default_factory=Metric)
    branch: Metric = field(default_factory=Metric)
    packages: dict[str, dict[str, Any]] = field(default_factory=dict)
    status: str = "ok"

    def to_dict(self) -> dict[str, Any]:
        payload: dict[str, Any] = {
            "line": self.line.to_dict(),
            "branch": self.branch.to_dict(),
            "status": self.status,
        }
        if self.packages:
            payload["packages"] = self.packages
        return payload


def load_json(path: Path) -> dict[str, Any]:
    return json.loads(path.read_text(encoding="utf-8"))


def _package_for_path(path: str) -> str | None:
    normalized = path.replace("\\", "/").lstrip("./")
    for prefix, package in PYTHON_PACKAGE_PREFIXES:
        if normalized.startswith(prefix) or f"/{prefix}" in normalized:
            return package
    return None


def python_component(coverage_json: dict[str, Any]) -> Component:
    """Build the Python component from a ``coverage json`` document."""

    files = coverage_json.get("files", {})
    packages: dict[str, dict[str, Any]] = {
        name: {"line": Metric(), "branch": Metric(), "files": 0} for name in PYTHON_PACKAGES
    }
    total_line = Metric()
    total_branch = Metric()

    for path, file_data in files.items():
        summary = file_data.get("summary", {})
        line = Metric(
            int(summary.get("covered_lines", 0)),
            int(summary.get("num_statements", 0)),
        )
        branch = Metric(
            int(summary.get("covered_branches", 0)),
            int(summary.get("num_branches", 0)),
        )
        total_line.covered += line.covered
        total_line.total += line.total
        total_branch.covered += branch.covered
        total_branch.total += branch.total

        package = _package_for_path(path)
        if package is None:
            continue
        bucket = packages[package]
        bucket["files"] += 1
        bucket["line"].covered += line.covered
        bucket["line"].total += line.total
        bucket["branch"].covered += branch.covered
        bucket["branch"].total += branch.total

    totals = coverage_json.get("totals")
    if isinstance(totals, dict) and totals:
        total_line = Metric(
            int(totals.get("covered_lines", total_line.covered)),
            int(totals.get("num_statements", total_line.total)),
        )
        total_branch = Metric(
            int(totals.get("covered_branches", total_branch.covered)),
            int(totals.get("num_branches", total_branch.total)),
        )

    package_payload = {
        name: {
            "line": bucket["line"].to_dict(),
            "branch": bucket["branch"].to_dict(),
            "files": bucket["files"],
        }
        for name, bucket in packages.items()
    }
    return Component(line=total_line, branch=total_branch, packages=package_payload)


def _iter_gcovr_files(gcovr_json: dict[str, Any]) -> list[dict[str, Any]]:
    files = gcovr_json.get("files", [])
    if isinstance(files, dict):
        return [value for value in files.values() if isinstance(value, dict)]
    if isinstance(files, list):
        return [value for value in files if isinstance(value, dict)]
    return []


def _sum_gcovr_metric(files: list[dict[str, Any]], covered_key: str, total_key: str) -> Metric:
    metric = Metric()
    for entry in files:
        metric.covered += int(entry.get(covered_key, 0) or 0)
        metric.total += int(entry.get(total_key, 0) or 0)
    return metric


def _gcovr_file_line_metric(entry: dict[str, Any]) -> Metric:
    """Return line coverage for one gcovr file entry.

    gcovr <= 7 exposed ``line_covered``/``line_total``.  gcovr 8 emits a
    ``lines`` array instead, so the metric must be derived from per-line
    execution counts.
    """

    if "line_total" in entry:
        return Metric(
            int(entry.get("line_covered", 0) or 0),
            int(entry.get("line_total", 0) or 0),
        )
    lines = entry.get("lines") or []
    total = len(lines)
    covered = sum(1 for line in lines if int(line.get("count", 0) or 0) > 0)
    return Metric(covered, total)


def _gcovr_file_branch_metric(entry: dict[str, Any]) -> Metric:
    if "branch_total" in entry:
        return Metric(
            int(entry.get("branch_covered", 0) or 0),
            int(entry.get("branch_total", 0) or 0),
        )
    total = 0
    covered = 0
    for line in entry.get("lines") or []:
        for branch in line.get("branches") or []:
            total += 1
            if int(branch.get("count", 0) or 0) > 0:
                covered += 1
    return Metric(covered, total)


def cpp_component(gcovr_json: dict[str, Any]) -> Component:
    """Build a C++ component from a ``gcovr --json`` document."""

    files = _iter_gcovr_files(gcovr_json)
    line = Metric()
    branch = Metric()
    for entry in files:
        entry_line = _gcovr_file_line_metric(entry)
        line.covered += entry_line.covered
        line.total += entry_line.total
        entry_branch = _gcovr_file_branch_metric(entry)
        branch.covered += entry_branch.covered
        branch.total += entry_branch.total

    if "line_total" in gcovr_json:
        line = Metric(
            int(gcovr_json.get("line_covered", 0) or 0),
            int(gcovr_json.get("line_total", 0) or 0),
        )
    if "branch_total" in gcovr_json:
        branch = Metric(
            int(gcovr_json.get("branch_covered", 0) or 0),
            int(gcovr_json.get("branch_total", 0) or 0),
        )
    return Component(line=line, branch=branch)


def python_hotspots(coverage_json: dict[str, Any]) -> list[dict[str, Any]]:
    hotspots: list[dict[str, Any]] = []
    for path, file_data in coverage_json.get("files", {}).items():
        summary = file_data.get("summary", {})
        missing = int(summary.get("missing_lines", len(file_data.get("missing_lines", []))))
        if missing <= 0:
            continue
        hotspots.append({"component": "python", "path": path, "missing_lines": missing})
    return hotspots


def cpp_hotspots(component: str, gcovr_json: dict[str, Any]) -> list[dict[str, Any]]:
    hotspots: list[dict[str, Any]] = []
    for entry in _iter_gcovr_files(gcovr_json):
        path = str(entry.get("file", ""))
        line = _gcovr_file_line_metric(entry)
        missing = line.total - line.covered
        if not path or missing <= 0:
            continue
        hotspots.append({"component": component, "path": path, "missing_lines": missing})
    return hotspots


def build_summary(
    *,
    profile: str,
    gate: str,
    generated_at: str,
    components: dict[str, Component],
    status: str,
    hotspots: list[dict[str, Any]],
) -> dict[str, Any]:
    return {
        "schema_version": SCHEMA_VERSION,
        "profile": profile,
        "gate": gate,
        "generated_at": generated_at,
        "status": status,
        "components": {name: component.to_dict() for name, component in components.items()},
        "missing_hotspots": sorted(
            hotspots, key=lambda item: (-int(item["missing_lines"]), item["path"])
        )[:10],
    }


def _format_metric(metric: dict[str, Any]) -> str:
    percent = metric.get("percent")
    covered = metric.get("covered", 0)
    total = metric.get("total", 0)
    if percent is None:
        return f"{covered}/{total} (n/a)"
    return f"{covered}/{total} ({percent:.2f}%)"


def render_markdown(summary: dict[str, Any]) -> str:
    lines: list[str] = []
    lines.append("# xverif code coverage")
    lines.append("")
    lines.append(f"- profile: `{summary.get('profile')}`")
    lines.append(f"- gate: `{summary.get('gate')}`")
    lines.append(f"- generated: `{summary.get('generated_at')}`")
    lines.append(f"- status: `{summary.get('status')}`")
    lines.append("")
    lines.append("## Components")
    lines.append("")
    lines.append("| component | lines | line % | branches | branch % | status |")
    lines.append("|---|---:|---:|---:|---:|---|")
    for name, component in summary.get("components", {}).items():
        line = component.get("line", {})
        branch = component.get("branch", {})
        lines.append(
            "| {name} | {line} | {line_pct} | {branch} | {branch_pct} | {status} |".format(
                name=name,
                line=f"{line.get('covered', 0)}/{line.get('total', 0)}",
                line_pct=(
                    f"{line['percent']:.2f}%" if line.get("percent") is not None else "n/a"
                ),
                branch=f"{branch.get('covered', 0)}/{branch.get('total', 0)}",
                branch_pct=(
                    f"{branch['percent']:.2f}%"
                    if branch.get("percent") is not None
                    else "n/a"
                ),
                status=component.get("status", "ok"),
            )
        )

    python = summary.get("components", {}).get("python")
    if python and python.get("packages"):
        lines.append("")
        lines.append("## Python packages")
        lines.append("")
        lines.append("| package | files | lines | line % | branches | branch % |")
        lines.append("|---|---:|---:|---:|---:|---:|")
        for name, package in python["packages"].items():
            line = package.get("line", {})
            branch = package.get("branch", {})
            lines.append(
                "| {name} | {files} | {line} | {line_pct} | {branch} | {branch_pct} |".format(
                    name=name,
                    files=package.get("files", 0),
                    line=f"{line.get('covered', 0)}/{line.get('total', 0)}",
                    line_pct=(
                        f"{line['percent']:.2f}%"
                        if line.get("percent") is not None
                        else "n/a"
                    ),
                    branch=f"{branch.get('covered', 0)}/{branch.get('total', 0)}",
                    branch_pct=(
                        f"{branch['percent']:.2f}%"
                        if branch.get("percent") is not None
                        else "n/a"
                    ),
                )
            )

    hotspots = summary.get("missing_hotspots", [])
    if hotspots:
        lines.append("")
        lines.append("## Missing lines (top 10)")
        lines.append("")
        lines.append("| component | file | missing lines |")
        lines.append("|---|---|---:|")
        for item in hotspots:
            lines.append(
                f"| {item.get('component')} | `{item.get('path')}` | {item.get('missing_lines')} |"
            )

    lines.append("")
    return "\n".join(lines)


def merge_baseline(
    existing: dict[str, Any] | None,
    *,
    profile: str,
    summary: dict[str, Any],
) -> dict[str, Any]:
    """Return a baseline document with ``profile`` replaced by ``summary``."""

    baseline: dict[str, Any]
    if isinstance(existing, dict) and existing.get("schema_version") == SCHEMA_VERSION:
        baseline = json.loads(json.dumps(existing))
    else:
        baseline = {"schema_version": SCHEMA_VERSION, "profiles": {}}
    baseline.setdefault("profiles", {})
    baseline["profiles"][profile] = {
        "generated_at": summary.get("generated_at"),
        "gate": summary.get("gate"),
        "components": summary.get("components", {}),
        "required_components": list(PROFILE_REQUIRED_COMPONENTS[profile]),
        "optional_components": [],
    }
    return baseline
