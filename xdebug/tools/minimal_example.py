"""Generate minimal schema-valid request templates for diagnostics."""

from __future__ import annotations

from typing import Any


def _type_of(schema: dict[str, Any]) -> str | None:
    value = schema.get("type")
    if isinstance(value, str):
        return value
    if isinstance(value, list) and value:
        for item in value:
            if item != "null":
                return str(item)
    if "properties" in schema or "required" in schema:
        return "object"
    if "items" in schema:
        return "array"
    return None


def _placeholder_string(name: str) -> str:
    mapping = {
        "api_version": "xdebug.v1",
        "session_id": "case_a",
        "daidir": "simv.daidir",
        "fsdb": "waves.fsdb",
        "run_manifest": "run-manifest.json",
        "config_path": "xdebug/configs/debug-lists.json",
        "path": "output.tsv",
        "output_dir": "output",
        "directory": "output",
        "signal": "top.signal",
        "clock": "top.clk",
        "clockk": "top.clk",
        "valid": "top.valid",
        "ready": "top.ready",
        "expr": "valid",
        "time": "0ns",
        "begin": "0ns",
        "end": "100ns",
        "name": "case_a",
        "stream": "req_stream",
        "list": "ctrl_context",
        "config": "xdebug/configs/debug-lists.json",
        "source": "merged",
        "expected_state": "x",
        "role": "driver",
        "file_format": "json",
        "render_time_unit": "auto",
        "value_format": "hex",
        "edge": "posedge",
        "sample_point": "before",
        "polarity": "active_low",
    }
    if name in mapping:
        return mapping[name]
    if name.endswith("_path"):
        return "xdebug/configs/debug-lists.json"
    return "example"


def _score(schema: dict[str, Any]) -> int:
    if not isinstance(schema, dict):
        return 100
    total = 1
    for key in ("properties", "allOf", "oneOf", "anyOf"):
        value = schema.get(key)
        if isinstance(value, dict):
            total += len(value)
        elif isinstance(value, list):
            total += len(value)
    return total


def _choose_branch(branches: Any) -> dict[str, Any]:
    if not isinstance(branches, list):
        return {}
    candidates = [b for b in branches if isinstance(b, dict)]
    if not candidates:
        return {}
    # Prefer branches whose required list is smallest and that need no nested
    # large inline config object.
    def key(branch: dict[str, Any]) -> tuple[int, int]:
        req = branch.get("required", [])
        req = req if isinstance(req, list) else []
        fields = branch.get("properties", {})
        complexity = 0
        if isinstance(fields, dict):
            for key, value in fields.items():
                if isinstance(value, dict):
                    complexity += _score(value)
        nested = sum(1 for r in req if r in ("config", "streams", "lists"))
        return (nested * 100 + len(req), complexity)

    return min(candidates, key=key)


def _merge_object_constraints(schema: dict[str, Any]) -> dict[str, Any]:
    merged: dict[str, Any] = {
        "type": "object",
        "properties": dict(schema.get("properties", {}))
        if isinstance(schema.get("properties"), dict)
        else {},
        "required": list(schema.get("required", []))
        if isinstance(schema.get("required"), list)
        else [],
    }
    for sub in schema.get("allOf", []) if isinstance(schema.get("allOf"), list) else []:
        if not isinstance(sub, dict):
            continue
        if isinstance(sub.get("required"), list):
            for item in sub["required"]:
                if item not in merged["required"]:
                    merged["required"].append(item)
        if isinstance(sub.get("properties"), dict):
            for key, value in sub["properties"].items():
                merged["properties"].setdefault(key, value)
        if "oneOf" in sub:
            branch = _choose_branch(sub["oneOf"])
            if isinstance(branch.get("required"), list):
                for item in branch["required"]:
                    if item not in merged["required"]:
                        merged["required"].append(item)
            if isinstance(branch.get("properties"), dict):
                for key, value in branch["properties"].items():
                    merged["properties"][key] = value
    return merged


def minimal_value(schema: dict[str, Any], name: str = "") -> Any:
    if not isinstance(schema, dict):
        return None
    if "const" in schema:
        return schema["const"]
    if isinstance(schema.get("enum"), list) and schema["enum"]:
        if name == "action":
            return schema["enum"][0]
        return schema["enum"][0]
    if "oneOf" in schema:
        branch = _choose_branch(schema["oneOf"])
        base = dict(schema)
        base.pop("oneOf", None)
        return minimal_value(base, name) if not isinstance(branch, dict) or not branch else _minimal_with_constraints(base, branch, name)
    if "anyOf" in schema:
        branch = _choose_branch(schema["anyOf"])
        base = dict(schema)
        base.pop("anyOf", None)
        return _minimal_with_constraints(base, branch, name)
    if schema.get("type") == "array" or ("items" in schema and _type_of(schema) == "array"):
        items = schema.get("items")
        min_items = int(schema.get("minItems", 1) or 1)
        if isinstance(items, dict):
            return [minimal_value(items, name) for _ in range(min(1, max(1, min_items)))]
        return []
    effective = _merge_object_constraints(schema) if (
        schema.get("type") == "object" or "properties" in schema or "required" in schema
    ) and "allOf" in schema else schema
    typ = _type_of(effective)
    if typ == "object" or isinstance(effective.get("properties"), dict):
        if "oneOf" in effective:
            return minimal_value(effective, name)
        props = effective.get("properties", {})
        required = effective.get("required", [])
        if not isinstance(props, dict):
            props = {}
        obj: dict[str, Any] = {}
        for key in required if isinstance(required, list) else []:
            prop_schema = props.get(key, {"type": "string"})
            obj[key] = minimal_value(prop_schema, key)
        # Include mutually constrained fields required by top-level oneOf/allOf
        for key, prop_schema in props.items():
            if key in obj:
                continue
            if isinstance(prop_schema, dict) and "const" in prop_schema:
                obj[key] = prop_schema["const"]
        min_props = int(effective.get("minProperties", 0) or 0)
        if len(obj) < min_props:
            preferred = ["begin", "end"] + [k for k in props if k not in ("begin", "end")]
            for key in preferred:
                if len(obj) >= min_props:
                    break
                if key in obj or key not in props:
                    continue
                obj[key] = minimal_value(props[key], key)
        if len(obj) < min_props and not props:
            additional = effective.get("additionalProperties")
            alias = "sig"
            if isinstance(additional, dict):
                for index in range(min_props - len(obj)):
                    key = alias if index == 0 else f"sig{index}"
                    obj[key] = minimal_value(additional, "signal")
        return obj
    if typ == "string" or schema.get("type") == "string":
        value = _placeholder_string(name)
        pattern = schema.get("pattern")
        min_len = int(schema.get("minLength", 0) or 0)
        max_len = schema.get("maxLength")
        if isinstance(pattern, str):
            if "hex" in pattern or "[0-9a-f]" in pattern:
                value = "0123456789abcdef" * 4
                if isinstance(max_len, int):
                    value = value[:max_len]
            elif "^[A-Za-z][A-Za-z0-9_]*$" in pattern:
                value = "case_a"
            elif "^[A-Za-z_][A-Za-z0-9_]*$" in pattern:
                value = "req_stream"
        if len(value) < min_len:
            value = value + "a" * (min_len - len(value))
        if isinstance(max_len, int) and len(value) > max_len:
            value = value[:max_len]
        return value
    if typ == "integer":
        value = schema.get("minimum", 0)
        try:
            return int(value)
        except (TypeError, ValueError):
            return 1
    if typ == "number":
        return schema.get("minimum", 0)
    if typ == "boolean":
        return True
    if typ == "null":
        return None
    return None


def _minimal_with_constraints(base: dict[str, Any], branch: dict[str, Any], name: str) -> Any:
    combined = dict(base)
    if isinstance(branch, dict):
        if isinstance(branch.get("required"), list):
            combined["required"] = list(dict.fromkeys(
                list(combined.get("required", [])) + list(branch["required"])
            ))
        if isinstance(branch.get("properties"), dict):
            props = dict(combined.get("properties", {}))
            for key, value in branch["properties"].items():
                props[key] = value
            combined["properties"] = props
        if isinstance(branch.get("items"), dict):
            combined["items"] = branch["items"]
        if "type" in branch and "type" not in combined:
            combined["type"] = branch["type"]
    combined.pop("oneOf", None)
    combined.pop("anyOf", None)
    combined.pop("allOf", None)
    return minimal_value(combined, name)


def minimal_request_example(action: str, schema: dict[str, Any]) -> dict[str, Any] | None:
    try:
        value = minimal_value(schema, action)
    except Exception:
        return None
    if not isinstance(value, dict):
        return None
    value.setdefault("api_version", "xdebug.v1")
    value["action"] = action
    if isinstance(value.get("target"), dict) and not value["target"]:
        value["target"] = {"session_id": "case_a"}
    return value
