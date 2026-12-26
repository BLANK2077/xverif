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


def test_execute_one_rejects_bad_json_contract_and_xout_errors(monkeypatch) -> None:
    import asyncio
    from mcp.types import TextContent

    async def _run_text(text: str):
        async def _fake_call_tool(tool, args):
            del tool, args
            return ([TextContent(type="text", text=text)], None)

        monkeypatch.setattr(server.mcp, "call_tool", _fake_call_tool)
        return await server._execute_one("xverif_bit_convert", {"value": "bad"})

    ok, err, _, resp = asyncio.run(_run_text('{"not_ok": 1}'))
    assert ok is False
    assert err is not None and err["code"] == "BATCH_RESULT_INVALID"
    assert resp is None

    ok, err, _, resp = asyncio.run(_run_text("@xbit.error.v1\n\ncode: PARSE_ERROR\n"))
    assert ok is False
    assert err is not None and err["code"] == "TOOL_RESULT_ERROR"
    assert resp == "@xbit.error.v1\n\ncode: PARSE_ERROR\n"

    ok, err, _, resp = asyncio.run(
        _run_text("@xcov.bogus.v1\n\nerror:\n  code: SCHEMA_INVALID\n")
    )
    assert ok is False
    assert err is not None and err["code"] == "TOOL_RESULT_ERROR"


def test_xsva_adapter_preserves_tool_timeout_error() -> None:
    from xverif_mcp.adapters.xsva import _validate_json_result
    from xverif_mcp.errors import tool_timeout

    timeout_err = tool_timeout("xsva", 10.0)
    validated = _validate_json_result(timeout_err, "list")
    assert validated["ok"] is False
    assert validated["error"]["code"] == "XVERIF_TOOL_TIMEOUT"


def test_wrapper_cov_close_env_config_and_example_translation() -> None:
    from xverif_loop.env_config import _is_default_capture_name
    from xverif_loop.wrapper import validate_method_params
    from xverif_loop.xdebug_errors import translate_native_example_for_query

    validate_method_params(
        "cov.session.close",
        {"session_id": "cov0", "confirm_discard_reasons": True},
    )
    assert _is_default_capture_name("XVERIF_API_KEY") is False
    assert _is_default_capture_name("XVERIF_AUTH_MODE") is False
    assert _is_default_capture_name("PATH") is True

    shaped = translate_native_example_for_query(
        {
            "ok": False,
            "action": "value.at",
            "error": {
                "code": "INVALID_REQUEST",
                "correct_example": {
                    "action": "value.at",
                    "args": {"signal": "top.a"},
                    "limits": {"max_items": 10},
                    "output": {"format": "json"},
                },
            },
        },
        session_id="s0",
    )
    example_args = shaped["error"]["correct_example"]["args"]
    assert "limits" in example_args
    assert "output" not in example_args


def test_sync_agent_env_filters_secrets_sets_0600_and_parses_equals_key(
    tmp_path, monkeypatch
) -> None:
    import stat
    import sys
    from pathlib import Path

    repo_root = str(Path(__file__).resolve().parents[2])
    if repo_root not in sys.path:
        sys.path.insert(0, repo_root)
    import sync_agent_env

    monkeypatch.setenv("PATH", "/usr/bin")
    monkeypatch.setenv("XVERIF_TEST_SAFE", "ok")
    monkeypatch.setenv("MY_API_KEY", "secret-val")
    monkeypatch.setenv("GITHUB_TOKEN", "tok")
    monkeypatch.setenv("BASH_FUNC_demo%%", "() { echo hi; }")
    filtered = sync_agent_env.current_env()
    assert "PATH" in filtered
    assert "XVERIF_TEST_SAFE" in filtered
    assert "MY_API_KEY" not in filtered
    assert "GITHUB_TOKEN" not in filtered
    assert "BASH_FUNC_demo%%" not in filtered

    claude_path = tmp_path / ".claude" / "settings.json"
    sync_agent_env.sync_claude(claude_path, {"SAFE": "1"}, dry_run=False)
    assert stat.S_IMODE(claude_path.stat().st_mode) == 0o600

    codex_path = tmp_path / ".codex" / "config.toml"
    codex_path.parent.mkdir(parents=True, exist_ok=True)
    codex_path.write_text(
        '[shell_environment_policy.set]\n"A=B" = "val"\n',
        encoding="utf-8",
    )
    sync_agent_env.sync_codex(codex_path, {"SAFE": "2"}, dry_run=False)
    assert stat.S_IMODE(codex_path.stat().st_mode) == 0o600
    text = codex_path.read_text(encoding="utf-8")
    assert '"A=B" = "val"' in text
    assert '"SAFE" = "2"' in text
