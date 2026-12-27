from __future__ import annotations

import pytest

from xcov.actions import Dispatcher
from xcov.errors import XcovError, error_response
from xcov.protocol import parse_request
from xcov.schemas import SCHEMAS, _validate


def test_invalid_json_error_is_structured() -> None:
    with pytest.raises(XcovError) as raised:
        parse_request("{bad")
    error = raised.value
    assert error.code == "INVALID_JSON"
    assert error.message == "invalid JSON request"
    assert isinstance(error.detail.get("line"), int) and error.detail["line"] >= 1
    assert isinstance(error.detail.get("column"), int) and error.detail["column"] >= 1
    assert error.detail.get("cause")
    response = error_response("", "req-unknown", error.code, error.message, **error.detail)
    payload = response["error"]
    assert payload["code"] == "INVALID_JSON"
    assert payload["detail.line"] >= 1
    assert payload["detail.column"] >= 1
    assert payload["detail.cause"]


def test_schema_errors_include_minimal_correct_example() -> None:
    response = Dispatcher().dispatch(
        {
            "api_version": "xcov.v1",
            "request_id": "req-schema-example",
            "action": "actions",
            "args": {"bogus": 1},
        }
    )
    assert response["ok"] is False
    error = response["error"]
    assert error["code"] == "SCHEMA_INVALID"
    assert error["detail.path"] == "$.args.bogus"
    example = error["correct_example"]
    assert example["api_version"] == "xcov.v1"
    assert example["action"] == "actions"
    assert "detail.correct_example" not in error
    _validate(example, SCHEMAS["actions"]["request"])


def test_unknown_action_and_schema_action_suggestions() -> None:
    response = Dispatcher().dispatch(
        {
            "api_version": "xcov.v1",
            "request_id": "req-typo",
            "action": "actons",
        }
    )
    assert response["ok"] is False
    error = response["error"]
    assert error["code"] == "UNKNOWN_ACTION"
    assert error["did_you_mean"] == "actions"
    assert error["next_actions"]

    schema_response = Dispatcher().dispatch(
        {
            "api_version": "xcov.v1",
            "request_id": "req-schema-typo",
            "action": "schema",
            "args": {"action": "actons", "kind": "request"},
        }
    )
    assert schema_response["ok"] is False
    schema_error = schema_response["error"]
    assert schema_error["code"] == "UNKNOWN_ACTION"
    assert schema_error["did_you_mean"] == "actions"


def test_every_action_has_schema_valid_minimal_example() -> None:
    assert len(SCHEMAS) == 30
    for action, entry in SCHEMAS.items():
        request_schema = entry["request"]
        example = request_schema.get("x-correct-example")
        assert isinstance(example, dict), action
        _validate(example, request_schema)


def test_session_open_requires_name_in_schema() -> None:
    response = Dispatcher().dispatch(
        {
            "api_version": "xcov.v1",
            "request_id": "req-open-no-name",
            "action": "session.open",
            "target": {"vdb": "merged.vdb"},
            "args": {},
        }
    )
    assert response["ok"] is False
    error = response["error"]
    assert error["code"] == "SCHEMA_INVALID"
    assert error["detail.path"] == "$.args.name"


def test_stdio_loop_schema_error_includes_correct_example_and_xout(monkeypatch) -> None:
    import io
    import json
    from xcov import cli

    requests = [
        {
            "api_version": "xcov.v1",
            "request_id": "req-bad-arg",
            "action": "scope.summary",
            "target": {"session_id": "cov0"},
            "args": {"bogus": 1},
            "payload_format": "xout",
        },
        {
            "api_version": "xcov.v1",
            "request_id": "req-unknown-act",
            "action": "actons",
            "payload_format": "xout",
        },
    ]
    out_buf = io.StringIO()
    monkeypatch.setattr(
        "sys.stdin",
        io.StringIO("\n".join(json.dumps(r) for r in requests) + "\n"),
    )
    monkeypatch.setattr(cli, "_PROTOCOL_OUT", out_buf)
    rc = cli.stdio_loop(Dispatcher())
    assert rc == 0
    frames = [json.loads(line) for line in out_buf.getvalue().splitlines() if line.strip()]
    assert frames[0]["type"] == "ready"

    bad_arg = frames[1]
    assert bad_arg["ok"] is False
    assert bad_arg["json"]["error"]["code"] == "SCHEMA_INVALID"
    assert bad_arg["json"]["error"]["correct_example"]["action"] == "scope.summary"
    assert isinstance(bad_arg.get("xout"), str)
    assert bad_arg["xout"].startswith("@xcov.error.v1\n")

    unknown = frames[2]
    assert unknown["ok"] is False
    assert unknown["json"]["error"]["code"] == "UNKNOWN_ACTION"
    assert unknown["json"]["error"]["detail.requested_action"] == "actons"
    assert isinstance(unknown.get("xout"), str)
    assert unknown["xout"].startswith("@xcov.error.v1\n")


def test_error_schema_accepts_operational_detail_keys() -> None:
    from xcov.schemas import validate_response

    rsp = error_response(
        "export.code_coverage",
        "req-details",
        "EXPORT_GAP_RESOLVE_AMBIGUOUS",
        "mismatch",
        gap_id="L0001",
        cache_dir="cache/xcov",
        gap_units=3,
        npi_units=4,
        timeout_sec=300,
        exit_code=1,
        diagnostic="stderr",
        entry_count=10,
        max_entries=10,
        size_bytes=1024,
        max_bytes=1024,
        key="k1",
    )
    validate_response("export.code_coverage", rsp)


def test_filesystem_path_detail_is_not_promoted_to_invalid_arg() -> None:
    from xcov.query import resolve_artifact_path
    from xcov.schemas import validate_response

    # Raw filesystem path inside detail.path must never be promoted to invalid_arg.
    io_rsp = error_response(
        "export.exclude", "req-io", "IO_ERROR", "cannot open file",
        path="out/missing.el",
    )
    assert "invalid_arg" not in io_rsp["error"]
    assert io_rsp["error"]["detail.path"] == "out/missing.el"
    validate_response("export.exclude", io_rsp)

    # resolve_artifact_path reports explicit schema argument name in invalid_arg.
    with pytest.raises(XcovError) as raised:
        resolve_artifact_path("../escape.el", False, invalid_arg="args.output.path")
    err = raised.value.to_json()
    assert err["code"] == "OUTPUT_PATH_UNSAFE"
    assert err["invalid_arg"] == "args.output.path"
    assert err["received"] == "../escape.el"
    assert err["next_actions"]


def test_session_not_found_includes_invalid_arg_and_recovery() -> None:
    from xcov.schemas import validate_response

    rsp = Dispatcher().dispatch({
        "api_version": "xcov.v1",
        "request_id": "req-no-sess",
        "action": "metrics.list",
        "target": {"session_id": "no_such_session"},
        "args": {},
    })
    assert rsp["ok"] is False
    err = rsp["error"]
    assert err["code"] == "SESSION_NOT_FOUND"
    assert err["invalid_arg"] == "target.session_id"
    assert err["received"] == "no_such_session"
    assert err["expected"]
    assert err["next_actions"]
    validate_response("metrics.list", rsp)
