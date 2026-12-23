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
    assert error["detail.correct_example"] == example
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
