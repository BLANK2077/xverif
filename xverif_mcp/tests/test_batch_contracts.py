"""Contract tests for the MCP batch request/result helpers.

These exercise the pure validation and result-shaping paths without requiring a
real xdebug/xcov session, so they stay in the fast gate.
"""

from __future__ import annotations

import json

import pytest

import xverif_mcp.server as server


def _call_validate(value):
    with pytest.raises(server._BatchRequestError) as raised:
        server._validate_batch_request(value)
    return raised.value.error


def test_validate_batch_request_accepts_tool_and_args() -> None:
    assert server._validate_batch_request(
        {"tool": "xverif_ping", "args": {"x": 1}}
    ) == ("xverif_ping", {"x": 1})


def test_validate_batch_request_rejects_non_object() -> None:
    error = _call_validate(["not", "an", "object"])
    assert error["code"] == "INVALID_BATCH_REQUEST"


def test_validate_batch_request_rejects_unexpected_field() -> None:
    error = _call_validate({"tool": "xverif_ping", "args": {}, "extra": 1})
    assert error["code"] == "INVALID_BATCH_REQUEST"
    assert error["unexpected_fields"] == ["extra"]


def test_validate_batch_request_rejects_missing_fields() -> None:
    error = _call_validate({"tool": "xverif_ping"})
    assert error["code"] == "INVALID_BATCH_REQUEST"
    assert error["missing_fields"] == ["args"]


def test_validate_batch_request_rejects_empty_tool() -> None:
    error = _call_validate({"tool": "", "args": {}})
    assert error["code"] == "INVALID_BATCH_REQUEST"
    assert error["invalid_arg"] == "tool"


def test_validate_batch_request_rejects_non_object_args() -> None:
    error = _call_validate({"tool": "xverif_ping", "args": []})
    assert error["code"] == "INVALID_BATCH_ARGUMENTS"


def test_batch_result_bytes_serializes_error_and_response() -> None:
    payload = json.loads(
        server._batch_result_bytes(
            "xverif_ping",
            False,
            {"code": "TOOL_RESULT_ERROR", "message": "failed"},
            12,
            response='{"ok": false}',
            line_number=3,
        )
    )

    assert payload == {
        "tool": "xverif_ping",
        "ok": False,
        "elapsed_ms": 12,
        "error": {"code": "TOOL_RESULT_ERROR", "message": "failed"},
        "response": '{"ok": false}',
        "line_number": 3,
    }
