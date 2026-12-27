#!/usr/bin/env python3
"""Audit that public request schemas are discoverable to an agent."""
from __future__ import annotations

import json
import sys
from pathlib import Path
from typing import Any


ROOT = Path(__file__).resolve().parents[1]
PLACEHOLDER_PREFIXES = (
    "Action-specific ",
    "Structured ",
    "Ordered ",
    "action-specific 参数值",
    "组合参数对象",
    "有序项目列表",
)


def _load(path: Path) -> Any:
    return json.loads(path.read_text(encoding="utf-8"))


def _walk(node: Any, path: str, errors: list[str], business: bool = True) -> None:
    if not isinstance(node, dict):
        return
    typ = node.get("type")
    if business and (typ in {"string", "integer", "number", "boolean", "object", "array"} or "oneOf" in node):
        description = node.get("description")
        if not description and not node.get("x-description-zh"):
            errors.append(f"{path}: missing description")
        elif isinstance(description, str) and description.startswith(PLACEHOLDER_PREFIXES):
            errors.append(f"{path}: placeholder description is forbidden")
    if typ == "array" and "items" not in node:
        errors.append(f"{path}: array missing items")
    if typ == "object" or "properties" in node:
        props = node.get("properties", {})
        if isinstance(props, dict):
            for name, child in props.items():
                _walk(child, f"{path}.{name}", errors)
    if isinstance(node.get("items"), dict):
        _walk(node["items"], path + "[]", errors)
    if isinstance(node.get("additionalProperties"), dict):
        _walk(node["additionalProperties"], path + ".*", errors)
    for key in ("oneOf", "anyOf", "allOf"):
        for index, child in enumerate(node.get(key, [])):
            _walk(child, f"{path}.{key}[{index}]", errors)


def _collect_refs(node: Any, refs: set[str]) -> None:
    if isinstance(node, dict):
        ref = node.get("$ref")
        if isinstance(ref, str) and ref.startswith("#/$defs/"):
            refs.add(ref[len("#/$defs/"):])
        for key, child in node.items():
            if key == "$defs":
                continue
            _collect_refs(child, refs)
    elif isinstance(node, list):
        for child in node:
            _collect_refs(child, refs)


def _check_dead_defs(schema: dict[str, Any], label: str, errors: list[str]) -> None:
    defs = schema.get("$defs")
    if not isinstance(defs, dict) or not defs:
        return
    reachable: set[str] = set()
    _collect_refs(schema, reachable)
    frontier = list(reachable)
    while frontier:
        name = frontier.pop()
        sub = defs.get(name)
        if sub is None:
            continue
        found: set[str] = set()
        _collect_refs(sub, found)
        for target in found:
            if target not in reachable:
                reachable.add(target)
                frontier.append(target)
    dead = sorted(set(defs) - reachable)
    if dead:
        errors.append(f"{label}: unused $defs entries: {dead}")


def _check_begin_end_descriptions(node: Any, path: str, errors: list[str]) -> None:
    if isinstance(node, dict):
        props = node.get("properties")
        if isinstance(props, dict):
            for name, child in props.items():
                if isinstance(child, dict):
                    desc = str(child.get("description", "")).lower()
                    if name == "end" and ("start time" in desc or "inclusive start" in desc):
                        errors.append(f"{path}.{name}: end field has miscopied start description: {desc!r}")
                    if name == "begin" and ("end time" in desc or "inclusive end" in desc):
                        errors.append(f"{path}.{name}: begin field has miscopied end description: {desc!r}")
                _check_begin_end_descriptions(child, f"{path}.{name}", errors)
        for key, child in node.items():
            if key != "properties":
                _check_begin_end_descriptions(child, f"{path}.{key}", errors)
    elif isinstance(node, list):
        for index, child in enumerate(node):
            _check_begin_end_descriptions(child, f"{path}[{index}]", errors)


SCHEMA_SIZE_BUDGETS = {
    "xdebug_response_total_bytes": 4_500_000,
    "batch.response.schema.json": 1_500_000,
    "stream.query.response.schema.json": 320_000,
    "value.at.response.schema.json": 75_000,
}


def main() -> int:
    specs = _load(ROOT / "specs" / "actions" / "actions.yaml")["actions"]
    errors: list[str] = []
    response_total_bytes = 0
    for spec in specs:
        req_path = ROOT / spec["schemas"]["request"]
        schema = _load(req_path)
        _check_dead_defs(schema, f"{spec['name']}.request", errors)
        _check_begin_end_descriptions(schema, f"{spec['name']}.request", errors)
        args = schema.get("properties", {}).get("args", {})
        _walk(args, f"{spec['name']}.args", errors, business=False)
        for name, child in args.get("properties", {}).items():
            _walk(child, f"{spec['name']}.args.{name}", errors)
        rsp_path = ROOT / spec["schemas"]["response"]
        rsp_bytes = rsp_path.stat().st_size
        response_total_bytes += rsp_bytes
        if rsp_path.name in SCHEMA_SIZE_BUDGETS and rsp_bytes > SCHEMA_SIZE_BUDGETS[rsp_path.name]:
            errors.append(
                f"{rsp_path.name}: size {rsp_bytes} exceeds budget {SCHEMA_SIZE_BUDGETS[rsp_path.name]}"
            )
        rsp_schema = _load(rsp_path)
        _check_dead_defs(rsp_schema, f"{spec['name']}.response", errors)
    if response_total_bytes > SCHEMA_SIZE_BUDGETS["xdebug_response_total_bytes"]:
        errors.append(
            f"xdebug response schemas total {response_total_bytes} exceeds budget "
            f"{SCHEMA_SIZE_BUDGETS['xdebug_response_total_bytes']}"
        )
    if errors:
        for error in errors:
            print("ERROR:", error, file=sys.stderr)
        return 1
    print(f"agent schema quality audit passed (response_total_bytes={response_total_bytes})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
