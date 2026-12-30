from __future__ import annotations

import csv
import json
from pathlib import Path
from typing import Any

import jsonschema
import pytest

from runner import CliRunner


def _load_schema(xdebug_root: Path, name: str) -> dict[str, Any]:
    return json.loads(
        (xdebug_root / "schemas" / "v1" / "actions" / name).read_text(
            encoding="utf-8"
        )
    )


@pytest.mark.contract
def test_table_export_modes_formats_and_errors(
    cli_runner: CliRunner,
    complex_wave_fsdb: Path,
    xdebug_root: Path,
    tmp_path: Path,
) -> None:
    response_validator = jsonschema.Draft7Validator(
        _load_schema(xdebug_root, "table.export.response.schema.json")
    )

    def req(
        action: str,
        target: dict[str, Any],
        args: dict[str, Any],
        output_format: str = "json",
    ):
        return cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": action,
                "target": target,
                "args": args,
            },
            output_format=output_format,
            timeout_sec=120,
        )

    opened = req(
        "session.open",
        {"fsdb": str(complex_wave_fsdb)},
        {"name": "table_export_contract"},
    )
    assert opened.ok, opened.stdout_raw + opened.stderr_raw
    target = {"session_id": opened.response["session"]["session_id"]}

    try:
        # 1. Preview mode (raw, default line_limit=20, hex, tick)
        preview = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a", "ai_complex_top.sig_b"],
                "time_range": {"begin": "0ns", "end": "200ns"},
                "line_limit": 5,
            },
        )
        assert preview.ok, preview.stdout_raw + preview.stderr_raw
        response_validator.validate(preview.response)
        assert preview.response["summary"]["status"] == "preview"
        assert "file_format" not in preview.response["summary"]
        assert preview.response["summary"]["source_kind"] == "signals"
        assert preview.response["summary"]["sample_kind"] == "raw"
        assert preview.response["summary"]["signal_count"] == 2
        assert preview.response["summary"]["row_count"] >= 2
        assert len(preview.response["data"]["rows"]) <= 5
        assert len(preview.response["data"]["columns"]) == 2
        assert preview.response["data"]["time_column"].startswith("time(")

        # 2. Written CSV (raw, ns time_unit, bin value_format, skip_no_transition)
        csv_path = tmp_path / "raw_snt.csv"
        written = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a", "ai_complex_top.sig_b"],
                "time_range": {"begin": "0ns", "end": "200ns"},
                "value_format": "bin",
                "time_unit": "ns",
                "skip_no_transition": True,
                "output": {"path": str(csv_path), "file_format": "csv"},
            },
        )
        assert written.ok, written.stdout_raw + written.stderr_raw
        response_validator.validate(written.response)
        assert written.response["summary"]["status"] == "written"
        assert "file_format" not in written.response["summary"]
        assert written.response["summary"]["output"]["path"] == str(csv_path)
        assert written.response["summary"]["output"]["file_format"] == "csv"
        assert written.response["summary"]["output_bytes"] == csv_path.stat().st_size
        assert "rows" not in written.response["data"]

        with csv_path.open("r", encoding="utf-8", newline="") as f:
            rows = list(csv.reader(f))
        assert rows[0] == [
            "time(ns)",
            "ai_complex_top.sig_a",
            "ai_complex_top.sig_b",
        ]
        assert len(rows) - 1 == written.response["summary"]["row_count"]
        # First data row must be complete (non-empty) even when skip_no_transition=True.
        assert all(cell != "" for cell in rows[1])

        # Create-new atomic semantics: writing to an existing path must fail cleanly.
        overwrite = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a"],
                "time_range": {"begin": "0ns", "end": "100ns"},
                "output": {"path": str(csv_path), "file_format": "csv"},
            },
        )
        assert not overwrite.ok
        assert overwrite.response["error"]["code"] == "ACTION_FAILED"

        # 3. Clock-edge sampling (posedge before vs negedge, TSV, dec)
        tsv_path = tmp_path / "clk_edge.tsv"
        clk_res = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.hs_valid", "ai_complex_top.hs_ready"],
                "time_range": {"begin": "0ns", "end": "200ns"},
                "sample": {
                    "kind": "clock_edge",
                    "clock": "ai_complex_top.clk",
                    "edge": "posedge",
                    "sample_point": "before",
                },
                "value_format": "dec",
                "time_unit": "ns",
                "output": {"path": str(tsv_path), "file_format": "tsv"},
            },
        )
        assert clk_res.ok, clk_res.stdout_raw + clk_res.stderr_raw
        response_validator.validate(clk_res.response)
        assert clk_res.response["summary"]["sample_kind"] == "clock_edge"
        assert "file_format" not in clk_res.response["summary"]
        assert clk_res.response["summary"]["output"]["file_format"] == "tsv"
        assert clk_res.response["summary"]["value_format"] == "dec"
        tsv_lines = tsv_path.read_text(encoding="utf-8").splitlines()
        assert tsv_lines[0] == (
            "time(ns)\tai_complex_top.hs_valid\tai_complex_top.hs_ready"
        )
        assert len(tsv_lines) - 1 == clk_res.response["summary"]["row_count"]
        assert clk_res.response["summary"]["row_count"] >= 5

        # 4. Fixed-period sampling + max_rows budget truncation
        per_res = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a"],
                "time_range": {"begin": "0ns", "end": "200ns"},
                "sample": {"kind": "period", "period": "10ns"},
                "time_unit": "ns",
                "max_rows": 5,
                "line_limit": 10,
            },
        )
        assert per_res.ok, per_res.stdout_raw + per_res.stderr_raw
        response_validator.validate(per_res.response)
        assert per_res.response["summary"]["sample_kind"] == "period"
        assert per_res.response["summary"]["row_count"] == 5
        assert per_res.response["summary"].get("scan_complete") is False
        assert per_res.response["summary"].get("analysis_complete") is False
        assert per_res.response["summary"].get("truncation_scopes") == ["export_rows"]
        assert [r[0] for r in per_res.response["data"]["rows"]] == [
            "0",
            "10",
            "20",
            "30",
            "40",
        ]

        # 5. Saved signal list source + XOUT rendering
        created = req(
            "list.create",
            target,
            {
                "name": "tbl_list",
                "signals": ["ai_complex_top.sig_a", "ai_complex_top.sig_b"],
            },
        )
        assert created.ok, created.stdout_raw + created.stderr_raw
        list_prev = req(
            "table.export",
            target,
            {
                "list": "tbl_list",
                "time_range": {"begin": "0ns", "end": "100ns"},
                "line_limit": 3,
            },
        )
        assert list_prev.ok, list_prev.stdout_raw + list_prev.stderr_raw
        response_validator.validate(list_prev.response)
        assert list_prev.response["summary"]["source_kind"] == "list"

        xout_res = req(
            "table.export",
            target,
            {
                "list": "tbl_list",
                "time_range": {"begin": "0ns", "end": "100ns"},
                "line_limit": 3,
            },
            output_format="xout",
        )
        assert xout_res.ok, xout_res.stdout_raw + xout_res.stderr_raw
        assert xout_res.stdout_raw.startswith("@xdebug.table.export.v1\n")
        assert "summary:" in xout_res.stdout_raw
        assert "preview:" in xout_res.stdout_raw
        assert "ai_complex_top.sig_a" in xout_res.stdout_raw

        # Round 3 regressions (P0-2, P1-5): written-mode XOUT header/sections,
        # preview line_limit=0 & response_rows truncation, clock_edge after/
        # negedge/dual, and apb source (clock included in exported columns).
        xout_csv = tmp_path / "xout_written.csv"
        xout_written = req(
            "table.export",
            target,
            {
                "list": "tbl_list",
                "time_range": {"begin": "0ns", "end": "100ns"},
                "output": {"path": str(xout_csv), "file_format": "csv"},
            },
            output_format="xout",
        )
        assert xout_written.ok, xout_written.stdout_raw + xout_written.stderr_raw
        assert xout_written.stdout_raw.startswith("@xdebug.table.export.v1\n")
        assert "summary:" in xout_written.stdout_raw
        assert "output.path" in xout_written.stdout_raw
        assert "total_count" in xout_written.stdout_raw
        assert "columns:" in xout_written.stdout_raw

        zero_lim = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a", "ai_complex_top.sig_b"],
                "time_range": {"begin": "0ns", "end": "200ns"},
                "line_limit": 0,
            },
        )
        assert zero_lim.ok, zero_lim.stdout_raw + zero_lim.stderr_raw
        response_validator.validate(zero_lim.response)
        assert zero_lim.response["data"]["rows"] == []
        assert zero_lim.response["summary"]["row_count"] >= 2
        assert zero_lim.response["summary"]["response_truncated"] is True
        assert zero_lim.response["summary"]["truncation_scopes"] == ["response_rows"]

        trunc_prev = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a", "ai_complex_top.sig_b"],
                "time_range": {"begin": "0ns", "end": "200ns"},
                "line_limit": 1,
            },
        )
        assert trunc_prev.ok, trunc_prev.stdout_raw + trunc_prev.stderr_raw
        response_validator.validate(trunc_prev.response)
        assert len(trunc_prev.response["data"]["rows"]) == 1
        assert trunc_prev.response["summary"]["row_count"] >= 2
        assert trunc_prev.response["summary"]["response_truncated"] is True
        assert trunc_prev.response["summary"]["truncation_scopes"] == ["response_rows"]

        for sample_cfg in (
            {
                "kind": "clock_edge",
                "clock": "ai_complex_top.clk",
                "edge": "posedge",
                "sample_point": "after",
            },
            {
                "kind": "clock_edge",
                "clock": "ai_complex_top.clk",
                "edge": "negedge",
            },
            {
                "kind": "clock_edge",
                "clock": "ai_complex_top.clk",
                "edge": "dual",
                "sample_point": "before",
            },
        ):
            edge_res = req(
                "table.export",
                target,
                {
                    "signals": ["ai_complex_top.hs_valid", "ai_complex_top.hs_ready"],
                    "time_range": {"begin": "0ns", "end": "200ns"},
                    "sample": sample_cfg,
                    "line_limit": 10,
                },
            )
            assert edge_res.ok, edge_res.stdout_raw + edge_res.stderr_raw
            response_validator.validate(edge_res.response)
            assert edge_res.response["summary"]["row_count"] >= 5

        apb_load = req(
            "apb.config.load",
            target,
            {
                "name": "tbl_apb",
                "config": {
                    "clock": "ai_complex_top.clk",
                    "reset": {
                        "signal": "ai_complex_top.rst_n",
                        "polarity": "active_low",
                    },
                    "edge": "posedge",
                    "paddr": "ai_complex_top.counter_inc",
                    "psel": "ai_complex_top.hs_valid",
                    "penable": "ai_complex_top.hs_ready",
                    "pwrite": "ai_complex_top.sig_a",
                    "pwdata": "ai_complex_top.sig_b",
                    "prdata": "ai_complex_top.sig_b",
                },
            },
        )
        assert apb_load.ok, apb_load.stdout_raw + apb_load.stderr_raw
        apb_tbl = req(
            "table.export",
            target,
            {
                "apb": "tbl_apb",
                "time_range": {"begin": "0ns", "end": "200ns"},
                "sample": {
                    "kind": "clock_edge",
                    "clock": "ai_complex_top.clk",
                    "edge": "posedge",
                    "sample_point": "before",
                },
                "line_limit": 5,
            },
        )
        assert apb_tbl.ok, apb_tbl.stdout_raw + apb_tbl.stderr_raw
        response_validator.validate(apb_tbl.response)
        assert apb_tbl.response["summary"]["source_kind"] == "apb"
        col_paths = [c["path"] for c in apb_tbl.response["data"]["columns"]]
        assert "ai_complex_top.clk" in col_paths
        assert apb_tbl.response["summary"]["row_count"] >= 5

        # 6. Strict error rejection (zero silent-ignore params)
        bad_schema_cases = [
            # Missing signal source
            {"time_range": {"begin": "0ns", "end": "10ns"}},
            # Mutually exclusive signal sources
            {"signals": ["ai_complex_top.sig_a"], "list": "tbl_list"},
            # line_limit forbidden with output.path
            {
                "signals": ["ai_complex_top.sig_a"],
                "line_limit": 5,
                "output": {"path": str(tmp_path / "bad.csv"), "file_format": "csv"},
            },
            # file_format requires output.path
            {
                "signals": ["ai_complex_top.sig_a"],
                "output": {"file_format": "tsv"},
            },
            # sample.kind=raw forbids clock
            {
                "signals": ["ai_complex_top.sig_a"],
                "sample": {"kind": "raw", "clock": "ai_complex_top.clk"},
            },
            # sample.kind=clock_edge requires clock
            {
                "signals": ["ai_complex_top.sig_a"],
                "sample": {"kind": "clock_edge"},
            },
            # sample.kind=clock_edge forbids period
            {
                "signals": ["ai_complex_top.sig_a"],
                "sample": {
                    "kind": "clock_edge",
                    "clock": "ai_complex_top.clk",
                    "period": "10ns",
                },
            },
            # sample.kind=period forbids clock
            {
                "signals": ["ai_complex_top.sig_a"],
                "sample": {
                    "kind": "period",
                    "period": "10ns",
                    "clock": "ai_complex_top.clk",
                },
            },
            # negedge forbids sample_point
            {
                "signals": ["ai_complex_top.sig_a"],
                "sample": {
                    "kind": "clock_edge",
                    "clock": "ai_complex_top.clk",
                    "edge": "negedge",
                    "sample_point": "before",
                },
            },
        ]
        for bad_args in bad_schema_cases:
            bad = req("table.export", target, bad_args)
            assert not bad.ok, f"expected failure for {bad_args}"
            assert bad.response["error"]["code"] == "INVALID_REQUEST", bad.response

        # Missing signal -> SIGNAL_NOT_FOUND
        missing = req(
            "table.export",
            target,
            {"signals": ["ai_complex_top.does_not_exist"]},
        )
        assert not missing.ok
        assert missing.response["error"]["code"] == "SIGNAL_NOT_FOUND"

        # Non-positive period -> INVALID_TIME
        zero_per = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a"],
                "sample": {"kind": "period", "period": "0ns"},
            },
        )
        assert not zero_per.ok
        assert zero_per.response["error"]["code"] == "INVALID_TIME"

        # Round 1 regression (F-10): @cursor is an absolute time, not a period duration.
        set_cur = req(
            "waveform.cursor.set",
            target,
            {"name": "tbl_cur", "time": "50ns"},
        )
        assert set_cur.ok, set_cur.stdout_raw + set_cur.stderr_raw
        cursor_per = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a"],
                "sample": {"kind": "period", "period": "@tbl_cur"},
            },
        )
        assert not cursor_per.ok
        assert cursor_per.response["error"]["code"] == "INVALID_TIME"

        # Round 1 regression (F-08): explicit time_range.end beyond file_max must
        # clamp to file_max and never extrapolate phantom period samples past EOF.
        clamped_per = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a"],
                "time_range": {"begin": "0ns", "end": "999999ns"},
                "sample": {"kind": "period", "period": "100ns"},
                "time_unit": "ns",
                "line_limit": 100,
            },
        )
        assert clamped_per.ok, clamped_per.stdout_raw + clamped_per.stderr_raw
        response_validator.validate(clamped_per.response)
        assert clamped_per.response["summary"]["row_count"] <= 20
        assert "scan_complete" not in clamped_per.response["summary"]
    finally:
        closed = req("session.close", target, {"mode": "force"})
        assert closed.ok, closed.stdout_raw + closed.stderr_raw
