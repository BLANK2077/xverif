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

        # Round 4 regressions (P1-3, P1-4): degenerate windows (begin > file_max,
        # begin == end, period > end - begin) and skip_no_transition in clock_edge
        # and period modes (both preview and file).
        after_eof = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a"],
                "time_range": {"begin": "999999ns", "end": "999999ns"},
                "line_limit": 10,
            },
        )
        assert after_eof.ok, after_eof.stdout_raw + after_eof.stderr_raw
        response_validator.validate(after_eof.response)
        assert after_eof.response["summary"]["row_count"] == 0
        assert after_eof.response["data"]["rows"] == []

        single_pt = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a", "ai_complex_top.sig_b"],
                "time_range": {"begin": "50ns", "end": "50ns"},
                "sample": {"kind": "period", "period": "10ns"},
                "time_unit": "ns",
                "line_limit": 10,
            },
        )
        assert single_pt.ok, single_pt.stdout_raw + single_pt.stderr_raw
        response_validator.validate(single_pt.response)
        assert single_pt.response["summary"]["row_count"] == 1
        assert len(single_pt.response["data"]["rows"]) == 1
        assert single_pt.response["data"]["rows"][0][0] == "50"

        wide_per = req(
            "table.export",
            target,
            {
                "signals": ["ai_complex_top.sig_a"],
                "time_range": {"begin": "10ns", "end": "30ns"},
                "sample": {"kind": "period", "period": "500ns"},
                "time_unit": "ns",
                "line_limit": 10,
            },
        )
        assert wide_per.ok, wide_per.stdout_raw + wide_per.stderr_raw
        response_validator.validate(wide_per.response)
        assert wide_per.response["summary"]["row_count"] == 1
        assert wide_per.response["data"]["rows"][0][0] == "10"

        for s_kind, sample_obj in (
            (
                "clock_edge",
                {
                    "kind": "clock_edge",
                    "clock": "ai_complex_top.clk",
                    "edge": "posedge",
                    "sample_point": "before",
                },
            ),
            ("period", {"kind": "period", "period": "10ns"}),
        ):
            snt_csv = tmp_path / f"{s_kind}_snt.csv"
            snt_w = req(
                "table.export",
                target,
                {
                    "signals": ["ai_complex_top.sig_a", "ai_complex_top.sig_b"],
                    "time_range": {"begin": "0ns", "end": "200ns"},
                    "sample": sample_obj,
                    "skip_no_transition": True,
                    "output": {"path": str(snt_csv), "file_format": "csv"},
                },
            )
            assert snt_w.ok, snt_w.stdout_raw + snt_w.stderr_raw
            response_validator.validate(snt_w.response)
            with snt_csv.open("r", encoding="utf-8", newline="") as f:
                snt_rows = list(csv.reader(f))
            assert len(snt_rows) - 1 == snt_w.response["summary"]["row_count"]
            assert all(cell != "" for cell in snt_rows[1])
            # Preview with line_limit=2 must match first 2 written rows and exact row_count.
            snt_p = req(
                "table.export",
                target,
                {
                    "signals": ["ai_complex_top.sig_a", "ai_complex_top.sig_b"],
                    "time_range": {"begin": "0ns", "end": "200ns"},
                    "sample": sample_obj,
                    "skip_no_transition": True,
                    "line_limit": 2,
                },
            )
            assert snt_p.ok, snt_p.stdout_raw + snt_p.stderr_raw
            response_validator.validate(snt_p.response)
            assert snt_p.response["summary"]["row_count"] == snt_w.response["summary"]["row_count"]
            assert snt_p.response["data"]["rows"] == snt_rows[1:3]
            # Preview with line_limit=0 (fast O(1) skip) must report exact row_count.
            snt_p0 = req(
                "table.export",
                target,
                {
                    "signals": ["ai_complex_top.sig_a", "ai_complex_top.sig_b"],
                    "time_range": {"begin": "0ns", "end": "200ns"},
                    "sample": sample_obj,
                    "line_limit": 0,
                },
            )
            assert snt_p0.ok, snt_p0.stdout_raw + snt_p0.stderr_raw
            response_validator.validate(snt_p0.response)
            assert snt_p0.response["summary"]["row_count"] == snt_w.response["summary"]["row_count"]
            assert snt_p0.response["data"]["rows"] == []
            assert snt_p0.response["summary"]["response_truncated"] is True
    finally:
        closed = req("session.close", target, {"mode": "force"})
        assert closed.ok, closed.stdout_raw + closed.stderr_raw


@pytest.mark.contract
def test_table_export_high_signal_count_vc_iter_parity(
    cli_runner: CliRunner,
    stream_wave_fsdb: Path,
    xdebug_root: Path,
    tmp_path: Path,
) -> None:
    """Round 4 regression (P1-4): verify N > kTableVctMergeThreshold (60) uses
    TimeBasedVcIterGuard cleanly and matches VCT min-heap subset exports across
    raw, clock_edge (L2), and period modes (including skip_no_transition)."""
    response_validator = jsonschema.Draft7Validator(
        _load_schema(xdebug_root, "table.export.response.schema.json")
    )

    def req(action: str, target: dict[str, Any], args: dict[str, Any], limits: dict[str, Any] | None = None):
        payload: dict[str, Any] = {
            "api_version": "xdebug.v1",
            "action": action,
            "target": target,
            "args": args,
        }
        if limits is not None:
            payload["limits"] = limits
        return cli_runner.run(payload, output_format="json", timeout_sec=120)

    opened = req(
        "session.open",
        {"fsdb": str(stream_wave_fsdb)},
        {"name": "table_export_high_n"},
    )
    assert opened.ok, opened.stdout_raw + opened.stderr_raw
    target = {"session_id": opened.response["session"]["session_id"]}

    try:
        listed = req(
            "scope.list",
            target,
            {"path": "", "level": 8, "kind": "signal"},
            limits={"max_rows": 200},
        )
        assert listed.ok, listed.stdout_raw + listed.stderr_raw
        all_sigs = [
            item["path"]
            for item in listed.response["data"]["signals"]
            if item.get("queryable")
        ]
        assert len(all_sigs) > 60, f"expected > 60 signals, got {len(all_sigs)}"
        clk = "stream_v1_top.clk"
        assert clk in all_sigs
        non_clk_sigs = [s for s in all_sigs if s != clk]
        assert len(non_clk_sigs) > 60
        subset = [
            "stream_v1_top.vo_vld",
            "stream_v1_top.vo_data",
            "stream_v1_top.ready_vld",
            "stream_v1_top.ready_rdy",
        ]
        for s in subset:
            assert s in non_clk_sigs

        def export_csv(path: Path, signals: list[str], sample: dict[str, Any], snt: bool = False) -> tuple[dict[str, Any], list[list[str]]]:
            res = req(
                "table.export",
                target,
                {
                    "signals": signals,
                    "time_range": {"begin": "0ns", "end": "2us"},
                    "sample": sample,
                    "skip_no_transition": snt,
                    "output": {"path": str(path), "file_format": "csv"},
                },
            )
            assert res.ok, res.stdout_raw + res.stderr_raw
            response_validator.validate(res.response)
            with path.open("r", encoding="utf-8", newline="") as f:
                return res.response, list(csv.reader(f))

        # 1. clock_edge (L2 ClockEdgeCache + TimeBasedVcIterGuard vs VCT min-heap)
        for snt in (False, True):
            sample = {
                "kind": "clock_edge",
                "clock": clk,
                "edge": "posedge",
                "sample_point": "before",
            }
            _, wide_rows = export_csv(tmp_path / f"wide_clk_{snt}.csv", non_clk_sigs, sample, snt=snt)
            _, sub_rows = export_csv(tmp_path / f"sub_clk_{snt}.csv", subset, sample, snt=snt)
            assert len(wide_rows) == len(sub_rows) and len(sub_rows) > 10
            col_idx = [wide_rows[0].index(s) for s in subset]
            for r_wide, r_sub in zip(wide_rows[1:], sub_rows[1:]):
                assert r_wide[0] == r_sub[0]
                assert [r_wide[i] for i in col_idx] == r_sub[1:]

        # 2. period (period_vc_iter vs period_vct)
        per_sample = {"kind": "period", "period": "20ns"}
        _, wide_per = export_csv(tmp_path / "wide_per.csv", all_sigs, per_sample)
        _, sub_per = export_csv(tmp_path / "sub_per.csv", subset, per_sample)
        assert len(wide_per) == len(sub_per) and len(sub_per) > 10
        col_idx_p = [wide_per[0].index(s) for s in subset]
        for r_wide, r_sub in zip(wide_per[1:], sub_per[1:]):
            assert r_wide[0] == r_sub[0]
            assert [r_wide[i] for i in col_idx_p] == r_sub[1:]

        # 3. raw (time_based_vc_iter vs vct_min_heap): every subset timestamp must
        # appear in wide raw export with identical column values.
        raw_sample = {"kind": "raw"}
        _, wide_raw = export_csv(tmp_path / "wide_raw.csv", all_sigs, raw_sample)
        _, sub_raw = export_csv(tmp_path / "sub_raw.csv", subset, raw_sample)
        col_idx_r = [wide_raw[0].index(s) for s in subset]
        wide_by_time = {row[0]: [row[i] for i in col_idx_r] for row in wide_raw[1:]}
        assert len(sub_raw) > 10
        for r_sub in sub_raw[1:]:
            assert r_sub[0] in wide_by_time
            assert wide_by_time[r_sub[0]] == r_sub[1:]

        # 4. Preview fast-skip parity on N > 60 clock_edge & period (line_limit=5)
        for sample, expected_count in (
            ({"kind": "clock_edge", "clock": clk, "edge": "posedge", "sample_point": "before"}, len(sub_rows) - 1),
            (per_sample, len(sub_per) - 1),
        ):
            p_res = req(
                "table.export",
                target,
                {
                    "signals": non_clk_sigs,
                    "time_range": {"begin": "0ns", "end": "2us"},
                    "sample": sample,
                    "line_limit": 5,
                },
            )
            assert p_res.ok, p_res.stdout_raw + p_res.stderr_raw
            response_validator.validate(p_res.response)
            assert p_res.response["summary"]["row_count"] == expected_count
            assert len(p_res.response["data"]["rows"]) == 5
            assert p_res.response["summary"]["response_truncated"] is True
    finally:
        closed = req("session.close", target, {"mode": "force"})
        assert closed.ok, closed.stdout_raw + closed.stderr_raw
