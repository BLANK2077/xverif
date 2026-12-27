from __future__ import annotations

from copy import deepcopy
import json
import math
import re
from typing import Any, Dict, Iterable, List

from .coverage_contract import (
    METRICS as CONTRACT_METRICS,
    STATUS_VALUES,
)
from .errors import XcovError
from .minimal_example import minimal_request_example
from .limits import (
    MAX_EXPORT_SCOPES,
    MAX_QUERY_PATTERNS,
    MAX_RESPONSE_ROWS,
    MAX_SCHEMA_ARRAY_ITEMS,
    MAX_SCHEMA_STRING_CHARS,
)

Json = Dict[str, Any]

METRICS = list(CONTRACT_METRICS)
CODE_METRICS = ["line", "toggle", "branch", "condition", "fsm", "assert"]
FUNCTIONAL_LEVELS = ["covergroup", "coverpoint", "cross"]
OVERFLOW = ["truncate", "error", "summary_only"]

_COVERAGE_FACT_QUERY_FIELDS = (
    "metric",
    "type",
    "scope",
    "name",
    "full_name",
    "file",
    "toggle_signal",
    "toggle_bit",
    "toggle_transition",
    "branch",
    "branch_bin",
    "branch_terms",
    "condition",
    "condition_bin",
    "condition_terms",
    "assert_kind",
    "assert_object",
    "assert_bin",
    "fsm",
    "covergroup",
    "coverpoint",
    "cross",
    "bin",
)

# Query and sort selectors are part of each action contract.  Runtime helpers
# consume these exact declarations as a defensive invariant; they are not
# free-form backend field names.
QUERY_FIELD_CONTRACTS: Dict[str, Dict[str, Any]] = {
    "tests.list": {
        "default": "name",
        "allowed": ("name",),
    },
    "scope.summary": {
        "default": "full_name",
        "allowed": ("name", "full_name"),
    },
    "scope.children": {
        "default": "full_name",
        "allowed": ("name", "full_name"),
    },
    "scope.search": {
        "default": "full_name",
        "allowed": ("name", "full_name"),
    },
    "code_coverage.summary": {
        "default": "metric",
        "allowed": (
            "metric",
            "scope",
        ),
    },
    "functional_coverage.summary": {
        "default": "covergroup",
        "allowed": (
            "name",
            "full_name",
            "covergroup",
            "coverpoint",
            "cross",
        ),
    },
    "assert.summary": {
        "default": "full_name",
        "allowed": ("kind", "name", "full_name", "category", "severity"),
    },
}

SORT_FIELD_CONTRACTS: Dict[str, tuple[str, ...]] = {
    "scope.summary": (
        "name",
        "full_name",
        "covered",
        "coverable",
        "missing",
        "coverage_pct",
        "line_pct",
        "toggle_pct",
        "branch_pct",
        "condition_pct",
        "fsm_pct",
        "assert_pct",
        "functional_pct",
    ),
    "scope.children": ("name", "full_name", "coverage_pct"),
    "scope.search": ("name", "full_name", "coverage_pct"),
    "code_coverage.summary": (
        "metric",
        "scope",
        "covered",
        "coverable",
        "missing",
        "coverage_pct",
    ),
    "functional_coverage.summary": (
        "covergroup",
        "coverpoint",
        "cross",
        "covered",
        "coverable",
        "missing",
        "coverage_pct",
    ),
    "assert.summary": (
        "name",
        "full_name",
        "covered",
        "coverable",
        "missing",
        "coverage_pct",
        "status",
        "attempts",
        "real_successes",
        "without_attempts",
    ),
}


def _string(
    *,
    enum: Iterable[str] | None = None,
    min_length: int | None = None,
    max_length: int | None = None,
) -> Json:
    out: Json = {"type": "string"}
    if enum is not None:
        out["enum"] = list(enum)
    if min_length is not None:
        out["minLength"] = min_length
    if max_length is not None:
        out["maxLength"] = max_length
    return out


def _bool() -> Json:
    return {"type": "boolean"}


def _integer(
    minimum: int | None = None,
    maximum: int | None = None,
) -> Json:
    out: Json = {"type": "integer"}
    if minimum is not None:
        out["minimum"] = minimum
    if maximum is not None:
        out["maximum"] = maximum
    return out


def _number(minimum: float | None = None, maximum: float | None = None) -> Json:
    out: Json = {"type": "number"}
    if minimum is not None:
        out["minimum"] = minimum
    if maximum is not None:
        out["maximum"] = maximum
    return out


def _nullable(schema: Json) -> Json:
    return {"anyOf": [schema, {"type": "null"}]}


def _array(
    items: Json,
    *,
    min_items: int | None = None,
    max_items: int | None = None,
) -> Json:
    out: Json = {"type": "array", "items": items}
    if min_items is not None:
        out["minItems"] = min_items
    if max_items is not None:
        out["maxItems"] = max_items
    return out


def _object(props: Json | None = None, required: Iterable[str] = ()) -> Json:
    out: Json = {
        "type": "object",
        "properties": props or {},
        "additionalProperties": False,
    }
    required_list = list(required)
    if required_list:
        out["required"] = required_list
    return out


def _string_array(
    values: Iterable[str] | None = None,
    *,
    min_items: int | None = None,
    max_items: int | None = None,
) -> Json:
    return _array(
        _string(enum=values), min_items=min_items, max_items=max_items,
    )


SCHEMA_NODE: Json = {
    "type": "object",
    "x-schema-node": True,
}


def query_contract_for_action(action: str) -> Dict[str, Any]:
    try:
        contract = QUERY_FIELD_CONTRACTS[action]
    except KeyError as exc:
        raise KeyError(f"action {action!r} has no query contract") from exc
    return {
        "default": contract["default"],
        "allowed": tuple(contract["allowed"]),
    }


def sort_fields_for_action(action: str) -> tuple[str, ...]:
    try:
        return tuple(SORT_FIELD_CONTRACTS[action])
    except KeyError as exc:
        raise KeyError(f"action {action!r} has no sort contract") from exc


def _query(action: str) -> Json:
    contract = query_contract_for_action(action)
    return _object({
        "include_patterns": _string_array(max_items=MAX_QUERY_PATTERNS),
        "exclude_patterns": _string_array(max_items=MAX_QUERY_PATTERNS),
        "match_field": _string(enum=contract["allowed"]),
        "pattern_mode": {"const": "glob"},
        "case_sensitive": _bool(),
    })


def _sort(action: str) -> Json:
    return _object({
        "by": _string(enum=sort_fields_for_action(action)),
        "order": _string(enum=["asc", "desc"]),
    }, required=["by"])


def _limits() -> Json:
    return _object({
        "max_items": _nullable(_integer(0, MAX_RESPONSE_ROWS)),
        "overflow": _string(enum=OVERFLOW),
    })


def _export_output() -> Json:
    return _object({
        "path": _string(min_length=1),
        "allow_absolute_path": _bool(),
    }, required=["path"])


def _target(props: Json | None = None, required: Iterable[str] = ()) -> Json:
    return _object(props, required)


def _args(props: Json | None = None, required: Iterable[str] = ()) -> Json:
    return _object(props, required)


SESSION_TARGET = _target(
    {"session_id": _string(min_length=1)},
    required=["session_id"],
)

def _query_props(action: str) -> Json:
    props: Json = {
        "query": _query(action),
        "limits": _limits(),
    }
    if action in SORT_FIELD_CONTRACTS:
        props["sort"] = _sort(action)
    return props


def _coverage_query_props(
    action: str,
    *,
    metrics: Iterable[str] = METRICS,
) -> Json:
    return {
        **_query_props(action),
        "metrics": _string_array(metrics, min_items=1),
        "scope": _string(min_length=1),
    }


ACTION_REQUEST_DESCRIPTIONS: Dict[str, str] = {
    "actions": "Discover every canonical xcov.v1 action and its selection boundary.",
    "schema": "Read the strict request or response contract for one canonical action.",
    "session.open": "Open exactly one requested VDB in a new named coverage session.",
    "session.status": "Inspect one live coverage session without scanning coverage objects.",
    "session.close": "Close one live coverage session and release its backend.",
    "tests.list": "List coverage tests present in the opened VDB.",
    "metrics.list": "Summarize merged coverage metrics for a scope.",
    "scope.summary": "Get the aggregate coverage score for one scope or top-level scopes.",
    "scope.children": "Enumerate direct or recursive descendants of one hierarchy scope.",
    "scope.search": "Find hierarchy scopes using query glob filters.",
    "code_coverage.summary": "Aggregate code-coverage scores by a declared grouping field.",
    "functional_coverage.summary": "Aggregate functional coverage at covergroup, coverpoint, cross, or bin level.",
    "assert.summary": "Summarize assertion attempts, successes, and basic coverage.",
    "export.code_coverage": "Write strict per-instance code-coverage JSON and XOUT artifacts.",
    "export.functional_coverage": "Write uncovered functional-coverage holes to JSON and XOUT artifacts.",
    "export.assert": "Write assertion coverage evidence to JSON and XOUT artifacts.",
    "exclude.load": "Load one or more native EL files in order using union semantics.",
    "exclude.add": "Set report-time exclusion state for exact coverage references or exported gap IDs.",
    "exclude.remove": "Clear report-time exclusion state for exact coverage references.",
    "exclude.instance.add": "Atomically exclude exact or expanded instance targets.",
    "exclude.instance.remove": "Atomically remove owned exact instance exclusions.",
    "exclude.functional.add": "Atomically exclude exact covergroup, coverpoint, or cross containers.",
    "exclude.functional.remove": "Atomically remove owned covergroup, coverpoint, or cross exclusions.",
    "export.exclude": "Export current merged-test exclusions to a native EL file.",
    "exclude.unload_all": "Clear all report-time exclusions after explicit confirmation.",
    "exclude.csv.validate": "Validate CSV syntax, selector grammar, and VDB object existence row by row (up to 10 errors).",
    "exclude.csv.apply": "Resolve and apply all exactly matched CSV exclusions to the current session.",
    "exclude.csv.compile": "Validate, resolve, apply, and atomically publish native EL files from CSV exclusions.",
    "exclude.csv.format": "Check stable grouped CSV ordering, or write it in place when write=true.",
    "exclude.csv.export": "Atomically merge reason-bearing session exclusions into portable CSV files.",
}


def _request(
    action: str,
    *,
    target: Json | None = None,
    args: Json | None = None,
    require_target: bool = False,
    require_args: bool = False,
) -> Json:
    required = ["api_version", "action"]
    if require_target:
        required.append("target")
    if require_args:
        required.append("args")
    schema = _object({
        "api_version": {"const": "xcov.v1"},
        "request_id": _string(min_length=1),
        "action": {"const": action},
        "target": target or _target(),
        "args": args or _args(),
    }, required=required)
    if action in ACTION_REQUEST_DESCRIPTIONS:
        schema["description"] = ACTION_REQUEST_DESCRIPTIONS[action]
    return schema


STDIO_QUIT_REQUEST = _object({
    "api_version": {"const": "xcov.v1"},
    "request_id": _string(min_length=1),
    "action": {"const": "stdio.quit"},
}, required=["api_version", "request_id", "action"])


def _completeness_summary(extra: Json | None = None) -> Json:
    props: Json = {
        "total_count": _integer(0),
        "returned_count": _integer(0),
        "response_truncated": _bool(),
        "scan_complete": _bool(),
        "analysis_complete": _bool(),
        "truncation_scopes": _string_array(),
    }
    if extra:
        props.update(extra)
    return _object(
        props,
        required=[
            "total_count",
            "returned_count",
            "response_truncated",
            "scan_complete",
            "analysis_complete",
            "truncation_scopes",
        ],
    )


def _error_schema(action: str | None = None) -> Json:
    error_details: Json = {
        "detail.recoverable": _bool(),
        "detail.invalid_arg": _string(min_length=1),
        "detail.received": SCALAR,
        "detail.received_type": _string(min_length=1),
        "detail.available_values": _string_array(),
        "detail.did_you_mean": _string(min_length=1),
        "detail.required_any_of": _string_array(),
        "detail.mutually_exclusive": _string_array(),
        "detail.requires": _array(_object({
            "when": _string(min_length=1),
            "then": _string(min_length=1),
        }, required=["when", "then"])),
        "detail.missing_name": _string(min_length=1),
        "detail.missing_resource": _string(min_length=1),
        "detail.next_actions": _string_array(),
        "detail.cause_code": _string(min_length=1),
        "detail.schema_path": _string(),
        "detail.column": _integer(0),
        "detail.resolved_path": _string(min_length=1),
        "detail.owned_count": _integer(0),
        "detail.correct_example": {"x-json-value": True},
        "detail.failed_ref": _string(min_length=1),
        "detail.attempted_entries": _integer(0),
        "detail.covergroup": _string(min_length=1),
        "detail.target_kind": _string(min_length=1),
        "detail.item": _string(min_length=1),
        "detail.strict_covered_target": _bool(),
        "detail.atomic_result": _string(enum=["none_applied", "none_published"]),
        "detail.atomic": _bool(),
        "detail.transaction_committed": _bool(),
        "detail.requested_gap_count": _integer(0),
        "detail.requested_count": _integer(0),
        "detail.successful_gap_count": _integer(0),
        "detail.successful_count": _integer(0),
        "detail.applied_gap_count": _integer(0),
        "detail.applied_target_count": _integer(0),
        "detail.rollback_performed": _bool(),
        "detail.rollback_error": _string(),
        "detail.failure": _object({
            "coverage_ref": _string(min_length=1),
            "status": _string(min_length=1),
            "match_count": _integer(0),
            "before": _bool(),
            "after": _bool(),
            "reason": _string(min_length=1),
            "message": _string(),
        }),
        "detail.cause": _string(),
        "detail.errors": _array(_object({
            "code": _string(min_length=1),
            "path": _string(min_length=1),
            "gap_id": _string(min_length=1),
            "scope": _string(min_length=1),
            "message": _string(min_length=1),
        })),
        "detail.failed_item": _object({
            "coverage_ref": _string(min_length=1),
            "gap_id": _string(min_length=1),
            "metric": _string(min_length=1),
            "status": _string(min_length=1),
            "target_count": _integer(0),
            "error": NULLABLE_STRING,
        }),
        "detail.actual_type": _string(min_length=1),
        "detail.backend_type": _string(min_length=1),
        "detail.cause_message": _string(),
        "detail.cause_type": _string(min_length=1),
        "detail.coverable": _integer(0),
        "detail.coverage_type": _string(min_length=1),
        "detail.covered": _integer(0),
        "detail.error_layer": _string(min_length=1),
        "detail.expected": _string(min_length=1),
        "detail.expected_signature": _string(min_length=1),
        "detail.field": _string(min_length=1),
        "detail.failed_count": _integer(0),
        "detail.group_by": _string(min_length=1),
        "detail.kind": _string(min_length=1),
        "detail.coverage_kind": _string(min_length=1),
        "detail.source_file": _string(min_length=1),
        "detail.existing_reason": _string(min_length=1),
        "detail.requested_reason": _string(min_length=1),
        "detail.line": _integer(0),
        "detail.match_field": _string(min_length=1),
        "detail.max_items": _integer(0),
        "detail.request_bytes": _integer(0),
        "detail.max_request_bytes": _integer(0),
        "detail.response_bytes": _integer(0),
        "detail.max_response_bytes": _integer(0),
        "detail.resource_kind": _string(min_length=1),
        "detail.resource_count": _integer(0),
        "detail.max_resource_count": _integer(0),
        "detail.unpersisted_reason_count": _integer(0),
        "detail.cleanup_state": _string(min_length=1),
        "detail.metric": _string(min_length=1),
        "detail.method": _string(min_length=1),
        "detail.object_type": _string(min_length=1),
        "detail.operation": _string(min_length=1),
        "detail.overflow": _string(min_length=1),
        "detail.path": _string(min_length=1),
        "detail.pattern": _string(),
        "detail.pattern_mode": _string(min_length=1),
        "detail.parse_error": _string(min_length=1),
        "detail.report_dir": _string(min_length=1),
        "detail.returncode": _integer(0),
        "detail.urg_execution": _object({
            "backend": _string(enum=["direct", "lsf", "slurm"]),
            "submitted": _bool(),
            "status": _string(min_length=1),
            "queue": NULLABLE_STRING,
            "resource": NULLABLE_STRING,
            "job_name": NULLABLE_STRING,
            "job_id": NULLABLE_STRING,
            "exit_status": {"oneOf": [_integer(), {"type": "null"}]},
            "error_type": _string(min_length=1),
            "cleanup": _object({
                "target": _string(enum=["job_id", "job_name"]),
                "bkill_returncode": _integer(),
                "bkill_ok": _bool(),
                "bkill_error_type": _string(min_length=1),
                "scancel_returncode": _integer(),
                "scancel_ok": _bool(),
                "scancel_error_type": _string(min_length=1),
                "verified_gone": {"oneOf": [_bool(), {"type": "null"}]},
                "squeue_error_type": _string(min_length=1),
                "process": _string(enum=["terminated", "killed", "unresolved", "already_exited"]),
                "complete": _bool(),
            }),
        }, required=[
            "backend", "submitted", "status", "queue", "resource",
            "job_name", "job_id", "exit_status",
        ]),
        "detail.registry_action": _string(min_length=1),
        "detail.requested_action": _string(),
        "detail.row_index": _integer(0),
        "detail.scope": _string(min_length=1),
        "detail.scope_name": _string(min_length=1),
        "detail.scope_type": _string(min_length=1),
        "detail.scopes": _string_array(min_items=1),
        "detail.session_id": _string(min_length=1),
        "detail.requested_session_id": _string(min_length=1),
        "detail.live_session_id": _string(min_length=1),
        "detail.capacity": _integer(1),
        "detail.supported": _string(min_length=1),
        "detail.stderr": _string(),
        "detail.stderr_tail": _string(),
        "detail.test": _string(min_length=1),
        "detail.total_count": _integer(0),
        "detail.declared": _integer(0),
        "detail.parsed": _integer(0),
        "detail.attribute": _string(min_length=1),
        "detail.value": _string(),
        "detail.full_name": _string(min_length=1),
        "detail.missing": _string_array(),
        "detail.empty": _string_array(),
        "detail.unknown_fields": _string_array(),
        "detail.unknown_status": _string_array(),
        "detail.vdb": _string(min_length=1),
    }
    error = _object({
        "code": _string(min_length=1),
        "message": _string(),
        "recoverable": _bool(),
        "error_layer": _string(min_length=1),
        "invalid_arg": _string(min_length=1),
        "expected": _string(),
        "received": SCALAR,
        "received_type": _string(min_length=1),
        "available_values": _string_array(),
        "did_you_mean": _string(min_length=1),
        "required_any_of": _string_array(),
        "mutually_exclusive": _string_array(),
        "requires": _array(_object({
            "when": _string(min_length=1),
            "then": _string(min_length=1),
        }, required=["when", "then"])),
        "missing_name": _string(min_length=1),
        "missing_resource": _string(min_length=1),
        "next_actions": _string_array(),
        "cause_code": _string(min_length=1),
        "schema_path": _string(),
        "correct_example": {"x-json-value": True},
        **error_details,
    }, required=["code", "message"])
    return _object({
        "ok": {"const": False},
        "api_version": {"const": "xcov.v1"},
        "request_id": _string(min_length=1),
        "action": {"const": action} if action is not None else _string(),
        "summary": _completeness_summary(),
        "data": _object(),
        "warnings": _string_array(),
        "error": error,
    }, required=[
        "ok", "api_version", "request_id", "action", "summary", "data",
        "warnings", "error",
    ])


def _response(action: str, summary: Json, data: Json) -> Json:
    success = _object({
        "ok": {"const": True},
        "api_version": {"const": "xcov.v1"},
        "request_id": _string(min_length=1),
        "action": {"const": action},
        "summary": summary,
        "data": data,
        "warnings": _string_array(),
    }, required=[
        "ok", "api_version", "request_id", "action", "summary", "data", "warnings",
    ])
    success["x-error-schema"] = "internal/error.response.schema.json"
    return success


def _schema_entry(action: str, request: Json, summary: Json, data: Json) -> Json:
    minimal = minimal_request_example(action, request)
    if minimal is not None:
        request["x-correct-example"] = minimal
    return {
        "request": request,
        "response": _response(action, summary, data),
    }


SCALAR: Json = {"type": ["string", "number", "boolean", "null"]}
NULLABLE_NUMBER = _nullable(_number(0.0, 100.0))
NULLABLE_INTEGER = _nullable(_integer(0))
NULLABLE_POSITIVE_INTEGER = _nullable(_integer(1))
NULLABLE_STRING = _nullable(_string())
NULLABLE_NONEMPTY_STRING = _nullable(_string(min_length=1))

def _filters(action: str) -> Json:
    contract = query_contract_for_action(action)
    return _object({
        "include": _string_array(),
        "exclude": _string_array(),
        "match_field": _string(enum=contract["allowed"]),
    }, required=["include", "exclude", "match_field"])

SESSION = _object({
    "session_id": _string(min_length=1),
    "state": _string(min_length=1),
    "vdb": _string(min_length=1),
    "test_count": _integer(0),
    "top_scope_count": _nullable(_integer(0)),
    "top_scopes": _string_array(),
    "worker": _string(min_length=1),
    "exclusion_policy": _string(enum=["default", "strict"]),
    "npi_initialized": _bool(),
    "observability": _object({
        "ok": _bool(),
        "failure_count": _integer(0),
        "last_failure_operation": NULLABLE_STRING,
        "last_failure_type": NULLABLE_STRING,
    }, required=[
        "ok", "failure_count", "last_failure_operation", "last_failure_type",
    ]),
}, required=[
    "session_id", "state", "vdb", "test_count", "top_scope_count",
    "top_scopes", "worker", "exclusion_policy", "npi_initialized",
    "observability",
])

RUN_MANIFEST_RESOURCE = _object({
    "path": {
        "type": "string",
        "minLength": 1,
        "pattern": r"^(?!/)(?!\.\.(?:/|$))(?!.*\/\.\.(?:\/|$)).+$",
    },
    "kind": _string(enum=["file", "directory"]),
    "hash_version": {"const": "sha256-entry-tree-v2"},
    "size_bytes": _integer(0),
    "file_count": _integer(0),
    "directory_count": _integer(0),
    "symlink_count": _integer(0),
    "sha256": {
        "type": "string",
        "minLength": 64,
        "maxLength": 64,
        "pattern": "^[0-9a-f]{64}$",
    },
}, required=[
    "path", "kind", "hash_version", "size_bytes", "file_count",
    "directory_count", "symlink_count", "sha256",
])

RUN_MANIFEST_INPUT = _object({
    "schema_version": {"const": "xcov.run-manifest.v2"},
    "state": {"const": "published"},
    "resources": _object({"vdb": RUN_MANIFEST_RESOURCE}, required=["vdb"]),
}, required=["schema_version", "state", "resources"])

RUN_MANIFEST = deepcopy(RUN_MANIFEST_INPUT)
RUN_MANIFEST["properties"] = {
    **RUN_MANIFEST["properties"],
    "manifest_path": _string(min_length=1),
}
RUN_MANIFEST["required"] = [
    *RUN_MANIFEST_INPUT["required"],
    "manifest_path",
]

RESOURCE_SNAPSHOT = _object({
    "vdb": _string(min_length=1),
    "run_manifest": _nullable(RUN_MANIFEST),
}, required=["vdb", "run_manifest"])

ACTION_ITEM = _object({
    "name": _string(min_length=1),
    "use_when": _string(min_length=1),
    "do_not_use_when": _string(min_length=1),
}, required=["name", "use_when", "do_not_use_when"])

TEST_ITEM = _object({"name": _string(min_length=1)}, required=["name"])

COVERAGE_SCORE_PROPS: Json = {
    "covered": NULLABLE_INTEGER,
    "coverable": NULLABLE_INTEGER,
    "missing": NULLABLE_INTEGER,
    "coverage_pct": NULLABLE_NUMBER,
}

METRIC_ITEM = _object({
    "metric": _string(min_length=1),
    **COVERAGE_SCORE_PROPS,
}, required=["metric", *COVERAGE_SCORE_PROPS])

SCOPE_BRIEF_ITEM = _object({
    "name": _string(min_length=1),
    "full_name": _string(min_length=1),
    "coverage_pct": NULLABLE_NUMBER,
}, required=["name", "full_name", "coverage_pct"])

SCOPE_SUMMARY_ITEM = _object({
    "name": _string(min_length=1),
    "full_name": _string(min_length=1),
    **COVERAGE_SCORE_PROPS,
    "line_pct": NULLABLE_NUMBER,
    "toggle_pct": NULLABLE_NUMBER,
    "branch_pct": NULLABLE_NUMBER,
    "condition_pct": NULLABLE_NUMBER,
    "fsm_pct": NULLABLE_NUMBER,
    "assert_pct": NULLABLE_NUMBER,
    "functional_pct": NULLABLE_NUMBER,
}, required=[
    "name", "full_name", "coverage_pct",
    "line_pct", "toggle_pct", "branch_pct", "condition_pct", "fsm_pct",
    "assert_pct", "functional_pct",
])

def _code_summary_item_variant(group_by: str) -> Json:
    if group_by == "metric":
        identity = {"metric": _string(enum=CODE_METRICS)}
        required = ["metric"]
        score_props = COVERAGE_SCORE_PROPS
        score_required = list(COVERAGE_SCORE_PROPS)
    else:
        identity = {
            "metric": {"const": "summary"},
            group_by: _string(min_length=1),
        }
        required = ["metric", group_by]
        score_props = COVERAGE_SCORE_PROPS
        score_required = ["coverage_pct"]
    return _object(
        {**identity, **score_props},
        required=[*required, *score_required],
    )


CODE_SUMMARY_ITEM = {
    "oneOf": [
        _code_summary_item_variant(group_by)
        for group_by in ("metric", "scope")
    ],
}

FUNCTIONAL_SUMMARY_ITEM = {
    "oneOf": [
        _object(
            {
                group_by: _string(min_length=1),
                **COVERAGE_SCORE_PROPS,
            },
            required=[group_by, *COVERAGE_SCORE_PROPS],
        )
        for group_by in FUNCTIONAL_LEVELS
    ],
}

EVIDENCE = _object({
    "file": NULLABLE_NONEMPTY_STRING,
    "line": NULLABLE_POSITIVE_INTEGER,
}, required=["file", "line"])

EVIDENCE_SOURCE = _object({
    "inherited": {"const": True},
    "type": _string(min_length=1),
    "name": _string(min_length=1),
    "full_name": _string(min_length=1),
}, required=["inherited", "type", "name", "full_name"])

BRANCH_MASK = _object({
    "encoding": _string(min_length=1),
    "branch_arm_index": _integer(0),
    "one_positions": _array(_integer(0)),
    "dontcare_bits": _integer(0),
    "active_bits": _integer(0),
})

COVERAGE_ITEM = _object({
    "coverage_ref": _string(min_length=1),
    "metric": _string(min_length=1),
    "type": _string(min_length=1),
    "scope": NULLABLE_STRING,
    "name": _string(min_length=1),
    "full_name": _string(min_length=1),
    **COVERAGE_SCORE_PROPS,
    "count": NULLABLE_INTEGER,
    "status": _array(_string(enum=sorted(STATUS_VALUES)), min_items=1),
    "evidence": EVIDENCE,
    "evidence_source": EVIDENCE_SOURCE,
    "value": SCALAR,
    "toggle_signal": NULLABLE_STRING,
    "toggle_bit": NULLABLE_STRING,
    "toggle_transition": NULLABLE_STRING,
    "toggle_is_port": _nullable(_bool()),
    "branch": NULLABLE_STRING,
    "branch_bin": NULLABLE_STRING,
    "branch_terms": NULLABLE_STRING,
    "branch_mask": BRANCH_MASK,
    "condition": NULLABLE_STRING,
    "condition_bin": NULLABLE_STRING,
    "condition_terms": NULLABLE_STRING,
    "assert_kind": NULLABLE_STRING,
    "assert_object": NULLABLE_STRING,
    "assert_bin": NULLABLE_STRING,
    "severity": SCALAR,
    "category": SCALAR,
    "fsm": NULLABLE_STRING,
    "covergroup": NULLABLE_STRING,
    "coverpoint": NULLABLE_STRING,
    "cross": NULLABLE_STRING,
    "bin": NULLABLE_STRING,
}, required=[
    "metric", "type", "scope", "name", "full_name", *COVERAGE_SCORE_PROPS,
    "count", "status", "evidence", "coverage_ref",
])

EXCLUSION_ITEM = _object({
    "coverage_ref": _string(min_length=1),
    "metric": _string(min_length=1),
    "type": _string(min_length=1),
    "scope": NULLABLE_STRING,
    "name": _string(min_length=1),
    "full_name": _string(min_length=1),
    "file": NULLABLE_NONEMPTY_STRING,
    "line": NULLABLE_POSITIVE_INTEGER,
    "compile_time": _bool(),
    "report_time": _bool(),
    "status": _array(_string(enum=sorted(STATUS_VALUES)), min_items=1),
}, required=[
    "coverage_ref", "metric", "type", "scope", "name", "full_name",
    "file", "line", "compile_time", "report_time", "status",
])

EXCLUSION_LOAD_ITEM = _object({
    "path": _string(min_length=1),
    "status": {"const": "loaded"},
}, required=["path", "status"])

EXCLUSION_SET_ITEM = _object({
    "coverage_ref": {"anyOf": [_string(min_length=1), {"type": "null"}]},
    "status": _string(enum=[
        "changed",
        "already_in_state",
        "immutable_compile_time",
        "failed",
        "invalid",
    ]),
    "before": _bool(),
    "after": _bool(),
    "match_count": _integer(0),
    "errors": _array(_object({
        "field": {"anyOf": [_string(min_length=1), {"type": "null"}]},
        "code": _string(min_length=1),
        "message": _string(min_length=1),
    })),
    "note": _string(min_length=1),
    "gap_id": _string(min_length=1),
    "metric": _string(enum=["line", "condition", "branch", "toggle", "fsm", "assert", "functional"]),
    "target_count": _integer(0),
    "error": NULLABLE_STRING,
    "reason": _string(min_length=1),
    "metadata_status": _string(enum=["created", "updated", "unchanged"]),
}, required=["coverage_ref", "status"])

CONTAINER_SET_ITEM = deepcopy(EXCLUSION_SET_ITEM)


def _container_action_args(action: str) -> Json:
    adding = action.endswith(".add")
    if ".instance." in action:
        item_props: Json = {
            "scope": _string(min_length=1),
            "recursive": _bool(),
        }
        required = ["scope"]
    else:
        item_props = {
            "target_kind": _string(enum=["covergroup", "coverpoint", "cross"]),
            "scope": _string(min_length=1),
            "covergroup": _string(min_length=1),
            "item": _string(),
        }
        required = ["target_kind", "scope", "covergroup"]
    if adding:
        item_props["reason"] = _string(min_length=1)
        required.append("reason")
    return _args({
        "items": _array(_object(item_props, required=required), min_items=1, max_items=10_000),
        "test": {"const": "merged"},
    }, required=["items"])

EXCLUSION_UNLOAD_ITEM = _object({
    "before_count": _integer(0),
    "after_count": _integer(0),
    "status": {"const": "changed"},
}, required=["before_count", "after_count", "status"])

LINE_UPDATE = _object({
    "old_line": _integer(1),
    "new_line": _integer(1),
}, required=["old_line", "new_line"])

CSV_WORKFLOW_ITEM = _object({
    "coverage_kind": _string(enum=["code", "functional", "assertion", "container"]),
    "path": _string(min_length=1),
    "group_count": _integer(0),
    "record_count": _integer(0),
    "source_file": _string(min_length=1),
    "current_commit": NULLABLE_STRING,
    "csv_line": _integer(1),
    "row": _integer(1),
    "status": _string(min_length=1),
    "validity": _string(enum=[
        "still_valid",
        "now_covered",
        "coverage_object_missing",
        "ambiguous",
    ]),
    "error_type": _string(enum=["CSV_FORMAT", "SELECTOR_FORMAT", "OBJECT_NOT_FOUND"]),
    "field": NULLABLE_STRING,
    "message": _string(min_length=1),
    "note": _string(min_length=1),
    "match_count": _integer(0),
    "reason": _string(min_length=1),
    "coverage_refs": _array(_string(min_length=1)),
    "action": _string(min_length=1),
    "automatic": _bool(),
}, required=["status"])

ANNOTATION = _object({
    "metric": NULLABLE_STRING,
    "type": NULLABLE_STRING,
    "name": NULLABLE_STRING,
    "full_name": NULLABLE_STRING,
    "covered": NULLABLE_INTEGER,
    "coverable": NULLABLE_INTEGER,
    "missing": NULLABLE_INTEGER,
    "status": _array(_string(enum=sorted(STATUS_VALUES)), min_items=1),
    "file": NULLABLE_NONEMPTY_STRING,
    "line": NULLABLE_POSITIVE_INTEGER,
    "branch": SCALAR,
    "branch_bin": SCALAR,
    "branch_terms": SCALAR,
    "condition": SCALAR,
    "condition_bin": SCALAR,
    "condition_terms": SCALAR,
    "toggle_signal": SCALAR,
    "toggle_bit": SCALAR,
    "toggle_transition": SCALAR,
    "assert_kind": SCALAR,
    "assert_object": SCALAR,
}, required=[
    "metric", "type", "name", "full_name", "covered", "coverable", "missing",
    "status", "file", "line",
])

ASSERT_SUMMARY_ITEM = _object({
    "name": NULLABLE_STRING,
    "full_name": NULLABLE_STRING,
    **COVERAGE_SCORE_PROPS,
    "status": _array(_string(enum=sorted(STATUS_VALUES)), min_items=1),
    "attempts": _integer(0),
    "real_successes": _integer(0),
    "without_attempts": _integer(0),
}, required=[
    "name", "full_name", *COVERAGE_SCORE_PROPS, "status", "attempts",
    "real_successes", "without_attempts",
])


def _items_data(item: Json, *, filters_action: str | None = None) -> Json:
    props: Json = {"items": _array(item)}
    required = ["items"]
    if filters_action is not None:
        props["filters"] = _filters(filters_action)
        required.insert(0, "filters")
    return _object(props, required=required)


def _query_summary(extra: Json | None = None) -> Json:
    return _completeness_summary(extra)


def _csv_workflow_args(action: str) -> Json:
    props: Json = {"directory": _string(min_length=1)}
    if action in {
        "exclude.csv.validate",
        "exclude.csv.apply",
        "exclude.csv.compile",
    }:
        props["test"] = {"const": "merged"}
    if action == "exclude.csv.compile":
        props["output_directory"] = _string(min_length=1)
        props["allow_absolute_path"] = _bool()
    if action == "exclude.csv.export":
        props["allow_absolute_path"] = _bool()
    if action == "exclude.csv.format":
        props["write"] = _bool()
        props["allow_absolute_path"] = _bool()
    return _args(props, required=["directory"])


_BUILT_SCHEMAS: Dict[str, Json] = {
    "actions": _schema_entry(
        "actions",
        _request("actions"),
        _completeness_summary(),
        _items_data(ACTION_ITEM),
    ),
    "schema": _schema_entry(
        "schema",
        _request(
            "schema",
            args=_args({
                "action": _string(min_length=1),
                "kind": _string(enum=["request", "response"]),
            }, required=["action"]),
            require_args=True,
        ),
        _completeness_summary(),
        _object(
            {"schema": SCHEMA_NODE},
            required=["schema"],
        ),
    ),
    "session.open": _schema_entry(
        "session.open",
        _request(
            "session.open",
            target=_target({
                "vdb": _string(min_length=1),
                "run_manifest": _string(min_length=1),
            }, required=["vdb"]),
            args=_args({
                "name": _string(min_length=1),
                "exclusion_policy": _string(enum=["default", "strict"]),
                "cache_dir": _string(min_length=1),
            }, required=["name"]),
            require_target=True,
            require_args=True,
        ),
        _completeness_summary(),
        _object({
            "session": SESSION,
            "resource_snapshot": RESOURCE_SNAPSHOT,
        }, required=["session", "resource_snapshot"]),
    ),
    "session.status": _schema_entry(
        "session.status",
        _request("session.status", target=SESSION_TARGET, require_target=True),
        _completeness_summary(),
        _object({
            "session": SESSION,
            "cached_indexes": _object({
                "state": _string(enum=["lazy", "ready"]),
                "key": NULLABLE_STRING,
                "hit": {"oneOf": [_bool(), {"type": "null"}]},
                "urg_execution": {"oneOf": [
                    _object({
                        "backend": _string(enum=["direct", "lsf", "slurm", "injected"]),
                        "submitted": _bool(),
                        "status": _string(min_length=1),
                        "queue": NULLABLE_STRING,
                        "resource": NULLABLE_STRING,
                        "job_name": NULLABLE_STRING,
                        "job_id": NULLABLE_STRING,
                        "exit_status": {"oneOf": [_integer(), {"type": "null"}]},
                    }, required=[
                        "backend", "submitted", "status", "queue", "resource",
                        "job_name", "job_id", "exit_status",
                    ]),
                    {"type": "null"},
                ]},
            }, required=["state", "key", "hit", "urg_execution"]),
        }, required=["session", "cached_indexes"]),
    ),
    "session.close": _schema_entry(
        "session.close",
        _request(
            "session.close",
            target=SESSION_TARGET,
            args=_args({"confirm_discard_reasons": _bool()}),
            require_target=True,
        ),
        _completeness_summary({
            "reasons_discarded": _bool(),
            "discarded_reason_count": _integer(0),
        }),
        _object({"session": SESSION}, required=["session"]),
    ),
    "tests.list": _schema_entry(
        "tests.list",
        _request(
            "tests.list",
            target=SESSION_TARGET,
            args=_args({
                "query": _query("tests.list"),
                "limits": _limits(),
            }),
            require_target=True,
        ),
        _query_summary({"session_id": _string(min_length=1)}),
        _items_data(TEST_ITEM, filters_action="tests.list"),
    ),
    "metrics.list": _schema_entry(
        "metrics.list",
        _request(
            "metrics.list",
            target=SESSION_TARGET,
            args=_args({
                "scope": _string(min_length=1),
                "limits": _limits(),
            }),
            require_target=True,
        ),
        _query_summary({
            "session_id": _string(min_length=1),
            "scope": NULLABLE_STRING,
            "test": _string(min_length=1),
        }),
        _items_data(METRIC_ITEM),
    ),
    "scope.summary": _schema_entry(
        "scope.summary",
        _request(
            "scope.summary",
            target=SESSION_TARGET,
            args=_args(_coverage_query_props("scope.summary")),
            require_target=True,
        ),
        _query_summary({
            "session_id": _string(min_length=1),
            "scope": NULLABLE_STRING,
            "test": _string(min_length=1),
        }),
        _items_data(SCOPE_SUMMARY_ITEM, filters_action="scope.summary"),
    ),
    "scope.children": _schema_entry(
        "scope.children",
        _request(
            "scope.children",
            target=SESSION_TARGET,
            args=_args({
                **_coverage_query_props("scope.children"),
                "recursive": _bool(),
            }),
            require_target=True,
        ),
        _query_summary({
            "session_id": _string(min_length=1),
            "scope": NULLABLE_STRING,
            "test": _string(min_length=1),
        }),
        _items_data(SCOPE_BRIEF_ITEM, filters_action="scope.children"),
    ),
    "scope.search": _schema_entry(
        "scope.search",
        _request(
            "scope.search",
            target=SESSION_TARGET,
            args=_args(_coverage_query_props("scope.search")),
            require_target=True,
        ),
        _query_summary({
            "session_id": _string(min_length=1),
            "scope": NULLABLE_STRING,
            "test": _string(min_length=1),
        }),
        _items_data(SCOPE_BRIEF_ITEM, filters_action="scope.search"),
    ),
    "code_coverage.summary": _schema_entry(
        "code_coverage.summary",
        _request(
            "code_coverage.summary",
            target=SESSION_TARGET,
            args=_args({
                **_coverage_query_props(
                    "code_coverage.summary",
                    metrics=CODE_METRICS,
                ),
                "group_by": _string(enum=["metric", "scope"]),
            }),
            require_target=True,
        ),
        _query_summary({
            "session_id": _string(min_length=1),
            "scope": NULLABLE_STRING,
            "test": _string(min_length=1),
            "metrics": _string_array(CODE_METRICS, min_items=1),
        }),
        _items_data(
            CODE_SUMMARY_ITEM,
            filters_action="code_coverage.summary",
        ),
    ),
    "functional_coverage.summary": _schema_entry(
        "functional_coverage.summary",
        _request(
            "functional_coverage.summary",
            target=SESSION_TARGET,
            args=_args({
                **_query_props("functional_coverage.summary"),
                "scope": _string(min_length=1),
                "group_by": _string(enum=FUNCTIONAL_LEVELS),
            }),
            require_target=True,
        ),
        _query_summary({
            "session_id": _string(min_length=1),
            "test": _string(min_length=1),
        }),
        _items_data(
            FUNCTIONAL_SUMMARY_ITEM,
            filters_action="functional_coverage.summary",
        ),
    ),
    "assert.summary": _schema_entry(
        "assert.summary",
        _request(
            "assert.summary",
            target=SESSION_TARGET,
            args=_args({
                "query": _query("assert.summary"),
                "limits": _limits(),
                "sort": _sort("assert.summary"),
                "scope": _string(min_length=1),
            }),
            require_target=True,
        ),
        _query_summary({
            "session_id": _string(min_length=1),
            "scope": NULLABLE_STRING,
            "test": _string(min_length=1),
        }),
        _items_data(ASSERT_SUMMARY_ITEM, filters_action="assert.summary"),
    ),
    "export.code_coverage": _schema_entry(
        "export.code_coverage",
        _request(
            "export.code_coverage",
            target=SESSION_TARGET,
            args=_args({
                "scopes": _array(
                    _string(min_length=1), min_items=1,
                    max_items=MAX_EXPORT_SCOPES,
                ),
                "metrics": _array(
                    _string(enum=["line", "condition", "branch", "toggle", "fsm"]),
                    min_items=1,
                    max_items=5,
                ),
                "output": _export_output(),
            }, required=["scopes", "output"]),
            require_target=True,
            require_args=True,
        ),
        _completeness_summary({
            "session_id": _string(min_length=1),
            "scopes": _string_array(),
            "metrics": _string_array(),
            "output_mode": {"const": "file"},
            "output_dir": _string(min_length=1),
            "artifact_format": {"const": "xcov_code_coverage_bundle.v2"},
        }),
        _items_data(_object({
            "scope": _string(min_length=1),
            "directory": _string(min_length=1),
            "navigation": _object({
                "json": _string(min_length=1),
                "xout": _string(min_length=1),
            }, required=["json", "xout"]),
            "metrics": _array(_object({
                "metric": _string(enum=["line", "condition", "branch", "toggle", "fsm"]),
                "json": _string(min_length=1),
                "xout": _string(min_length=1),
                "raw": _string(min_length=1),
            }, required=["metric", "json", "xout", "raw"])),
        }, required=["scope", "directory", "navigation", "metrics"])),
    ),
    "export.functional_coverage": _schema_entry(
        "export.functional_coverage",
        _request(
            "export.functional_coverage",
            target=SESSION_TARGET,
            args=_args({
                "scope": _string(min_length=1),
                "output": _export_output(),
            }, required=["output"]),
            require_target=True,
            require_args=True,
        ),
        _completeness_summary({
            "session_id": _string(min_length=1),
            "scope": NULLABLE_STRING,
            "output_mode": {"const": "file"},
            "output_dir": _string(min_length=1),
            "artifact_format": {"const": "urg_text"},
            "note": _string(min_length=1),
        }),
        _object({
            "structured": _object({
                "metric": {"const": "functional"},
                "json": _string(min_length=1),
                "xout": _string(min_length=1),
                "gap_count": _integer(minimum=0),
            }, required=["metric", "json", "xout", "gap_count"]),
        }, required=["structured"]),
    ),
    "export.assert": _schema_entry(
        "export.assert",
        _request(
            "export.assert",
            target=SESSION_TARGET,
            args=_args({
                "scope": _string(min_length=1),
                "output": _export_output(),
            }, required=["output"]),
            require_target=True,
            require_args=True,
        ),
        _completeness_summary({
            "session_id": _string(min_length=1),
            "scope": NULLABLE_STRING,
            "output_mode": {"const": "file"},
            "output_dir": _string(min_length=1),
            "artifact_format": {"const": "urg_text"},
            "note": _string(min_length=1),
        }),
        _object({
            "structured": _object({
                "metric": {"const": "assert"},
                "json": _string(min_length=1),
                "xout": _string(min_length=1),
                "gap_count": _integer(minimum=0),
            }, required=["metric", "json", "xout", "gap_count"]),
        }, required=["structured"]),
    ),
    "exclude.load": _schema_entry(
        "exclude.load",
        _request(
            "exclude.load",
            target=SESSION_TARGET,
            args=_args({
                "paths": _array(_string(min_length=1), min_items=1, max_items=256),
                "allow_absolute_path": _bool(),
                "test": {"const": "merged"},
            }, required=["paths"]),
            require_target=True,
            require_args=True,
        ),
        _completeness_summary(),
        _items_data(EXCLUSION_LOAD_ITEM),
    ),
    "exclude.add": _schema_entry(
        "exclude.add",
        _request(
            "exclude.add",
            target=SESSION_TARGET,
            args=_args({
                "coverage_refs": _array(_object({
                    "coverage_ref": _string(min_length=1),
                    "reason": _string(min_length=1),
                }, required=["coverage_ref", "reason"]), min_items=1, max_items=10_000),
                "exports": _array(_object({
                    "path": _string(min_length=1),
                    "items": _array(_object({
                        "gap_id": _string(min_length=1),
                        "reason": _string(min_length=1),
                    }, required=["gap_id", "reason"]), min_items=1, max_items=10_000),
                }, required=["path", "items"]), min_items=1, max_items=256),
                "test": {"const": "merged"},
            }),
            require_target=True,
            require_args=True,
        ),
        _completeness_summary({
            "result": _string(enum=["success", "partial_success"]),
            "atomic": _bool(),
            "transaction_committed": _bool(),
            "requested_gap_count": _integer(0),
            "successful_gap_count": _integer(0),
            "failed_gap_count": _integer(0),
            "applied_gap_count": _integer(0),
            "applied_target_count": _integer(0),
        }),
        _items_data(EXCLUSION_SET_ITEM),
    ),
    "exclude.remove": _schema_entry(
        "exclude.remove",
        _request(
            "exclude.remove",
            target=SESSION_TARGET,
            args=_args({
                "coverage_refs": _array(_string(min_length=1), min_items=1, max_items=10_000),
                "test": {"const": "merged"},
            }),
            require_target=True,
            require_args=True,
        ),
        _completeness_summary(),
        _items_data(EXCLUSION_SET_ITEM),
    ),
    **{
        action: _schema_entry(
            action,
            _request(
                action, target=SESSION_TARGET, args=_container_action_args(action),
                require_target=True, require_args=True,
            ),
            _completeness_summary({
                "atomic": _bool(), "transaction_committed": _bool(),
                "requested_count": _integer(0), "expanded_target_count": _integer(0),
                "changed_count": _integer(0), "already_in_state_count": _integer(0),
            }),
            _items_data(CONTAINER_SET_ITEM),
        )
        for action in (
            "exclude.instance.add", "exclude.instance.remove",
            "exclude.functional.add", "exclude.functional.remove",
        )
    },
    "export.exclude": _schema_entry(
        "export.exclude",
        _request(
            "export.exclude",
            target=SESSION_TARGET,
            args=_args({
                "test": {"const": "merged"},
                "output": _export_output(),
            }, required=["output"]),
            require_target=True,
            require_args=True,
        ),
        _completeness_summary({
            "session_id": _string(min_length=1),
            "test": {"const": "merged"},
            "output_mode": {"const": "file"},
            "output_path": _string(min_length=1),
            "artifact_format": {"const": "el"},
            "native_entry_count_known": {"const": False},
            "session_reason_record_count": _integer(0),
            "loaded_el_file_count": _integer(0),
        }),
        _object(),
    ),
    "exclude.unload_all": _schema_entry(
        "exclude.unload_all",
        _request(
            "exclude.unload_all",
            target=SESSION_TARGET,
            args=_args({
                "test": {"const": "merged"},
                "confirm": _bool(),
            }, required=["confirm"]),
            require_target=True,
            require_args=True,
        ),
        _completeness_summary(),
        _items_data(EXCLUSION_UNLOAD_ITEM),
    ),
    **{
        action: _schema_entry(
            action,
            _request(
                action,
                target=SESSION_TARGET if action in {
                    "exclude.csv.validate",
                    "exclude.csv.apply",
                    "exclude.csv.compile",
                    "exclude.csv.export",
                } else _target(),
                args=_csv_workflow_args(action),
                require_args=True,
                require_target=action in {
                    "exclude.csv.validate",
                    "exclude.csv.apply",
                    "exclude.csv.compile",
                    "exclude.csv.export",
                },
            ),
            _completeness_summary({
                "exported_session_record_count": _integer(0),
                "added_record_count": _integer(0),
                "unexportable_session_record_count": _integer(0),
                "el_reason_unknown": _bool(),
            } if action == "exclude.csv.export" else None),
            _items_data(
                EXCLUSION_SET_ITEM
                if action == "exclude.csv.apply"
                else CSV_WORKFLOW_ITEM
            ),
        )
        for action in (
            "exclude.csv.validate",
            "exclude.csv.apply",
            "exclude.csv.compile",
            "exclude.csv.format",
            "exclude.csv.export",
        )
    },
}


class SchemaValidationError(ValueError):
    def __init__(self, path: str, message: str, **meta: Any) -> None:
        super().__init__(f"{path}: {message}")
        self.path = path
        self.message = message
        self.meta = meta


def _child_path(path: str, key: str) -> str:
    if key and (key[0].isalpha() or key[0] == "_") and all(
        ch.isalnum() or ch == "_" for ch in key
    ):
        return f"{path}.{key}"
    return f"{path}[{json.dumps(key, ensure_ascii=False)}]"


def _json_compact(value: Any) -> str:
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"))


def _describe_schema(schema: Json) -> str:
    if "const" in schema:
        return f"equal to {_json_compact(schema['const'])}"
    if "enum" in schema:
        return f"one of {_json_compact(schema['enum'])}"
    declared = schema.get("type")
    if isinstance(declared, list):
        base = " or ".join(str(item) for item in declared)
    elif declared is not None:
        base = str(declared)
    else:
        base = "valid value"
    constraints = []
    if "minimum" in schema:
        constraints.append(f">= {schema['minimum']}")
    if "maximum" in schema:
        constraints.append(f"<= {schema['maximum']}")
    if "minLength" in schema:
        constraints.append(f"length >= {schema['minLength']}")
    if "maxLength" in schema:
        constraints.append(f"length <= {schema['maxLength']}")
    if "minItems" in schema:
        constraints.append(f"at least {schema['minItems']} items")
    if constraints:
        return " ".join([base, *constraints])
    return base


def _closest_property(value: str, properties: dict[str, Any]) -> str:
    def distance(a: str, b: str) -> int:
        prev = list(range(len(b) + 1))
        for i, ca in enumerate(a, 1):
            cur = [i]
            for j, cb in enumerate(b, 1):
                cur.append(min(prev[j] + 1, cur[j - 1] + 1,
                               prev[j - 1] + (ca != cb)))
            prev = cur
        return prev[-1]
    best = ""
    best_distance = 4
    for key in properties:
        if key == value:
            continue
        d = distance(value, key)
        if d < best_distance:
            best, best_distance = key, d
    return best


def _value_type(value: Any) -> str:
    if value is None:
        return "null"
    if isinstance(value, bool):
        return "boolean"
    if isinstance(value, int):
        return "integer"
    if isinstance(value, float):
        return "number"
    if isinstance(value, str):
        return "string"
    if isinstance(value, list):
        return "array"
    if isinstance(value, dict):
        return "object"
    return "unknown"


def _validation_meta(exc: "SchemaValidationError") -> Dict[str, Any]:
    meta = dict(exc.meta)
    if "received" in meta:
        value = meta["received"]
        if not (value is None or isinstance(value, (str, int, float, bool))):
            meta.pop("received", None)
    return meta


def _is_type(value: Any, expected: str) -> bool:
    if expected == "object":
        return isinstance(value, dict)
    if expected == "array":
        return isinstance(value, list)
    if expected == "string":
        return isinstance(value, str)
    if expected == "boolean":
        return isinstance(value, bool)
    if expected == "integer":
        return isinstance(value, int) and not isinstance(value, bool)
    if expected == "number":
        return isinstance(value, (int, float)) and not isinstance(value, bool)
    if expected == "null":
        return value is None
    return False


_SCHEMA_NODE_KEYWORDS = {
    "type",
    "const",
    "enum",
    "description",
    "minimum",
    "maximum",
    "minLength",
    "maxLength",
    "minItems",
    "maxItems",
    "pattern",
    "properties",
    "additionalProperties",
    "required",
    "items",
    "anyOf",
    "oneOf",
    "x-schema-node",
    "x-json-value",
    "x-correct-example",
    "x-error-schema",
}
_SCHEMA_NODE_TYPES = {
    "object",
    "array",
    "string",
    "boolean",
    "integer",
    "number",
    "null",
}


def _validate_schema_node(value: Any, path: str) -> None:
    if not isinstance(value, dict) or not value:
        raise SchemaValidationError(path, "must be a non-empty schema object")
    unknown = sorted(set(value) - _SCHEMA_NODE_KEYWORDS)
    if unknown:
        raise SchemaValidationError(
            path,
            f"contains unsupported schema keywords {unknown!r}",
        )

    if "x-schema-node" in value:
        if value != SCHEMA_NODE:
            raise SchemaValidationError(
                path,
                "x-schema-node must be the exact declared dynamic schema node",
            )
        return
    if "x-json-value" in value:
        if value != {"x-json-value": True}:
            raise SchemaValidationError(
                path, "x-json-value must be the exact JSON-value node"
            )
        return

    declared_type = value.get("type")
    declared_types: List[str] = []
    if declared_type is not None:
        declared_types = (
            [declared_type]
            if isinstance(declared_type, str)
            else declared_type
        )
        if (
            not isinstance(declared_types, list)
            or not declared_types
            or any(item not in _SCHEMA_NODE_TYPES for item in declared_types)
            or len(set(declared_types)) != len(declared_types)
        ):
            raise SchemaValidationError(path, "contains an invalid type declaration")
    declared_type_set = set(declared_types)

    properties = value.get("properties")
    if properties is not None:
        if not isinstance(properties, dict):
            raise SchemaValidationError(path, "properties must be an object")
        for name, child in properties.items():
            if not isinstance(name, str) or not name:
                raise SchemaValidationError(path, "property names must be non-empty strings")
            _validate_schema_node(child, f"{path}.properties.{name}")

    if "object" in declared_type_set or properties is not None:
        if properties is not None and "object" not in declared_type_set:
            raise SchemaValidationError(path, "properties requires type=object")
        if value.get("additionalProperties") is not False:
            raise SchemaValidationError(
                path,
                "object schemas must declare additionalProperties=false",
            )
    elif "additionalProperties" in value:
        raise SchemaValidationError(
            path,
            "additionalProperties is only valid for object schemas",
        )

    required = value.get("required")
    if required is not None:
        if (
            not isinstance(required, list)
            or not required
            or any(not isinstance(item, str) or not item for item in required)
            or len(set(required)) != len(required)
        ):
            raise SchemaValidationError(path, "required must be a unique string list")
        if not isinstance(properties, dict) or not set(required) <= set(properties):
            raise SchemaValidationError(
                path,
                "required entries must name declared properties",
            )

    if "array" in declared_type_set and "items" not in value:
        raise SchemaValidationError(path, "array schemas must declare items")
    if "items" in value:
        if "array" not in declared_type_set:
            raise SchemaValidationError(path, "items requires type=array")
        _validate_schema_node(value["items"], f"{path}.items")

    for keyword in ("anyOf", "oneOf"):
        if keyword not in value:
            continue
        variants = value[keyword]
        if not isinstance(variants, list) or not variants:
            raise SchemaValidationError(path, f"{keyword} must be a non-empty list")
        for index, child in enumerate(variants):
            _validate_schema_node(child, f"{path}.{keyword}[{index}]")

    enum = value.get("enum")
    if enum is not None and (not isinstance(enum, list) or not enum):
        raise SchemaValidationError(path, "enum must be a non-empty list")

    for keyword in ("minimum", "maximum"):
        if keyword in value and (
            not isinstance(value[keyword], (int, float))
            or isinstance(value[keyword], bool)
            or not math.isfinite(float(value[keyword]))
        ):
            raise SchemaValidationError(path, f"{keyword} must be numeric")
    if (
        "minimum" in value
        and "maximum" in value
        and value["minimum"] > value["maximum"]
    ):
        raise SchemaValidationError(path, "minimum must not exceed maximum")

    for keyword in ("minLength", "maxLength", "minItems", "maxItems"):
        if keyword in value and (
            not isinstance(value[keyword], int)
            or isinstance(value[keyword], bool)
            or value[keyword] < 0
        ):
            raise SchemaValidationError(
                path,
                f"{keyword} must be a non-negative integer",
            )
    if (
        "minLength" in value
        and "maxLength" in value
        and value["minLength"] > value["maxLength"]
    ):
        raise SchemaValidationError(path, "minLength must not exceed maxLength")
    if (
        "minItems" in value
        and "maxItems" in value
        and value["minItems"] > value["maxItems"]
    ):
        raise SchemaValidationError(path, "minItems must not exceed maxItems")
    if "pattern" in value:
        pattern = value["pattern"]
        if not isinstance(pattern, str):
            raise SchemaValidationError(path, "pattern must be a string")
        try:
            re.compile(pattern)
        except re.error as exc:
            raise SchemaValidationError(path, f"pattern is invalid: {exc}") from exc


def _validate(value: Any, schema: Json, path: str = "$") -> None:
    if not schema:
        raise SchemaValidationError(path, "validator received an empty schema")
    if schema.get("x-schema-node") is True:
        _validate_schema_node(value, path)
        return
    if schema.get("x-json-value") is True:
        return
    if "oneOf" in schema:
        matches = 0
        failures: List[SchemaValidationError] = []
        for candidate in schema["oneOf"]:
            try:
                _validate(value, candidate, path)
                matches += 1
            except SchemaValidationError as exc:
                failures.append(exc)
        if matches != 1:
            if matches > 1:
                raise SchemaValidationError(
                    path,
                    "value matches more than one mutually exclusive alternative",
                    expected="exactly one alternative",
                )
            best = min(failures, key=lambda item: len(item.message)) if failures else None
            if best is not None and len(failures) > 0:
                raise best
            raise SchemaValidationError(
                path,
                "value does not match an allowed form",
                expected="one of the allowed forms",
            )
        return
    if "anyOf" in schema:
        failures = []
        for candidate in schema["anyOf"]:
            try:
                _validate(value, candidate, path)
                return
            except SchemaValidationError as exc:
                failures.append(exc)
        variants = schema["anyOf"]
        nullable = any(isinstance(v, dict) and v.get("type") == "null" for v in variants)
        non_null = [v for v in variants if not (isinstance(v, dict) and v.get("type") == "null")]
        descriptions = [_describe_schema(v) for v in non_null if isinstance(v, dict)]
        if nullable and descriptions:
            message = "must be null or " + " or ".join(descriptions)
        else:
            message = "must match one of: " + "; ".join(
                _describe_schema(v) for v in variants if isinstance(v, dict)
            )
        raise SchemaValidationError(path, message, expected=message)
    expected = schema.get("type")
    if expected is not None:
        expected_types = [expected] if isinstance(expected, str) else list(expected)
        if not any(_is_type(value, item) for item in expected_types):
            type_text = " or ".join(str(item) for item in expected_types)
            raise SchemaValidationError(
                path,
                f"expected type {type_text}",
                expected=f"type {type_text}",
                received_type=_value_type(value),
                received=value,
            )
    if "const" in schema:
        expected_const = schema["const"]
        if type(value) is not type(expected_const) or value != expected_const:
            raise SchemaValidationError(
                path,
                f"must be {_json_compact(expected_const)}",
                expected=f"equal to {_json_compact(expected_const)}",
                received_type=_value_type(value),
                received=value,
            )
    if "enum" in schema and not any(
        type(value) is type(candidate) and value == candidate
        for candidate in schema["enum"]
    ):
        raise SchemaValidationError(
            path,
            f"must be one of {_json_compact(schema['enum'])}",
            expected=f"one of {_json_compact(schema['enum'])}",
            available_values=list(schema["enum"]),
            received_type=_value_type(value),
            received=value,
        )
    if (
        isinstance(value, float)
        and not math.isfinite(value)
    ):
        raise SchemaValidationError(path, "must be a finite JSON number")
    if isinstance(value, dict) and (
        expected == "object" or "properties" in schema or "additionalProperties" in schema
    ):
        properties = schema.get("properties", {})
        missing = [key for key in schema.get("required", []) if key not in value]
        unknown = [key for key in value if key not in properties]
        additional = schema.get("additionalProperties", False)
        if additional is False and unknown:
            key = unknown[0]
            suggestion = _closest_property(key, properties)
            message = f"unknown property {_json_compact(key)}"
            if suggestion:
                message += f"; did you mean {_json_compact(suggestion)}?"
            if missing:
                message += f"; missing required property {_json_compact(missing[0])}"
            raise SchemaValidationError(
                _child_path(path, key),
                message,
                expected="no additional properties allowed",
                received_type=_value_type(value[key]),
                received=value[key],
                **(({"did_you_mean": suggestion} if suggestion else {})),
                **(({"missing": missing} if missing else {})),
            )
        if missing:
            key = missing[0]
            raise SchemaValidationError(
                _child_path(path, key),
                f"missing required property {_json_compact(key)}",
                expected=f"property {key} is required",
                received_type="missing",
            )
        for key, item in value.items():
            child_path = _child_path(path, key)
            if key in properties:
                _validate(item, properties[key], child_path)
                continue
            additional = schema.get("additionalProperties", False)
            if additional is False:
                raise SchemaValidationError(
                    child_path, f"unknown property {_json_compact(key)}",
                    expected="no additional properties allowed",
                )
    if isinstance(value, list) and "items" in schema:
        for index, item in enumerate(value):
            _validate(item, schema["items"], f"{path}[{index}]")
        if "minItems" in schema and len(value) < schema["minItems"]:
            raise SchemaValidationError(path, f"requires at least {schema['minItems']} items")
        if "maxItems" in schema and len(value) > schema["maxItems"]:
            raise SchemaValidationError(path, f"requires at most {schema['maxItems']} items")
    if isinstance(value, str) and "minLength" in schema and len(value) < schema["minLength"]:
        raise SchemaValidationError(path, f"requires length >= {schema['minLength']}")
    if isinstance(value, str) and "maxLength" in schema and len(value) > schema["maxLength"]:
        raise SchemaValidationError(path, f"requires length <= {schema['maxLength']}")
    if isinstance(value, str) and "pattern" in schema:
        if re.search(schema["pattern"], value) is None:
            raise SchemaValidationError(
                path,
                f"must match pattern {schema['pattern']!r}",
            )
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        if "minimum" in schema and value < schema["minimum"]:
            raise SchemaValidationError(path, f"must be >= {schema['minimum']}")
        if "maximum" in schema and value > schema["maximum"]:
            raise SchemaValidationError(path, f"must be <= {schema['maximum']}")


def validate_request(req: Json) -> None:
    action = req.get("action")
    if not isinstance(action, str) or not action:
        raise XcovError("SCHEMA_INVALID", "action is required", path="$.action")
    entry = SCHEMAS.get(action)
    if entry is None:
        raise XcovError("UNKNOWN_ACTION", "unknown action", action=action)
    try:
        _validate(req, entry["request"])
        if action in {"exclude.functional.add", "exclude.functional.remove"}:
            for index, item in enumerate(req["args"]["items"]):
                kind = item["target_kind"]
                selected = item.get("item", "")
                if kind == "covergroup" and selected:
                    raise SchemaValidationError(
                        f"$.args.items[{index}].item", "covergroup item must be empty",
                    )
                if kind in {"coverpoint", "cross"} and not selected:
                    raise SchemaValidationError(
                        f"$.args.items[{index}].item", f"{kind} item is required",
                    )
    except SchemaValidationError as exc:
        raise XcovError(
            "SCHEMA_INVALID", exc.message, path=exc.path,
            error_layer="schema", recoverable=True, **_validation_meta(exc)
        ) from exc


def validate_run_manifest_document(document: Any) -> Json:
    """Validate and isolate one strict xcov run-manifest input document."""
    _validate(document, RUN_MANIFEST_INPUT, "$")
    return deepcopy(document)


def validate_stdio_request(req: Json) -> None:
    if req.get("action") == "stdio.quit":
        schema = STDIO_QUIT_REQUEST
    else:
        action = req.get("action")
        entry = SCHEMAS.get(action) if isinstance(action, str) else None
        if entry is None:
            if (
                not isinstance(req.get("request_id"), str)
                or not req["request_id"]
            ):
                raise XcovError(
                    "SCHEMA_INVALID",
                    "stdio request_id is required",
                    path="$.request_id",
                )
            return
        schema = deepcopy(entry["request"])
        required = schema.setdefault("required", [])
        if "request_id" not in required:
            required.append("request_id")
    try:
        _validate(req, schema)
    except SchemaValidationError as exc:
        raise XcovError(
            "SCHEMA_INVALID", exc.message, path=exc.path,
            error_layer="schema", recoverable=True, **_validation_meta(exc)
        ) from exc


def validate_response(action: str, rsp: Json) -> None:
    is_error = isinstance(rsp, dict) and rsp.get("ok") is False
    if is_error:
        schema = ERROR_RESPONSE
    else:
        entry = SCHEMAS.get(action)
        schema = entry["response"] if entry is not None else ERROR_RESPONSE
    try:
        _validate(rsp, schema)
        if is_error and action in SCHEMAS and rsp.get("action") != action:
            raise SchemaValidationError(
                "$.action",
                f"must be {_json_compact(action)}",
                expected=f"equal to {_json_compact(action)}",
                received_type=_value_type(rsp.get("action")),
                received=rsp.get("action"),
            )
        _validate_response_semantics(rsp)
    except SchemaValidationError as exc:
        raise XcovError("RESPONSE_SCHEMA_INVALID", exc.message, path=exc.path) from exc


def _validate_response_semantics(rsp: Json) -> None:
    summary = rsp["summary"]
    total_count = summary["total_count"]
    returned_count = summary["returned_count"]
    response_truncated = summary["response_truncated"]
    truncation_scopes = summary["truncation_scopes"]

    if returned_count > total_count:
        raise SchemaValidationError(
            "$.summary.returned_count",
            "must not exceed summary.total_count",
        )
    if response_truncated and returned_count >= total_count:
        raise SchemaValidationError(
            "$.summary.response_truncated",
            "requires returned_count < total_count",
        )
    if response_truncated and not truncation_scopes:
        raise SchemaValidationError(
            "$.summary.truncation_scopes",
            "must identify every truncated response scope",
        )
    if not response_truncated and truncation_scopes:
        raise SchemaValidationError(
            "$.summary.truncation_scopes",
            "must be empty when response_truncated=false",
        )

    data = rsp["data"]
    if not rsp["ok"]:
        if total_count != 0 or returned_count != 0:
            raise SchemaValidationError(
                "$.summary",
                "error responses must report total_count=returned_count=0",
            )
        if data:
            raise SchemaValidationError(
                "$.data",
                "error responses must not publish success data",
            )
        return

    action = rsp["action"]
    if "items" in data:
        items = data["items"]
        if returned_count != len(items):
            raise SchemaValidationError(
                "$.summary.returned_count",
                "must equal the number of returned data.items",
            )
        expected_truncated = returned_count < total_count
        if response_truncated != expected_truncated:
            raise SchemaValidationError(
                "$.summary.response_truncated",
                "must state whether data.items omits analyzed items",
            )
        expected_scopes = ["data.items"] if expected_truncated else []
        if truncation_scopes != expected_scopes:
            raise SchemaValidationError(
                "$.summary.truncation_scopes",
                "must be exactly ['data.items'] when data.items is truncated",
            )
        return

    if action == "schema" or action in {
        "session.open",
        "session.status",
        "session.close",
    }:
        if total_count != 1 or returned_count != 1:
            raise SchemaValidationError(
                "$.summary",
                f"{action} must report exactly one returned object",
            )
        if response_truncated:
            raise SchemaValidationError(
                "$.summary.response_truncated",
                f"{action} cannot truncate its singleton object",
            )
        return

    if action == "export.code_coverage":
        items = data.get("items") if isinstance(data, dict) else None
        if not isinstance(items, list) or returned_count != len(items) or total_count != len(items):
            raise SchemaValidationError(
                "$.summary", "export.code_coverage counts must match data.items",
            )
        if response_truncated:
            raise SchemaValidationError(
                "$.summary.response_truncated", "export.code_coverage cannot be truncated",
            )
        return

    if action in {
        "export.functional_coverage",
        "export.assert",
        "export.exclude",
    }:
        if returned_count != 0 or response_truncated:
            raise SchemaValidationError(
                "$.summary",
                "export responses return no inline rows and cannot be response-truncated",
            )
        return

    raise SchemaValidationError(
        "$.data",
        f"action {action!r} has no completeness-to-data binding",
    )


def schema_for_action(action: str, kind: str = "request") -> Json:
    entry = SCHEMAS.get(action)
    if not entry:
        raise KeyError(action)
    if kind not in ("request", "response"):
        raise KeyError(kind)
    return deepcopy(entry[kind])


def schema_actions() -> List[str]:
    return sorted(SCHEMAS)


def stdio_control_actions() -> List[str]:
    """Return transport-control actions declared by the stdio request contract."""
    return [STDIO_QUIT_REQUEST["properties"]["action"]["const"]]


# --- canonical JSON schema loading ------------------------------------------
#
# The checked-in files under ``schemas_data/v1`` are the single source of truth
# shared by the Python and the C++ implementation.  The programmatic builders
# above are kept only so the export tool and parity tests can prove that the
# JSON files stay byte-for-byte equivalent to the original definitions.
import json as _json
from pathlib import Path as _Path

_SCHEMA_DATA_ROOT = _Path(__file__).resolve().parent / "schemas_data" / "v1"


def _read_schema_file(relative: str) -> Json:
    path = _SCHEMA_DATA_ROOT / relative
    try:
        text = path.read_text(encoding="utf-8")
    except OSError as exc:
        raise XcovError(
            "SCHEMA_DATA_MISSING",
            "canonical schema file is missing",
            path=str(path),
        ) from exc
    return _json.loads(text)


def _load_schemas_from_disk() -> Dict[str, Json]:
    return {
        action: {
            "request": _read_schema_file(f"actions/{action}.request.schema.json"),
            "response": _read_schema_file(f"actions/{action}.response.schema.json"),
        }
        for action in sorted(_BUILT_SCHEMAS)
    }


# Programmatic definitions retained for export/parity checks only.
BUILT_SCHEMAS = _BUILT_SCHEMAS
BUILT_RUN_MANIFEST_INPUT = RUN_MANIFEST_INPUT
BUILT_STDIO_QUIT_REQUEST = STDIO_QUIT_REQUEST
BUILT_ERROR_RESPONSE = _error_schema()

SCHEMAS = _load_schemas_from_disk()
RUN_MANIFEST_INPUT = _read_schema_file("internal/run_manifest.input.schema.json")
STDIO_QUIT_REQUEST = _read_schema_file("internal/stdio_quit.request.schema.json")
ERROR_RESPONSE = _read_schema_file("internal/error.response.schema.json")
