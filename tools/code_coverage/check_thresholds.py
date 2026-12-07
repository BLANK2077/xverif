#!/usr/bin/env python3
"""Compare a coverage summary against the committed coverage baseline."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any


DEFAULT_BASELINE = Path("tools/code_coverage/baseline.json")
DEFAULT_REPORT = Path("tmp/code-coverage/latest.json")
METRICS = ("line", "branch")


class InputError(RuntimeError):
    """Raised when a report or baseline cannot be used."""


def load_json(path: Path) -> dict[str, Any]:
    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError as exc:
        raise InputError(f"file not found: {path}") from exc
    except json.JSONDecodeError as exc:
        raise InputError(f"invalid JSON in {path}: {exc}") from exc


def _metric_percent(component: dict[str, Any], metric: str) -> float | None:
    value = component.get(metric, {})
    percent = value.get("percent")
    if percent is None:
        return None
    return float(percent)


def _check_component(
    name: str,
    *,
    required: bool,
    report_components: dict[str, Any],
    base_components: dict[str, Any],
    max_drop: float,
) -> tuple[bool, list[dict[str, Any]]]:
    rows: list[dict[str, Any]] = []
    current = report_components.get(name)
    if not isinstance(current, dict):
        rows.append(
            {
                "component": name,
                "metric": "-",
                "baseline": "-",
                "current": "missing",
                "drop": None,
                "status": "fail" if required else "warn",
            }
        )
        return not required, rows

    base = base_components.get(name, {})
    ok = True
    for metric in METRICS:
        base_percent = _metric_percent(base, metric)
        current_percent = _metric_percent(current, metric)
        if base_percent is None:
            base_percent = 0.0
        if current_percent is None:
            status = "fail" if required else "warn"
            rows.append(
                {
                    "component": name,
                    "metric": metric,
                    "baseline": f"{base_percent:.2f}%",
                    "current": "missing",
                    "drop": None,
                    "status": status,
                }
            )
            ok = ok and not required
            continue
        drop = round(base_percent - current_percent, 2)
        status = "pass"
        if drop > max_drop:
            status = "fail" if required else "warn"
        rows.append(
            {
                "component": name,
                "metric": metric,
                "baseline": f"{base_percent:.2f}%",
                "current": f"{current_percent:.2f}%",
                "drop": drop,
                "status": status,
            }
        )
        if status == "fail":
            ok = False
    return ok, rows


def compare_report_to_baseline(
    report: dict[str, Any],
    baseline: dict[str, Any],
    *,
    max_drop: float = 0.0,
) -> tuple[bool, list[dict[str, Any]]]:
    profile = report.get("profile")
    if not profile:
        raise InputError("coverage report has no profile")
    profiles = baseline.get("profiles", {})
    if profile not in profiles:
        return False, [
            {
                "component": "-",
                "metric": "-",
                "baseline": "-",
                "current": f"baseline missing profile {profile!r}",
                "drop": None,
                "status": "fail",
            }
        ]

    base = profiles[profile]
    report_components = report.get("components", {})
    base_components = base.get("components", {})
    rows: list[dict[str, Any]] = []
    ok = True

    for name in base.get("required_components", []):
        component_ok, component_rows = _check_component(
            name,
            required=True,
            report_components=report_components,
            base_components=base_components,
            max_drop=max_drop,
        )
        ok = ok and component_ok
        rows.extend(component_rows)
    for name in base.get("optional_components", []):
        _, component_rows = _check_component(
            name,
            required=False,
            report_components=report_components,
            base_components=base_components,
            max_drop=max_drop,
        )
        rows.extend(component_rows)
    return ok, rows


def render_rows(rows: list[dict[str, Any]]) -> str:
    lines = ["| component | metric | baseline | current | status |", "|---|---|---:|---:|---|"]
    for row in rows:
        lines.append(
            "| {component} | {metric} | {baseline} | {current} | {status} |".format(**row)
        )
    return "\n".join(lines)


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", type=Path, default=DEFAULT_BASELINE)
    parser.add_argument("--report", type=Path, default=DEFAULT_REPORT)
    parser.add_argument("--max-drop", type=float, default=0.0)
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    try:
        report = load_json(args.report)
        baseline = load_json(args.baseline)
        ok, rows = compare_report_to_baseline(
            report, baseline, max_drop=args.max_drop
        )
    except InputError as exc:
        print(f"coverage-check: {exc}", file=sys.stderr)
        return 2
    print(render_rows(rows))
    if ok:
        print(f"coverage-check: PASS (profile {report.get('profile')})")
        return 0
    print(f"coverage-check: FAIL (profile {report.get('profile')})", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
