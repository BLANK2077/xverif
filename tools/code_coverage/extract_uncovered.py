#!/usr/bin/env python3
"""Extract uncovered Python/C++ inventory from a coverage run.

The output is consumed by the uncovered-code triage workflow: one JSON file per
language plus a Markdown inventory per module.  It is intentionally read-only:
no source files are modified and no tests/builds are run.
"""

from __future__ import annotations

import argparse
import ast
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import coverage_report as cr


def _ranges(numbers: list[int]) -> list[str]:
    result: list[list[int]] = []
    for number in sorted(set(numbers)):
        if result and number == result[-1][1] + 1:
            result[-1][1] = number
        else:
            result.append([number, number])
    return [f"{a}-{b}" if a != b else str(a) for a, b in result]


def _group_cpp(path: str) -> str:
    parts = path.split("/")
    return "/".join(parts[:2]) if len(parts) > 2 else path


def _write_python(coverage_path: Path, output: Path) -> dict:
    payload = json.loads(coverage_path.read_text(encoding="utf-8"))
    packages: dict[str, list[dict]] = {}
    for key, data in payload["files"].items():
        path = key.replace("\\", "/")
        package = cr._package_for_path(path) or "other"
        missing = data.get("missing_lines", [])
        entry = {
            "file": path,
            "missing_lines": len(missing),
            "missing_ranges": _ranges(missing),
            "functions": [],
        }
        try:
            tree = ast.parse(Path(path).read_text(encoding="utf-8"))
        except (OSError, SyntaxError):
            tree = None
        if tree is not None:
            for node in ast.walk(tree):
                if not isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
                    continue
                end = getattr(node, "end_lineno", node.lineno)
                count = sum(1 for line in missing if node.lineno <= line <= end)
                if count:
                    entry["functions"].append(
                        {"name": node.name, "line": node.lineno, "missing": count}
                    )
        entry["functions"].sort(key=lambda item: (-item["missing"], item["line"]))
        packages.setdefault(package, []).append(entry)
    for entries in packages.values():
        entries.sort(key=lambda item: -item["missing_lines"])
    (output / "python.json").write_text(
        json.dumps(packages, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    module_dir = output / "modules"
    module_dir.mkdir(exist_ok=True)
    for package, entries in packages.items():
        lines = [
            f"# Python package: {package}",
            "",
            f"files: {len(entries)}; missing lines: {sum(e['missing_lines'] for e in entries)}",
            "",
        ]
        for entry in entries:
            lines += [
                f"## {entry['file']}",
                f"- missing lines: {entry['missing_lines']}",
                f"- ranges: {', '.join(entry['missing_ranges'])}",
            ]
            for function in entry["functions"][:15]:
                lines.append(
                    f"- uncovered function: {function['name']} "
                    f"line {function['line']} missing {function['missing']}"
                )
            lines.append("")
        (module_dir / f"python_{package.replace('/', '_')}.md").write_text(
            "\n".join(lines) + "\n", encoding="utf-8"
        )
    return packages


def _write_cpp(coverage_dir: Path, output: Path) -> dict:
    result: dict[str, dict[str, list[dict]]] = {}
    for tool in ("xdebug", "xcov"):
        payload = json.loads((coverage_dir / f"cpp/{tool}.json").read_text(encoding="utf-8"))
        groups: dict[str, list[dict]] = {}
        for item in payload.get("files", []):
            path = item.get("file", "")
            missing = [
                line["line_number"]
                for line in item.get("lines", [])
                if int(line.get("count", 0) or 0) == 0
            ]
            zero_functions = [
                {"name": function.get("demangled_name", ""), "line": function.get("lineno")}
                for function in item.get("functions", []) or []
                if int(function.get("execution_count", 0) or 0) == 0
            ]
            groups.setdefault(_group_cpp(path), []).append(
                {
                    "file": path,
                    "missing_lines": len(missing),
                    "missing_ranges": _ranges(missing),
                    "zero_funcs": zero_functions,
                }
            )
        for entries in groups.values():
            entries.sort(key=lambda entry: -entry["missing_lines"])
        result[tool] = groups
    (output / "cpp.json").write_text(
        json.dumps(result, indent=2, sort_keys=True) + "\n", encoding="utf-8"
    )
    module_dir = output / "modules"
    module_dir.mkdir(exist_ok=True)
    for tool, groups in result.items():
        for group, entries in groups.items():
            lines = [
                f"# C++ {tool}: {group}",
                "",
                (
                    f"files: {len(entries)}; missing lines: "
                    f"{sum(e['missing_lines'] for e in entries)}; "
                    f"zero-call funcs: {sum(len(e['zero_funcs']) for e in entries)}"
                ),
                "",
            ]
            for entry in entries:
                lines += [
                    f"## {entry['file']}",
                    f"- missing lines: {entry['missing_lines']}",
                    f"- ranges: {', '.join(entry['missing_ranges'][:40])}",
                ]
                for function in entry["zero_funcs"][:15]:
                    lines.append(
                        f"- zero-call: {function['name'][:160]} line {function['line']}"
                    )
                lines.append("")
            name = (
                "cpp_"
                + tool
                + "_"
                + group.replace("/", "_").replace(".", "_")
                + ".md"
            )
            (module_dir / name).write_text("\n".join(lines) + "\n", encoding="utf-8")
    return result


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--coverage-dir", required=True, type=Path)
    parser.add_argument(
        "--output",
        type=Path,
        default=Path("tmp/uncovered-analysis"),
        help="output directory for python.json/cpp.json/modules",
    )
    args = parser.parse_args(argv)
    run_dir = args.coverage_dir
    for required in (
        run_dir / "python/coverage.json",
        run_dir / "cpp/xdebug.json",
        run_dir / "cpp/xcov.json",
    ):
        if not required.is_file():
            parser.error(f"missing coverage input: {required}")
    args.output.mkdir(parents=True, exist_ok=True)
    python = _write_python(run_dir / "python/coverage.json", args.output)
    cpp = _write_cpp(run_dir, args.output)
    print(
        "python packages:",
        {name: len(entries) for name, entries in python.items()},
    )
    print(
        "python missing lines:",
        sum(entry["missing_lines"] for entries in python.values() for entry in entries),
    )
    for tool, groups in cpp.items():
        print(
            f"{tool}: groups={len(groups)} "
            f"missing_lines={sum(e['missing_lines'] for entries in groups.values() for e in entries)} "
            f"zero_call_funcs={sum(len(e['zero_funcs']) for entries in groups.values() for e in entries)}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
