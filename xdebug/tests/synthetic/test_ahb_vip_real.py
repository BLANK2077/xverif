from __future__ import annotations

import json
from pathlib import Path
from typing import Any

import pytest

from runner import ArtifactWriter, CliRunner, RunResult


def _require_success(
    result: RunResult,
    *,
    case_name: str,
    artifact_root: Path,
    manifest: dict[str, Any],
    extra: dict[str, Any] | None = None,
) -> dict[str, Any]:
    response = result.response
    if (
        result.returncode == 0
        and not result.timed_out
        and isinstance(response, dict)
        and response.get("ok") is True
    ):
        return response
    artifact_dir = ArtifactWriter(artifact_root).write(
        case_name,
        result,
        manifest=manifest,
        extra=extra,
    )
    pytest.fail(
        "%s failed rc=%s timeout=%s; artifacts=%s\nstdout:\n%s\nstderr:\n%s"
        % (
            case_name,
            result.returncode,
            result.timed_out,
            artifact_dir,
            result.stdout_raw[-8000:],
            result.stderr_raw[-8000:],
        )
    )


def _query(
    cli_runner: CliRunner,
    request: dict[str, Any],
    *,
    case_name: str,
    artifact_root: Path,
    manifest: dict[str, Any],
    extra: dict[str, Any] | None = None,
) -> dict[str, Any]:
    result = cli_runner.run(request, timeout_sec=180)
    return _require_success(
        result,
        case_name=case_name,
        artifact_root=artifact_root,
        manifest=manifest,
        extra=extra,
    )


def _probe_rows(path: Path) -> list[dict[str, Any]]:
    if not path.is_file():
        return []
    rows: list[dict[str, Any]] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            rows.append(json.loads(line))
        except ValueError:
            continue
    return rows


@pytest.mark.ahb
@pytest.mark.vip
@pytest.mark.regression
@pytest.mark.slow
def test_ahb_vip_real_query_statistics_and_cache_reuse(
    cli_runner: CliRunner,
    xdebug_root: Path,
    artifact_root: Path,
    tmp_path: Path,
    xverif_fixture: Any,
) -> None:
    fixture_dir = xdebug_root / "testdata" / "waveform" / "ahb_vip_real"
    manifest = json.loads(
        (fixture_dir / "manifest.json").read_text(encoding="utf-8")
    )
    resources_root = xverif_fixture("xdebug.ahb_vip")
    resources = manifest["resources"]
    fsdb = resources_root / resources["fsdb"]
    sim_log = resources_root / resources["simulation_log"]
    assert fsdb.is_file() and fsdb.stat().st_size > 0
    log_text = sim_log.read_text(encoding="utf-8", errors="replace")
    assert "UVM_ERROR :    0" in log_text
    assert "UVM_FATAL :    0" in log_text

    expected = manifest["expected"]
    probe_path = tmp_path / "ahb-analysis-probe.jsonl"
    cli_runner.base_env["XDEBUG_TEST_ANALYSIS_PROBE_PATH"] = str(probe_path)

    open_response = _query(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"fsdb": str(fsdb)},
            "args": {"name": "ahb_vip_real"},
        },
        case_name="ahb-vip-session-open",
        artifact_root=artifact_root,
        manifest=manifest,
    )
    session_id = open_response["session"]["session_id"]
    target = {"session_id": session_id}
    config_path = fixture_dir / "config" / "ahb0.json"

    try:
        loaded = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.config.load",
                "target": target,
                "args": {"name": "ahb0", "config_path": str(config_path)},
            },
            case_name="ahb-vip-config-load",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert loaded["summary"]["status"] == "loaded"
        assert loaded["data"]["config"]["haddr"].endswith("haddr")

        listed = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.config.list",
                "target": target,
                "args": {"name": "ahb0"},
            },
            case_name="ahb-vip-config-list",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert listed["data"]["config"]["name"] == "ahb0"

        # The canonical AHB analysis counts every completed data phase.
        counted = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.query",
                "target": target,
                "args": {"name": "ahb0", "direction": "all"},
            },
            case_name="ahb-vip-query-count",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert counted["summary"]["query_mode"] == "count"
        assert counted["summary"]["total_count"] == expected["total_transfers"]
        assert counted["summary"]["scan_complete"] is True

        statistics = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.statistics",
                "target": target,
                "args": {"name": "ahb0"},
            },
            case_name="ahb-vip-statistics",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        summary = statistics["summary"]
        assert summary["matched_write_count"] == expected["writes"]
        assert summary["matched_read_count"] == expected["reads"]
        assert summary["error_transaction_count"] == expected["errors"]
        assert summary["total_wait_cycles"] == expected["total_wait_cycles"]
        assert summary["dropped_pending_count"] == 0
        assert summary["full_scan_count"] == 1

        writes = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.statistics",
                "target": target,
                "args": {"name": "ahb0", "filter": {"direction": "write"}},
            },
            case_name="ahb-vip-statistics-write",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert writes["summary"]["matched_transaction_count"] == expected["writes"]
        assert writes["summary"]["matched_read_count"] == 0

        page = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.query",
                "target": target,
                "args": {
                    "name": "ahb0",
                    "direction": "write",
                    "query": {"line_limit": 3},
                },
            },
            case_name="ahb-vip-query-list",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert page["summary"]["query_mode"] == "list"
        assert len(page["data"]["transactions"]) == 3
        assert page["summary"]["response_truncated"] is True
        first_row = page["data"]["transactions"][0]
        assert set(first_row) >= {
            "time",
            "addr_time",
            "direction",
            "addr",
            "data",
            "burst",
            "size",
            "beat_index",
            "burst_length",
            "wait_cycles",
            "has_error",
        }
        assert first_row["direction"] == "write"

        indexed = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.query",
                "target": target,
                "args": {"name": "ahb0", "direction": "write", "query": {"index": 1}},
            },
            case_name="ahb-vip-query-index",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert indexed["summary"]["query_mode"] == "index"
        assert indexed["summary"]["found"] is True
        assert indexed["data"]["transaction"]["direction"] == "write"

        last = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.query",
                "target": target,
                "args": {"name": "ahb0", "direction": "read", "last": True},
            },
            case_name="ahb-vip-query-last",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert last["summary"]["query_mode"] == "last"
        assert last["summary"]["found"] is True
        assert last["data"]["transaction"]["direction"] == "read"

        # Cursor navigation runs over the same canonical result.
        cursor_begin = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.transaction.cursor",
                "target": target,
                "args": {"name": "ahb0", "op": "begin", "direction": "all"},
            },
            case_name="ahb-vip-cursor-begin",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert cursor_begin["summary"]["found"] is True
        assert cursor_begin["summary"]["index"] == 1
        assert cursor_begin["summary"]["at_begin"] is True

        cursor_next = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.transaction.cursor",
                "target": target,
                "args": {"name": "ahb0", "op": "next", "direction": "all"},
            },
            case_name="ahb-vip-cursor-next",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert cursor_next["summary"]["index"] == 2

        cursor_last = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.transaction.cursor",
                "target": target,
                "args": {"name": "ahb0", "op": "last", "direction": "write"},
            },
            case_name="ahb-vip-cursor-last",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert cursor_last["summary"]["found"] is True
        assert cursor_last["summary"]["at_end"] is True

        preview = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.export",
                "target": target,
                "args": {
                    "name": "ahb0",
                    "time_range": {"begin": "0ns", "end": "30000ns"},
                    "direction": "all",
                },
            },
            case_name="ahb-vip-export-preview",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert preview["summary"]["status"] == "preview"
        assert preview["summary"]["output_written"] is False
        assert len(preview["data"]["preview"]) == 8
        assert preview["summary"]["response_truncated"] is True

        written = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.export",
                "target": target,
                "args": {
                    "name": "ahb0",
                    "time_range": {"begin": "0ns", "end": "30000ns"},
                    "direction": "all",
                    "output": {
                        "path": str(tmp_path / "ahb0"),
                        "file_format": "tsv",
                    },
                },
            },
            case_name="ahb-vip-export-written",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert written["summary"]["status"] == "written"
        data_path = Path(written["summary"]["output"]["data_path"])
        assert data_path.is_file() and data_path.stat().st_size > 0
        header = data_path.read_text(encoding="utf-8").splitlines()[0]
        assert header.startswith("time\taddr_time\tdirection\taddr\tdata")

        window = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.transfer_window",
                "target": target,
                "args": {
                    "name": "ahb0",
                    "time_range": {"begin": "0ns", "end": "2000ns"},
                    "line_limit": 5,
                },
            },
            case_name="ahb-vip-transfer-window",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert isinstance(window["data"]["transactions"], list)
        assert len(window["data"]["transactions"]) <= 5
        if window["data"]["transactions"]:
            assert "type" in window["data"]["transactions"][0]

        # Every action above must reuse one canonical AHB scan.
        rows = _probe_rows(probe_path)
        assert sum(row.get("event") == "scan" for row in rows) == 1
        assert rows[-1]["scanner_invocations"] == 1

        # A different interface name over the same signals must still hit the
        # canonical cache because the normalized semantics are identical.
        _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.config.load",
                "target": target,
                "args": {"name": "ahb0_alias", "config_path": str(config_path)},
            },
            case_name="ahb-vip-config-load-alias",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        alias_counted = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "ahb.query",
                "target": target,
                "args": {"name": "ahb0_alias", "direction": "all"},
            },
            case_name="ahb-vip-query-alias",
            artifact_root=artifact_root,
            manifest=manifest,
        )
        assert alias_counted["summary"]["total_count"] == expected["total_transfers"]
        assert alias_counted["summary"]["scan_complete"] is True
        assert sum(row.get("event") == "scan" for row in _probe_rows(probe_path)) == 1
    finally:
        cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": "session.close",
                "target": target,
                "args": {"mode": "force"},
            },
            timeout_sec=60,
        )
