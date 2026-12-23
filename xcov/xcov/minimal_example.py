"""Minimal schema-valid request examples for xcov error diagnostics."""

from __future__ import annotations

from typing import Any


def _choose_branch(branches: list[Any]) -> dict[str, Any]:
    candidates = [b for b in branches if isinstance(b, dict)]
    if not candidates:
        return {}
    return min(
        candidates,
        key=lambda b: (
            len(b.get("required", [])) if isinstance(b.get("required"), list) else 0,
            len(b.get("properties", {})) if isinstance(b.get("properties"), dict) else 0,
        ),
    )


def _score(value: Any) -> int:
    if isinstance(value, dict):
        return 1 + sum(_score(v) for v in value.values())
    if isinstance(value, list):
        return 1 + sum(_score(v) for v in value)
    return 1


def _string_placeholder(name: str, schema: dict[str, Any]) -> str:
    mapping = {
        "api_version": "xcov.v1",
        "request_id": "req-1",
        "session_id": "cov0",
        "vdb": "merged.vdb",
        "name": "cov0",
        "scope": "top",
        "metric": "line",
        "group_by": "metric",
        "directory": "csv",
        "path": "export.json",
        "output_path": "export.json",
        "coverage_ref": "xcovref.v1:top:line:1",
        "gap_id": "gap-1",
        "reason": "example",
        "test": "merged",
        "kind": "request",
        "action": "actions",
    }
    if name in mapping:
        return mapping[name]
    pattern = schema.get("pattern")
    if isinstance(pattern, str):
        if "0-9a-f" in pattern or "hex" in pattern.lower():
            return "0" * int(schema.get("minLength", 8) or 8)
        if "^[A-Za-z][A-Za-z0-9_]*$" in pattern:
            return "case_a"
    value = "example"
    min_len = int(schema.get("minLength", 0) or 0)
    if len(value) < min_len:
        value += "x" * (min_len - len(value))
    max_len = schema.get("maxLength")
    if isinstance(max_len, int) and len(value) > max_len:
        value = value[:max_len]
    return value


def _minimal(schema: dict[str, Any], name: str = "") -> Any:
    if not isinstance(schema, dict):
        return None
    if "const" in schema:
        return schema["const"]
    if isinstance(schema.get("enum"), list) and schema["enum"]:
        return schema["enum"][0]
    if "oneOf" in schema or "anyOf" in schema:
        key = "oneOf" if "oneOf" in schema else "anyOf"
        branch = _choose_branch(schema.get(key, []))
        base = dict(schema)
        base.pop(key, None)
        combined = dict(base)
        if isinstance(branch.get("required"), list):
            combined["required"] = list(branch["required"])
        if isinstance(branch.get("properties"), dict):
            props = dict(combined.get("properties", {}))
            props.update(branch["properties"])
            combined["properties"] = props
        if "type" in branch and "type" not in combined:
            combined["type"] = branch["type"]
        return _minimal(combined, name)
    if "allOf" in schema and isinstance(schema["allOf"], list):
        combined = dict(schema)
        combined.pop("allOf", None)
        props = dict(combined.get("properties", {}))
        required = list(combined.get("required", []))
        for sub in schema["allOf"]:
            if not isinstance(sub, dict):
                continue
            if isinstance(sub.get("properties"), dict):
                for k, v in sub["properties"].items():
                    props.setdefault(k, v)
            if isinstance(sub.get("required"), list):
                for item in sub["required"]:
                    if item not in required:
                        required.append(item)
        combined["properties"] = props
        combined["required"] = required
        return _minimal(combined, name)
    declared = schema.get("type")
    if isinstance(declared, list):
        declared = next((item for item in declared if item != "null"), None)
    if declared is None:
        if isinstance(schema.get("properties"), dict) or "required" in schema:
            declared = "object"
        elif isinstance(schema.get("items"), dict):
            declared = "array"
    if declared == "object":
        props = schema.get("properties", {})
        props = props if isinstance(props, dict) else {}
        required = schema.get("required", [])
        required = required if isinstance(required, list) else []
        out: dict[str, Any] = {}
        for key in required:
            out[key] = _minimal(props.get(key, {"type": "string"}), key)
        for key, value in props.items():
            if key in out or not isinstance(value, dict):
                continue
            if "const" in value:
                out[key] = value["const"]
        return out
    if declared == "array":
        items = schema.get("items", {"type": "string"})
        min_items = int(schema.get("minItems", 1) or 1)
        count = 1 if min_items <= 1 else min_items
        return [_minimal(items, name) for _ in range(min(count, 4))]
    if declared == "string":
        return _string_placeholder(name, schema)
    if declared == "boolean":
        return True
    if declared in ("integer", "number"):
        value = schema.get("minimum", 0)
        if declared == "integer":
            try:
                return int(value)
            except (TypeError, ValueError):
                return 1
        return value
    if declared == "null":
        return None
    return None


def minimal_request_example(action: str, request_schema: dict[str, Any]) -> dict[str, Any] | None:
    try:
        value = _minimal(request_schema, action)
    except Exception:
        return None
    if not isinstance(value, dict):
        return None
    value.setdefault("api_version", "xcov.v1")
    value["action"] = action
    if isinstance(value.get("target"), dict) and not value["target"]:
        value["target"] = {"session_id": "cov0"}
    if "request_id" in value:
        value["request_id"] = "req-1"
    return value
