"""Contracts for SDK-free LSF environment files and capture."""

from __future__ import annotations

import json
import os
from pathlib import Path

import pytest

from xverif_loop.env_config import (
    CONFIG_FINGERPRINT_ENV,
    ENV_FINGERPRINT_ENV,
    ENV_KEYS_ENV,
    LOADED_CONFIG_PATH_ENV,
    EnvironmentConfigError,
    capture_variables,
    environment_fingerprint,
    load_environment_config,
    observed_environment_fingerprint,
    write_environment_config,
)


def _write(path: Path, variables: dict[str, object]) -> None:
    path.write_text(json.dumps({
        "schema_version": "xverif-lsf-env.v1",
        "variables": variables,
    }), encoding="utf-8")
    path.chmod(0o600)


def test_environment_config_overrides_environment_and_publishes_fingerprints(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    config = tmp_path / "xverif_lsf.env.json"
    _write(config, {"PATH": "/captured/bin", "SITE_MARKER": "你好, world"})
    monkeypatch.setenv("XVERIF_LSF_CLI_CONFIG", str(config))
    target = {"PATH": "/ambient/bin"}
    path, names, config_fingerprint = load_environment_config(environ=target)
    assert path == config
    assert names == ("PATH", "SITE_MARKER")
    assert target["PATH"] == "/captured/bin"
    assert target[LOADED_CONFIG_PATH_ENV] == str(config)
    assert target[ENV_KEYS_ENV] == "PATH,SITE_MARKER"
    assert target[ENV_FINGERPRINT_ENV] == environment_fingerprint({
        "PATH": "/captured/bin",
        "SITE_MARKER": "你好, world",
    })
    assert target[CONFIG_FINGERPRINT_ENV] == config_fingerprint


@pytest.mark.parametrize(
    "contents,error",
    [
        ('{"schema_version":"xverif-lsf-env.v1","variables":{"A":"1","A":"2"}}', "duplicate"),
        ('{"schema_version":"xverif-lsf-env.v1","variables":{"A":1}}', "must be a string"),
        ('{"schema_version":"xverif-lsf-env.v1","variables":{"A":"1"},"extra":1}', "unknown"),
        ('{"schema_version":"wrong","variables":{"A":"1"}}', "schema_version"),
    ],
)
def test_environment_config_rejects_invalid_contract(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    contents: str,
    error: str,
) -> None:
    config = tmp_path / "bad.json"
    config.write_text(contents, encoding="utf-8")
    config.chmod(0o600)
    monkeypatch.setenv("XVERIF_LSF_CLI_CONFIG", str(config))
    with pytest.raises(EnvironmentConfigError, match=error):
        load_environment_config(environ={})


def test_environment_config_rejects_unsafe_mode_and_symlink(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    config = tmp_path / "config.json"
    _write(config, {"A": "1"})
    config.chmod(0o644)
    monkeypatch.setenv("XVERIF_LSF_CLI_CONFIG", str(config))
    with pytest.raises(EnvironmentConfigError, match="0600"):
        load_environment_config(environ={})
    config.chmod(0o600)
    link = tmp_path / "link.json"
    link.symlink_to(config)
    monkeypatch.setenv("XVERIF_LSF_CLI_CONFIG", str(link))
    with pytest.raises(EnvironmentConfigError, match="regular file"):
        load_environment_config(environ={})


def test_capture_filters_sensitive_and_volatile_variables() -> None:
    captured = capture_variables({
        "PATH": "/bin",
        "VERDI_HOME": "/verdi",
        "XVERIF_SITE": "enabled",
        "XVERIF_API_TOKEN": "private",
        "LSB_JOBID": "42",
        "PWD": "/tmp",
        "CUSTOM_LICENSE": "27000@host",
    }, includes=["CUSTOM_LICENSE"])
    assert captured == {
        "CUSTOM_LICENSE": "27000@host",
        "PATH": "/bin",
        "VERDI_HOME": "/verdi",
        "XVERIF_SITE": "enabled",
    }


def test_write_environment_config_is_0600_no_clobber_and_atomic(tmp_path: Path) -> None:
    output = tmp_path / "xverif_lsf.env.json"
    write_environment_config(output, {"PATH": "/one"}, force=False)
    assert output.stat().st_mode & 0o777 == 0o600
    with pytest.raises(EnvironmentConfigError, match="--force"):
        write_environment_config(output, {"PATH": "/two"}, force=False)
    write_environment_config(output, {"PATH": "/two"}, force=True)
    assert json.loads(output.read_text(encoding="utf-8"))["variables"]["PATH"] == "/two"
    assert not list(tmp_path.glob(".xverif_lsf.env.json.*"))


def test_missing_default_config_preserves_environment(tmp_path: Path) -> None:
    target = dict(os.environ)
    original = dict(target)
    assert load_environment_config(environ=target, argv0=str(tmp_path / "xdebug_lsf")) == (
        None, (), None,
    )
    assert target == original


def test_sdk_free_manager_logs_only_config_metadata(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    from xverif_loop.config import resolve_loop_wrapper_runtime_config
    from xverif_loop.logging import resolve_logger
    from xverif_loop.wrapper import LoopWrapperService

    monkeypatch.setenv("XVERIF_LOOP_LOG_DIR", str(tmp_path / "logs"))
    monkeypatch.setenv("XVERIF_LSF_CLI_CONFIG_FINGERPRINT", "config-fingerprint")
    monkeypatch.setenv("XVERIF_LSF_CLI_LOADED_CONFIG_PATH", "/safe/config.json")
    monkeypatch.setenv("XVERIF_LSF_ENV_KEYS", "PATH,SITE_MARKER")
    monkeypatch.setenv("SITE_MARKER", "must-not-appear")
    runtime = resolve_loop_wrapper_runtime_config()
    logger = resolve_logger(runtime)
    LoopWrapperService(
        mode="lsf",
        xdebug_bin="false",
        xcov_bin="false",
        runtime=runtime,
        logger=logger,
        sdk_free_lsf_manager=True,
    )
    log_text = logger.server_log_path().read_text(encoding="utf-8")
    event = json.loads(log_text.splitlines()[-1])
    assert "sdk_free.lsf_environment.loaded" in log_text
    assert event["config_path"]["basename"] == "config.json"
    assert "SITE_MARKER" in log_text
    assert "/safe/config.json" not in log_text
    assert "must-not-appear" not in log_text

@pytest.mark.parametrize(
    "variables,error",
    [
        ({}, "non-empty object"),
        ({"BAD-NAME": "1"}, "invalid environment variable name"),
        ({"XVERIF_LSF_ENV_KEYS": "x"}, "reserved"),
        ({"A": "x\x00y"}, "NUL"),
    ],
)
def test_environment_config_variable_contracts(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    variables: dict[str, object],
    error: str,
) -> None:
    config = tmp_path / "bad.json"
    _write(config, variables)
    monkeypatch.setenv("XVERIF_LSF_CLI_CONFIG", str(config))
    with pytest.raises(EnvironmentConfigError, match=error):
        load_environment_config(environ={})


def test_environment_config_rejects_non_object_document(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    config = tmp_path / "bad.json"
    config.write_text("[]", encoding="utf-8")
    config.chmod(0o600)
    monkeypatch.setenv("XVERIF_LSF_CLI_CONFIG", str(config))
    with pytest.raises(EnvironmentConfigError, match="one JSON object"):
        load_environment_config(environ={})


def test_observed_fingerprint_binds_selected_names_and_missing_values() -> None:
    variables = {"A": "1", "B": "2"}
    assert observed_environment_fingerprint(("A",), variables) != environment_fingerprint(
        variables
    )
    assert observed_environment_fingerprint(("A",), variables) != observed_environment_fingerprint(
        ("A", "B"), variables
    )
    assert observed_environment_fingerprint(("A", "B"), {"A": "1"}) != observed_environment_fingerprint(
        ("A", "B"), variables
    )


def test_capture_main_dry_run_write_and_force(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
    capsys: pytest.CaptureFixture[str],
) -> None:
    from xverif_loop.env_config import capture_main

    monkeypatch.setenv("PATH", "/captured/bin")
    monkeypatch.setenv("XVERIF_SITE", "enabled")
    monkeypatch.setenv("XVERIF_LSF_BSUB_ARGS", "-q bigmem -M 262144")
    assert capture_main(["--dry-run"]) == 0
    out_dry = capsys.readouterr().out
    assert "PATH" in out_dry
    assert "XVERIF_LSF_BSUB_ARGS" in out_dry

    output = tmp_path / "captured.json"
    assert capture_main(["--output", str(output)]) == 0
    assert output.stat().st_mode & 0o777 == 0o600
    captured_payload = json.loads(output.read_text(encoding="utf-8"))
    assert captured_payload["variables"]["XVERIF_LSF_BSUB_ARGS"] == "-q bigmem -M 262144"
    assert capture_main(["--output", str(output)]) == 2
    assert capture_main(["--output", str(output), "--force"]) == 0
    assert capture_main(["--include", "BAD-NAME"]) == 2


def test_mcp_runtime_config_reads_fake_lsf_and_queue() -> None:
    from xverif_loop.config import resolve_mcp_runtime_config

    fake = resolve_mcp_runtime_config({"XVERIF_MCP_FAKE_LSF": "0"})
    assert fake.fake_lsf is False
    queued = resolve_mcp_runtime_config({"XVERIF_LSF_SESSION_QUEUE": "gpu"})
    assert queued.session_queue == "gpu"


def test_xdebug_error_examples_translate_for_cov_and_query() -> None:
    from xverif_loop.xdebug_errors import (
        forbidden_native_session_error,
        translate_native_example_for_query,
    )

    cov = forbidden_native_session_error("session.kill", backend="cov")
    assert cov["error"]["correct_example"]["tool"] == "xverif_cov_session_kill"
    generic = forbidden_native_session_error(None)
    assert generic["error"]["correct_example"]["tool"] == "xverif_debug_session_list"

    translated = translate_native_example_for_query(
        {
            "action": "value.at",
            "error": {
                "correct_example": {
                    "tool": "xverif_debug_query",
                    "action": "value.at",
                    "args": {"signal": "top.sig", "time": "1ns"},
                    "limits": {"timeout_ms": 1000},
                    "output": {"path": "out.json"},
                }
            },
        },
        session_id="s1",
    )
    example = translated["error"]["correct_example"]
    assert example["tool"] == "xverif_debug_query"
    assert example["args"]["session_id"] == "s1"
    assert example["args"]["limits"] == {"timeout_ms": 1000}
    assert "output" not in example["args"]


def test_remote_env_verifies_fingerprint_before_exec(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    from xverif_loop import remote_env
    from xverif_loop.env_config import (
        ENV_FINGERPRINT_ENV,
        ENV_KEYS_ENV,
        VERIFIED_FINGERPRINT_ENV,
    )

    expected = environment_fingerprint({"REMOTE_A": "1"})
    monkeypatch.setenv(ENV_FINGERPRINT_ENV, expected)
    monkeypatch.setenv(ENV_KEYS_ENV, "REMOTE_A")
    monkeypatch.setenv("REMOTE_A", "1")
    seen: dict[str, object] = {}

    def record_exec(command, argv, env):
        seen["command"] = command
        seen["argv"] = list(argv)
        seen["verified"] = env.get(VERIFIED_FINGERPRINT_ENV)
        raise SystemExit(0)

    monkeypatch.setattr(remote_env.os, "execvpe", record_exec)
    with pytest.raises(SystemExit):
        remote_env.main(["--", "/bin/true"])

    assert seen["command"] == "/bin/true"
    assert seen["argv"] == ["/bin/true"]
    assert seen["verified"] == expected

