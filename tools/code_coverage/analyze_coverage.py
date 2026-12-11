#!/usr/bin/env python3
"""Render a reproducible coverage analysis report from collected artifacts.

Inputs are the files written by ``run_code_coverage.py``:

* ``summary.json`` (components and totals)
* ``python/coverage.json`` (coverage.py JSON report)
* ``cpp/<tool>.json`` (gcovr 8 JSON report)

The report keeps missing-line hotspots and C++ zero-call functions separate
from dead-code conclusions: an unexecuted function may still be reachable.
"""

from __future__ import annotations

import argparse
import json
import sys
from collections import defaultdict
from pathlib import Path
from typing import Any

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import coverage_report as cr  # noqa: E402


def _load(path: Path) -> dict[str, Any]:
    return json.loads(path.read_text(encoding="utf-8"))


def _python_files(coverage_json: dict[str, Any]) -> list[dict[str, Any]]:
    rows = []
    for path, entry in coverage_json.get("files", {}).items():
        summary = entry.get("summary", {})
        rows.append(
            {
                "path": path,
                "covered": int(summary.get("covered_lines", 0) or 0),
                "total": int(summary.get("num_statements", 0) or 0),
                "missing": int(summary.get("missing_lines", 0) or 0),
                "percent": summary.get("percent_covered"),
            }
        )
    return sorted(rows, key=lambda row: (-row["missing"], row["path"]))


def _cpp_files(cpp_json: dict[str, Any]) -> list[dict[str, Any]]:
    rows = []
    for entry in cpp_json.get("files", []) or []:
        line = cr._gcovr_file_line_metric(entry)
        rows.append(
            {
                "path": entry.get("file", ""),
                "covered": line.covered,
                "total": line.total,
                "missing": line.total - line.covered,
                "percent": line.percent,
            }
        )
    return sorted(rows, key=lambda row: (-row["missing"], row["path"]))


def _cpp_groups(cpp_json: dict[str, Any]) -> dict[str, dict[str, Any]]:
    groups: dict[str, list[cr.Metric]] = defaultdict(lambda: [cr.Metric(), cr.Metric()])
    for entry in cpp_json.get("files", []) or []:
        path = str(entry.get("file", ""))
        parts = path.split("/")
        group = "/".join(parts[:2]) if len(parts) > 2 else path
        line = cr._gcovr_file_line_metric(entry)
        branch = cr._gcovr_file_branch_metric(entry)
        groups[group][0].covered += line.covered
        groups[group][0].total += line.total
        groups[group][1].covered += branch.covered
        groups[group][1].total += branch.total
    return {
        name: {"line": line.to_dict(), "branch": branch.to_dict()}
        for name, (line, branch) in sorted(groups.items())
    }


def _cpp_zero_call_functions(cpp_json: dict[str, Any]) -> list[dict[str, Any]]:
    rows = []
    for entry in cpp_json.get("files", []) or []:
        path = str(entry.get("file", ""))
        for function in entry.get("functions", []) or []:
            if int(function.get("execution_count", 0) or 0) != 0:
                continue
            rows.append(
                {
                    "path": path,
                    "line": function.get("lineno"),
                    "name": function.get("demangled_name", ""),
                }
            )
    return sorted(rows, key=lambda row: (row["path"], row["line"] or 0))


def _table(header: list[str], rows: list[list[Any]]) -> list[str]:
    lines = ["| " + " | ".join(header) + " |", "|" + "---|" * len(header)]
    for row in rows:
        lines.append("| " + " | ".join("" if value is None else str(value) for value in row) + " |")
    return lines


def render_markdown(
    summary: dict[str, Any],
    python_json: dict[str, Any] | None,
    cpp_jsons: dict[str, dict[str, Any]],
) -> str:
    lines: list[str] = []
    lines.append("# xverif coverage analysis")
    lines.append("")
    lines.append(f"- profile: `{summary.get('profile')}`")
    lines.append(f"- gate: `{summary.get('gate')}`")
    lines.append(f"- status: `{summary.get('status')}`")
    lines.append(f"- generated: `{summary.get('generated_at')}`")
    lines.append("")

    lines.append("## Components")
    lines.append("")
    rows = []
    for name, component in summary.get("components", {}).items():
        line = component.get("line", {})
        branch = component.get("branch", {})
        rows.append(
            [
                name,
                f"{line.get('covered', 0)}/{line.get('total', 0)}",
                f"{line['percent']:.2f}%" if line.get("percent") is not None else "n/a",
                f"{branch.get('covered', 0)}/{branch.get('total', 0)}",
                f"{branch['percent']:.2f}%" if branch.get("percent") is not None else "n/a",
            ]
        )
    lines.extend(_table(["component", "lines", "line %", "branches", "branch %"], rows))

    if python_json is not None:
        files = _python_files(python_json)
        lines.append("")
        lines.append("## Python files with the most missing lines")
        lines.append("")
        lines.extend(
            _table(
                ["file", "covered/total", "missing", "line %"],
                [
                    [
                        row["path"],
                        f"{row['covered']}/{row['total']}",
                        row["missing"],
                        f"{row['percent']:.2f}%" if row["percent"] is not None else "n/a",
                    ]
                    for row in files[:20]
                ],
            )
        )
        zero = [row for row in files if row["total"] > 0 and row["covered"] == 0]
        lines.append("")
        lines.append(f"### Python zero-covered files ({len(zero)})")
        lines.append("")
        lines.extend(_table(["file", "lines"], [[row["path"], row["total"]] for row in zero]))

    for component, cpp_json in cpp_jsons.items():
        files = _cpp_files(cpp_json)
        lines.append("")
        lines.append(f"## {component}")
        lines.append("")
        lines.append("### Groups")
        lines.append("")
        groups = _cpp_groups(cpp_json)
        lines.extend(
            _table(
                ["group", "lines", "line %", "branches", "branch %"],
                [
                    [
                        group,
                        f"{value['line']['covered']}/{value['line']['total']}",
                        f"{value['line']['percent']:.2f}%"
                        if value["line"]["percent"] is not None
                        else "n/a",
                        f"{value['branch']['covered']}/{value['branch']['total']}",
                        f"{value['branch']['percent']:.2f}%"
                        if value["branch"]["percent"] is not None
                        else "n/a",
                    ]
                    for group, value in groups.items()
                ],
            )
        )
        lines.append("")
        lines.append("### Files with the most missing lines")
        lines.append("")
        lines.extend(
            _table(
                ["file", "covered/total", "missing", "line %"],
                [
                    [
                        row["path"],
                        f"{row['covered']}/{row['total']}",
                        row["missing"],
                        f"{row['percent']:.2f}%" if row["percent"] is not None else "n/a",
                    ]
                    for row in files[:20]
                ],
            )
        )
        zero = [row for row in files if row["total"] > 0 and row["covered"] == 0]
        lines.append("")
        lines.append(f"### Zero-covered files ({len(zero)})")
        lines.append("")
        lines.extend(_table(["file", "lines"], [[row["path"], row["total"]] for row in zero]))
        zero_functions = _cpp_zero_call_functions(cpp_json)
        lines.append("")
        lines.append(f"### Zero-call functions ({len(zero_functions)}, candidates only)")
        lines.append("")
        lines.extend(
            _table(
                ["file", "line", "function"],
                [
                    [row["path"], row["line"], row["name"]]
                    for row in zero_functions[:40]
                ],
            )
        )

    lines.append("")
    lines.append(
        "Note: zero-call C++ functions and zero-covered Python files are "
        "investigation candidates, not dead-code conclusions."
    )
    lines.append("")
    return "\n".join(lines)


def build_analysis(
    summary: dict[str, Any],
    python_json: dict[str, Any] | None,
    cpp_jsons: dict[str, dict[str, Any]],
) -> dict[str, Any]:
    payload: dict[str, Any] = {
        "profile": summary.get("profile"),
        "gate": summary.get("gate"),
        "status": summary.get("status"),
        "components": summary.get("components", {}),
    }
    if python_json is not None:
        files = _python_files(python_json)
        payload["python"] = {
            "files": files,
            "zero_covered": [row for row in files if row["total"] > 0 and row["covered"] == 0],
        }
    payload["cpp"] = {}
    for component, cpp_json in cpp_jsons.items():
        files = _cpp_files(cpp_json)
        payload["cpp"][component] = {
            "groups": _cpp_groups(cpp_json),
            "files": files,
            "zero_covered": [row for row in files if row["total"] > 0 and row["covered"] == 0],
            "zero_call_functions": _cpp_zero_call_functions(cpp_json),
        }
    return payload


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--summary", type=Path, required=True)
    parser.add_argument("--coverage-json", type=Path)
    parser.add_argument("--cpp-json", action="append", default=[], metavar="NAME=PATH")
    parser.add_argument("--output-dir", type=Path)
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    summary = _load(args.summary)
    base = args.output_dir or args.summary.parent
    base.mkdir(parents=True, exist_ok=True)

    python_json = None
    coverage_path = args.coverage_json or (args.summary.parent / "python" / "coverage.json")
    if coverage_path.exists():
        python_json = _load(coverage_path)

    cpp_jsons: dict[str, dict[str, Any]] = {}
    if args.cpp_json:
        for item in args.cpp_json:
            name, _, raw_path = item.partition("=")
            if not raw_path:
                print(f"invalid --cpp-json {item!r}; expected NAME=PATH", file=sys.stderr)
                return 2
            cpp_jsons[name] = _load(Path(raw_path))
    else:
        for name in ("xdebug-cpp", "xcov-cpp"):
            tool = name.removesuffix("-cpp")
            path = args.summary.parent / "cpp" / f"{tool}.json"
            if path.exists():
                cpp_jsons[name] = _load(path)

    analysis = build_analysis(summary, python_json, cpp_jsons)
    (base / "analysis.json").write_text(
        json.dumps(analysis, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    (base / "analysis.md").write_text(
        render_markdown(summary, python_json, cpp_jsons) + "\n", encoding="utf-8"
    )
    print(f"analysis: {base / 'analysis.md'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
