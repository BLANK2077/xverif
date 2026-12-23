from __future__ import annotations

import json
from pathlib import Path

import pytest

from runner.cli import CliRunner


def _session_open(cli_runner: CliRunner, target: dict, name: str) -> str:
    opened = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": target,
            "args": {"name": name},
        },
        output_format="json",
    )
    assert opened.ok, opened.stdout_raw + opened.stderr_raw
    return opened.response["session"]["session_id"]


def _session_close(cli_runner: CliRunner, session_id: str) -> None:
    cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "session.close",
            "target": {"session_id": session_id},
            "args": {"mode": "force"},
        },
        output_format="json",
    )


@pytest.mark.contract
def test_session_mode_mismatch_is_public_error(
    cli_runner: CliRunner,
    complex_wave_fsdb: Path,
) -> None:
    session_id = _session_open(
        cli_runner, {"fsdb": str(complex_wave_fsdb)}, "wave_mode_mismatch"
    )
    try:
        result = cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": "trace.driver",
                "target": {"session_id": session_id},
                "args": {"signal": "ai_complex_top.clk"},
            },
            output_format="json",
        )
        assert not result.ok
        error = result.response["error"]
        assert error["code"] == "SESSION_MODE_MISMATCH"
        assert error["error_layer"] == "handler"
        assert error["recoverable"] is True
        assert error["invalid_arg"] == "target.session_id"
        assert "design" in error["expected"]
        assert error["available_values"] == ["design", "combined"]
        assert "routing." not in error["message"]
        assert "schemas/v1/internal" not in json.dumps(error)
        assert error["next_actions"]
    finally:
        _session_close(cli_runner, session_id)


@pytest.mark.contract
def test_session_open_rejects_bad_resources_before_engine(
    cli_runner: CliRunner,
    tmp_path: Path,
) -> None:
    missing_daidir = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"daidir": "/no/such/design.daidir"},
            "args": {"name": "bad_open_missing"},
        },
        output_format="json",
    )
    assert not missing_daidir.ok
    error = missing_daidir.response["error"]
    assert error["code"] == "RESOURCE_NOT_FOUND"
    assert error["invalid_arg"] == "target.daidir"
    assert error["missing_resource"] == "daidir"
    assert "Usage: open" not in error["message"]

    wrong_suffix_dir = tmp_path / "design_dir"
    wrong_suffix_dir.mkdir()
    bad_suffix = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"daidir": str(wrong_suffix_dir)},
            "args": {"name": "bad_open_suffix"},
        },
        output_format="json",
    )
    assert not bad_suffix.ok
    suffix_error = bad_suffix.response["error"]
    assert suffix_error["code"] == "INVALID_ARGUMENT"
    assert suffix_error["invalid_arg"] == "target.daidir"
    assert ".daidir" in suffix_error["expected"]

    missing_fsdb = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"fsdb": str(tmp_path / "missing.fsdb")},
            "args": {"name": "bad_open_fsdb"},
        },
        output_format="json",
    )
    assert not missing_fsdb.ok
    fsdb_error = missing_fsdb.response["error"]
    assert fsdb_error["code"] == "RESOURCE_NOT_FOUND"
    assert fsdb_error["invalid_arg"] == "target.fsdb"
    assert fsdb_error["missing_resource"] == "fsdb"


@pytest.mark.contract
def test_xout_error_fields_and_batch_child_errors(cli_runner: CliRunner) -> None:
    xout = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "value.at",
            "target": {"session_id": "schema_only"},
            "args": {"signal": "top.sig", "list": "ctrl", "time": "0ns"},
        },
        output_format="xout",
    )
    assert not xout.ok
    assert xout.response.startswith("@xdebug.error.v1")
    assert "mutually_exclusive" in xout.response
    assert "args.signal" in xout.response
    assert "schema_path" not in xout.response

    batch = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "batch",
            "args": {
                "mode": "continue_on_error",
                "requests": [
                    {
                        "api_version": "xdebug.v1",
                        "action": "actions",
                        "args": {"filtr": {}},
                    }
                ],
            },
        },
        output_format="xout",
    )
    assert batch.ok
    assert "invalid_arg" in batch.response
    assert "did_you_mean" in batch.response
    assert "filter" in batch.response
    assert "correct_example" in batch.response


@pytest.mark.contract
def test_trace_unknown_role_returns_warning(
    cli_runner: CliRunner,
    complex_wave_fsdb: Path,
) -> None:
    daidir = complex_wave_fsdb.parent / "simv.daidir"
    if not daidir.is_dir():
        pytest.skip(f"design fixture missing: {daidir}")
    session_id = _session_open(
        cli_runner, {"daidir": str(daidir)}, "role_warning_session"
    )
    try:
        result = cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": "trace.driver",
                "target": {"session_id": session_id},
                "args": {
                    "signal": "ai_complex_top.clk",
                    "role": "role_that_does_not_exist",
                },
            },
            output_format="json",
        )
        assert result.ok, result.stdout_raw + result.stderr_raw
        warnings = result.response.get("warnings", [])
        assert isinstance(warnings, list)
        assert any(item.get("code") == "NO_TRACE_MATCHES" for item in warnings)
    finally:
        _session_close(cli_runner, session_id)


@pytest.mark.contract
def test_schema_name_pattern_and_minimal_correct_example(
    cli_runner: CliRunner,
    xdebug_root: Path,
) -> None:
    cursor = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "waveform.cursor.set",
            "target": {"session_id": "unused"},
            "args": {"name": "bad name", "time": "0ns"},
        },
        output_format="json",
    )
    assert not cursor.ok
    error = cursor.response["error"]
    assert error["code"] == "INVALID_REQUEST"
    assert error["invalid_arg"] == "args.name"
    assert "pattern" in error["expected"]

    missing_args = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "stream.config.load",
            "target": {"session_id": "unused"},
            "args": {},
        },
        output_format="json",
    )
    assert not missing_args.ok
    error = missing_args.response["error"]
    assert error["invalid_arg"] == "args"
    assert "required_any_of" in error
    example = error["correct_example"]
    assert example["action"] == "stream.config.load"
    assert "streams" not in json.dumps(example)
    assert len(json.dumps(error)) < 3000

    role_schema = json.loads(
        (xdebug_root / "schemas/v1/actions/trace.driver.request.schema.json").read_text(
            encoding="utf-8"
        )
    )
    role_description = role_schema["properties"]["args"]["properties"]["role"][
        "description"
    ]
    assert "free-form" in role_description
    cursor_schema = json.loads(
        (xdebug_root / "schemas/v1/actions/waveform.cursor.set.request.schema.json").read_text(
            encoding="utf-8"
        )
    )
    assert (
        cursor_schema["properties"]["args"]["properties"]["name"]["pattern"]
        == "^[A-Za-z0-9_.-]+$"
    )


def test_error_normalization_lives_outside_server_and_docs_match_fields(
    xdebug_root: Path,
    repo_root: Path,
) -> None:
    server_source = (xdebug_root / "src/engine/server.cpp").read_text(
        encoding="utf-8"
    )
    assert "message.find(" not in server_source
    assert "normalize_handler_error" in server_source
    normalization = (
        xdebug_root / "src/engine/service/handler_error_normalization.cpp"
    ).read_text(encoding="utf-8")
    assert "Compatibility normalization" in (
        xdebug_root / "src/engine/service/handler_error_normalization.h"
    ).read_text(encoding="utf-8")
    assert "valid_request_example" in normalization

    fields = (
        "invalid_arg",
        "expected",
        "available_values",
        "did_you_mean",
        "required_any_of",
        "mutually_exclusive",
        "requires",
        "correct_example",
        "validation_issues",
        "issue_count",
        "issues_truncated",
    )
    docs = [
        (xdebug_root / "README.md").read_text(encoding="utf-8"),
        (repo_root / "xcov/README.md").read_text(encoding="utf-8"),
        (repo_root / "skills/xverif/references/xdebug/action-reference.md").read_text(
            encoding="utf-8"
        ),
        (repo_root / "doc/agents/xdebug/schema-validation.md").read_text(
            encoding="utf-8"
        ),
        (repo_root / "doc/agents/xdebug/coding-standards.md").read_text(
            encoding="utf-8"
        ),
        (repo_root / "doc/agents/xdebug/action-development.md").read_text(
            encoding="utf-8"
        ),
        (repo_root / "skills/xverif/references/capabilities/xdebug.md").read_text(
            encoding="utf-8"
        ),
    ]
    combined = "\n".join(docs)
    for field in fields:
        assert field in combined, field
    xdebug_readme = docs[0]
    assert "schema_path" in xdebug_readme
    assert "XOUT" in xdebug_readme
