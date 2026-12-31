from __future__ import annotations

from typing import Any

import pytest

from runner import CliRunner, RunResult


def _run(cli_runner: CliRunner, request: dict[str, Any]) -> dict[str, Any]:
    result: RunResult = cli_runner.run(request, output_format="json")
    assert result.ok, result.response
    return result.response


def _open_session(cli_runner: CliRunner, fsdb: Any, name: str) -> str:
    response = _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"fsdb": str(fsdb)},
            "args": {"name": name},
        },
    )
    return response["session"]["session_id"]


def _close_session(cli_runner: CliRunner, session_id: str) -> None:
    _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "session.close",
            "target": {"session_id": session_id},
            "args": {"mode": "force"},
        },
    )


def _value_at(
    cli_runner: CliRunner,
    session_id: str,
    *,
    signal: str,
    time: str,
    clock: str,
    edge: str = "posedge",
    sample_point: str = "before",
    edge_semantics: str,
) -> dict[str, Any]:
    return _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "value.at",
            "target": {"session_id": session_id},
            "args": {
                "signal": signal,
                "time": time,
                "clock": clock,
                "edge": edge,
                "sample_point": sample_point,
                "edge_semantics": edge_semantics,
            },
        },
    )


@pytest.fixture
def edge_session(cli_runner: CliRunner, xverif_fixture: Any) -> Any:
    fsdb = xverif_fixture("xdebug.edge_semantics") / "out" / "waves.fsdb"
    assert fsdb.is_file(), fsdb
    session_id = _open_session(cli_runner, fsdb, "edge_semantics")
    try:
        yield session_id
    finally:
        _close_session(cli_runner, session_id)


def _context(response: dict[str, Any]) -> dict[str, Any]:
    return response["data"]["samples"][0]["clock_context"]


def _middle_bits(response: dict[str, Any]) -> str:
    value = response["data"]["samples"][0]["values"][0]["value"]
    if isinstance(value, dict):
        return value["bits"]
    width_str, body = value.split("'", 1)
    width = int(width_str)
    radix, digits = body[0].lower(), body[1:].replace("_", "")
    if radix == "b":
        return digits.zfill(width)[-width:]
    if radix == "h":
        return bin(int(digits, 16))[2:].zfill(width)[-width:]
    if radix == "d":
        return bin(int(digits, 10))[2:].zfill(width)[-width:]
    raise AssertionError(f"unexpected literal: {value}")


@pytest.mark.synthetic
@pytest.mark.waveform
def test_clean_clock_strict_and_level1_agree(
    cli_runner: CliRunner, edge_session: str
) -> None:
    for semantics in ("strict", "level1"):
        response = _value_at(
            cli_runner,
            edge_session,
            signal="edge_semantics_tb.data_a",
            time="105ns",
            clock="edge_semantics_tb.clk",
            edge_semantics=semantics,
        )
        context = _context(response)
        assert context["requested_target_edge_hit"] is True
        assert context["clock_edge_kind"] == "posedge"
        assert context["previous_sample_time"] == "95ns"
        assert context["next_sample_time"] == "115ns"


@pytest.mark.synthetic
@pytest.mark.waveform
def test_strict_ignores_x_to_one_but_level1_counts(
    cli_runner: CliRunner, edge_session: str
) -> None:
    strict = _context(
        _value_at(
            cli_runner,
            edge_session,
            signal="edge_semantics_tb.clk_x",
            time="90ns",
            clock="edge_semantics_tb.clk_x",
            edge_semantics="strict",
        )
    )
    assert strict["requested_target_edge_hit"] is False
    assert strict["requested_any_edge_hit"] is False
    assert strict["previous_sample_time"] == "50ns"
    assert strict["next_sample_time"] == "120ns"

    level1_response = _value_at(
        cli_runner,
        edge_session,
        signal="edge_semantics_tb.clk_x",
        time="90ns",
        clock="edge_semantics_tb.clk_x",
        edge_semantics="level1",
    )
    level1 = _context(level1_response)
    assert level1["requested_target_edge_hit"] is True
    assert level1["clock_edge_kind"] == "posedge"
    assert level1["previous_sample_time"] == "50ns"
    # level1 treats x->1 as a posedge, so sample_point=before reads just before
    # the edge (value x) instead of the current value (1).
    assert _middle_bits(level1_response) == "x"


@pytest.mark.synthetic
@pytest.mark.waveform
def test_strict_reads_current_value_at_non_edge(
    cli_runner: CliRunner, edge_session: str
) -> None:
    response = _value_at(
        cli_runner,
        edge_session,
        signal="edge_semantics_tb.clk_x",
        time="90ns",
        clock="edge_semantics_tb.clk_x",
        edge_semantics="strict",
    )
    assert _middle_bits(response) == "1"


@pytest.mark.synthetic
@pytest.mark.waveform
def test_level1_counts_initial_high_value_as_posedge(
    cli_runner: CliRunner, edge_session: str
) -> None:
    strict = _context(
        _value_at(
            cli_runner,
            edge_session,
            signal="edge_semantics_tb.clk_high0",
            time="0ns",
            clock="edge_semantics_tb.clk_high0",
            edge_semantics="strict",
        )
    )
    assert strict["requested_target_edge_hit"] is False
    level1 = _context(
        _value_at(
            cli_runner,
            edge_session,
            signal="edge_semantics_tb.clk_high0",
            time="0ns",
            clock="edge_semantics_tb.clk_high0",
            edge_semantics="level1",
        )
    )
    assert level1["requested_target_edge_hit"] is True
    assert level1["clock_edge_kind"] == "posedge"


@pytest.mark.synthetic
@pytest.mark.waveform
def test_gated_clock_counts_edges_not_periods(
    cli_runner: CliRunner, edge_session: str
) -> None:
    response = _value_at(
        cli_runner,
        edge_session,
        signal="edge_semantics_tb.data_a",
        time="100ns",
        clock="edge_semantics_tb.clk_gated",
        edge_semantics="strict",
    )
    context = _context(response)
    assert context["previous_sample_time"] == "65ns"
    assert context["next_sample_time"] == "375ns"


@pytest.mark.synthetic
@pytest.mark.waveform
def test_x_transition_is_not_a_negedge(
    cli_runner: CliRunner, edge_session: str
) -> None:
    for semantics in ("strict", "level1"):
        context = _context(
            _value_at(
                cli_runner,
                edge_session,
                signal="edge_semantics_tb.clk_x",
                time="70ns",
                clock="edge_semantics_tb.clk_x",
                edge="negedge",
                edge_semantics=semantics,
            )
        )
        assert context["requested_target_edge_hit"] is False


def _wave_session(cli_runner: CliRunner, xverif_fixture: Any, name: str) -> str:
    fsdb = xverif_fixture("xdebug.ai_complex_wave") / "out" / "waves.fsdb"
    assert fsdb.is_file(), fsdb
    return _open_session(cli_runner, fsdb, name)


def _design_session(cli_runner: CliRunner, xverif_fixture: Any, name: str) -> str:
    resources = xverif_fixture("xdebug.active_driver") / "out"
    fsdb = resources / "waves.fsdb"
    daidir = resources / "simv.daidir"
    assert fsdb.is_file() and daidir.is_dir(), (fsdb, daidir)
    response = _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"fsdb": str(fsdb), "daidir": str(daidir)},
            "args": {"name": name},
        },
    )
    return response["session"]["session_id"]


@pytest.mark.synthetic
@pytest.mark.waveform
def test_value_at_cycle_offset_reports_origin(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    session_id = _wave_session(cli_runner, xverif_fixture, "offset_cycle")
    try:
        plain = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": session_id},
                "args": {"signal": "ai_complex_top.sig_a", "time": "100ns"},
            },
        )
        shifted = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": session_id},
                "args": {
                    "signal": "ai_complex_top.sig_a",
                    "time": "100ns",
                    "offset": {
                        "unit": "cycle",
                        "cycles": 1,
                        "clock": "ai_complex_top.clk",
                    },
                },
            },
        )
        cell = shifted["data"]["samples"][0]["values"][0]
        assert cell["origin_time"] == "105ns"
        assert shifted["summary"]["offset"]["unit"] == "cycle"
        assert shifted["summary"]["offset"]["cycles"] == 1
        plain_cell = plain["data"]["samples"][0]["values"][0]
        assert "origin_time" not in plain_cell
        assert "offset" not in plain["summary"]
    finally:
        _close_session(cli_runner, session_id)


@pytest.mark.synthetic
@pytest.mark.waveform
def test_value_at_time_offset_clamps(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    session_id = _wave_session(cli_runner, xverif_fixture, "offset_time")
    try:
        response = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": session_id},
                "args": {
                    "signal": "ai_complex_top.sig_a",
                    "time": "100ns",
                    "clock": "ai_complex_top.clk",
                    "offset": {"unit": "time", "duration": "-1000ns"},
                },
            },
        )
        cell = response["data"]["samples"][0]["values"][0]
        assert cell["origin_time"] == "0ns"
        assert cell["clamped"] is True
        offset = response["summary"]["offset"]
        assert offset["unit"] == "time"
        assert offset["discouraged"] is True
    finally:
        _close_session(cli_runner, session_id)


@pytest.mark.synthetic
@pytest.mark.waveform
def test_value_at_cycle_offset_out_of_range(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    session_id = _wave_session(cli_runner, xverif_fixture, "offset_oob")
    try:
        result = cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": session_id},
                "args": {
                    "signal": "ai_complex_top.sig_a",
                    "time": "995ns",
                    "offset": {
                        "unit": "cycle",
                        "cycles": 100,
                        "clock": "ai_complex_top.clk",
                    },
                },
            },
            output_format="json",
        )
        assert not result.ok
        assert result.response["error"]["code"] == "OFFSET_OUT_OF_RANGE"
    finally:
        _close_session(cli_runner, session_id)


@pytest.mark.synthetic
@pytest.mark.waveform
def test_entry_offsets_apply_per_signal(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    session_id = _wave_session(cli_runner, xverif_fixture, "offset_entries")
    try:
        _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "list.create",
                "target": {"session_id": session_id},
                "args": {
                    "name": "offset_pair",
                    "signals": [
                        "ai_complex_top.sig_a",
                        "ai_complex_top.sig_b",
                    ],
                },
            },
        )
        response = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": session_id},
                "args": {
                    "list": "offset_pair",
                    "time": "100ns",
                    "offset": {
                        "unit": "cycle",
                        "cycles": 1,
                        "clock": "ai_complex_top.clk",
                    },
                    "entry_offsets": {
                        "ai_complex_top.sig_b": {
                            "unit": "cycle",
                            "cycles": 2,
                            "clock": "ai_complex_top.clk",
                        }
                    },
                },
            },
        )
        cells = response["data"]["samples"][0]["values"]
        assert cells[0]["origin_time"] == "105ns"
        assert cells[1]["origin_time"] == "115ns"
        assert response["summary"]["entry_offset_count"] == 1
    finally:
        _close_session(cli_runner, session_id)


@pytest.mark.synthetic
@pytest.mark.waveform
def test_verify_and_expr_offsets_report_origin_times(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    session_id = _wave_session(cli_runner, xverif_fixture, "offset_verify")
    try:
        verify = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "verify.conditions",
                "target": {"session_id": session_id},
                "args": {
                    "time": "100ns",
                    "clock": "ai_complex_top.clk",
                    "edge": "posedge",
                    "sample_point": "before",
                    "signals": {"a": "ai_complex_top.sig_a"},
                    "conditions": [{"name": "nonzero", "expr": "a != 0"}],
                    "offset": {
                        "unit": "cycle",
                        "cycles": 1,
                        "clock": "ai_complex_top.clk",
                    },
                },
            },
        )
        assert verify["data"]["origin_times"] == {"a": "105ns"}
        expr = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "expr.eval_at",
                "target": {"session_id": session_id},
                "args": {
                    "time": "100ns",
                    "expr": "a != 0",
                    "clock": "ai_complex_top.clk",
                    "edge": "posedge",
                    "sample_point": "before",
                    "signals": {"a": "ai_complex_top.sig_a"},
                    "offset": {
                        "unit": "cycle",
                        "cycles": 1,
                        "clock": "ai_complex_top.clk",
                    },
                },
            },
        )
        assert expr["data"]["origin_times"] == {"a": "105ns"}
    finally:
        _close_session(cli_runner, session_id)


@pytest.mark.synthetic
@pytest.mark.waveform
def test_trace_active_driver_offset_reports_origin(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    session_id = _design_session(cli_runner, xverif_fixture, "offset_trace")
    try:
        response = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "trace.active_driver",
                "target": {"session_id": session_id},
                "args": {
                    "signal": "active_driver_tb.q",
                    "time": "50ns",
                    "offset": {
                        "unit": "cycle",
                        "cycles": 1,
                        "clock": "active_driver_tb.clk",
                    },
                },
            },
        )
        assert response["summary"]["origin_time"] == "55ns"
        assert response["summary"]["time"] == "50ns"
        assert response["summary"]["offset"]["cycles"] == 1
    finally:
        _close_session(cli_runner, session_id)


@pytest.mark.synthetic
@pytest.mark.waveform
def test_invalid_offset_combinations_are_rejected(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    session_id = _wave_session(cli_runner, xverif_fixture, "offset_invalid")
    bad_offsets = [
        {"unit": "cycle", "cycles": 1},
        {"unit": "cycle", "cycles": 513, "clock": "ai_complex_top.clk"},
        {"unit": "time", "duration": "5ns", "cycles": 1},
        {"unit": "time", "duration": "5 cycle(ai_complex_top.clk)"},
    ]
    try:
        for offset in bad_offsets:
            result = cli_runner.run(
                {
                    "api_version": "xdebug.v1",
                    "action": "value.at",
                    "target": {"session_id": session_id},
                    "args": {
                        "signal": "ai_complex_top.sig_a",
                        "time": "100ns",
                        "offset": offset,
                    },
                },
                output_format="json",
            )
            assert not result.ok, offset
            assert result.response["error"]["code"] in {
                "INVALID_ARGUMENT",
                "INVALID_REQUEST",
            }, (offset, result.response)
    finally:
        _close_session(cli_runner, session_id)


def _set_cursor(
    cli_runner: CliRunner, session_id: str, name: str, time: str
) -> None:
    _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "waveform.cursor.set",
            "target": {"session_id": session_id},
            "args": {"name": name, "time": time},
        },
    )


@pytest.mark.synthetic
@pytest.mark.waveform
def test_cursor_cycle_offset_uses_edge_rank(
    cli_runner: CliRunner, edge_session: str
) -> None:
    _set_cursor(cli_runner, edge_session, "c100", "100ns")
    plus = _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "value.at",
            "target": {"session_id": edge_session},
            "args": {
                "signal": "edge_semantics_tb.data_a",
                "time": "@c100+1cycle(edge_semantics_tb.clk_gated)",
            },
        },
    )
    assert plus["data"]["samples"][0]["time"] == "375ns"
    minus = _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "value.at",
            "target": {"session_id": edge_session},
            "args": {
                "signal": "edge_semantics_tb.data_a",
                "time": "@c100-1cycle(edge_semantics_tb.clk_gated)",
            },
        },
    )
    assert minus["data"]["samples"][0]["time"] == "65ns"


@pytest.mark.synthetic
@pytest.mark.waveform
def test_cursor_cycle_offset_uses_strict_edges(
    cli_runner: CliRunner, edge_session: str
) -> None:
    _set_cursor(cli_runner, edge_session, "cx", "90ns")
    response = _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "value.at",
            "target": {"session_id": edge_session},
            "args": {
                "signal": "edge_semantics_tb.data_a",
                "time": "@cx+1cycle(edge_semantics_tb.clk_x)",
            },
        },
    )
    # strict ignores x->1 at 90ns, so the next posedge after the 50ns edge is
    # 120ns; the legacy level1 semantics would have resolved 90ns.
    assert response["data"]["samples"][0]["time"] == "120ns"


@pytest.mark.synthetic
@pytest.mark.waveform
def test_cursor_cycle_offset_out_of_range(
    cli_runner: CliRunner, edge_session: str
) -> None:
    _set_cursor(cli_runner, edge_session, "c0", "5ns")
    result = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "value.at",
            "target": {"session_id": edge_session},
            "args": {
                "signal": "edge_semantics_tb.data_a",
                "time": "@c0-1cycle(edge_semantics_tb.clk_gated)",
            },
        },
        output_format="json",
    )
    assert not result.ok
    assert result.response["error"]["code"] == "INVALID_TIME"
    assert "TIME_OUT_OF_RANGE" in result.response["error"]["message"]


@pytest.mark.synthetic
@pytest.mark.waveform
def test_range_scanner_uses_strict_edges(
    cli_runner: CliRunner, edge_session: str
) -> None:
    strict = _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "signal.statistics",
            "target": {"session_id": edge_session},
            "args": {
                "signal": "edge_semantics_tb.data_a",
                "clock": "edge_semantics_tb.clk_x",
                "edge": "posedge",
                "time_range": {"begin": "80ns", "end": "100ns"},
            },
        },
    )
    # clk_x only has x->1 at 90ns in this window; strict must ignore it.
    assert strict["summary"]["sample_count"] == 0
    clean = _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "signal.statistics",
            "target": {"session_id": edge_session},
            "args": {
                "signal": "edge_semantics_tb.data_a",
                "clock": "edge_semantics_tb.clk_x",
                "edge": "posedge",
                "time_range": {"begin": "40ns", "end": "60ns"},
            },
        },
    )
    assert clean["summary"]["sample_count"] == 1
    point = _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "value.at",
            "target": {"session_id": edge_session},
            "args": {
                "signal": "edge_semantics_tb.data_a",
                "time": "90ns",
                "clock": "edge_semantics_tb.clk_x",
                "edge": "posedge",
            },
        },
    )
    assert point["data"]["samples"][0]["clock_context"]["requested_target_edge_hit"] is False

@pytest.mark.synthetic
@pytest.mark.waveform
def test_entry_offsets_reject_unknown_key(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    fsdb = xverif_fixture("xdebug.ai_complex_wave") / "out" / "waves.fsdb"
    session_id = _open_session(cli_runner, fsdb, "offset_unknown")
    try:
        _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "list.create",
                "target": {"session_id": session_id},
                "args": {
                    "name": "offset_pair",
                    "signals": [
                        "ai_complex_top.sig_a",
                        "ai_complex_top.sig_b",
                    ],
                },
            },
        )
        result = cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": session_id},
                "args": {
                    "list": "offset_pair",
                    "time": "100ns",
                    "entry_offsets": {
                        "ai_complex_top.missing": {
                            "unit": "cycle",
                            "cycles": 1,
                            "clock": "ai_complex_top.clk",
                        }
                    },
                },
            },
            output_format="json",
        )
        assert result.ok is False
        error = result.response["error"]
        assert error["code"] == "INVALID_ARGUMENT"
        assert error["invalid_arg"] == "args.entry_offsets.ai_complex_top.missing"
        assert "ai_complex_top.sig_a" in error["available_values"]
        assert "ai_complex_top.sig_b" in error["available_values"]
    finally:
        _close_session(cli_runner, session_id)


@pytest.mark.synthetic
@pytest.mark.waveform
def test_session_open_per_session_cache_overrides_and_256gib_cap(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    fsdb = xverif_fixture("xdebug.ai_complex_wave") / "out" / "waves.fsdb"
    assert fsdb.is_file(), fsdb
    max_256g = 256 * 1024 * 1024 * 1024

    # Soft > default hard (2 GiB) without raising hard limit fails closed with INVALID_ARGUMENT.
    bad_soft = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"fsdb": str(fsdb)},
            "args": {
                "name": "cache_override_bad_soft",
                "analysis_cache_max_bytes": 4 * 1024 * 1024 * 1024,
            },
        },
        output_format="json",
    )
    assert not bad_soft.ok, bad_soft.response
    assert bad_soft.response["error"]["code"] == "INVALID_ARGUMENT"

    # Hard < default soft (1 GiB) without lowering soft limit also fails closed with INVALID_ARGUMENT.
    bad_hard = cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"fsdb": str(fsdb)},
            "args": {
                "name": "cache_override_bad_hard",
                "analysis_cache_hard_max_bytes": 512 * 1024 * 1024,
            },
        },
        output_format="json",
    )
    assert not bad_hard.ok, bad_hard.response
    assert bad_hard.response["error"]["code"] == "INVALID_ARGUMENT"
    assert bad_hard.response["error"]["invalid_arg"] == "args.analysis_cache_hard_max_bytes"
    assert "[1, 274877906944]" in bad_hard.response["error"].get("expected", "")

    # Invalid XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES (including surrounding whitespace) fails with INVALID_CONFIG.
    prev_clock_env = cli_runner.base_env.get("XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES")
    try:
        cli_runner.base_env["XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES"] = " 64 "
        bad_clk_env = cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": str(fsdb)},
                "args": {"name": "cache_override_bad_clk_env"},
            },
            output_format="json",
        )
        assert not bad_clk_env.ok, bad_clk_env.response
        assert bad_clk_env.response["error"]["code"] == "INVALID_CONFIG"
        assert bad_clk_env.response["error"]["config_key"] == "XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES"
    finally:
        if prev_clock_env is None:
            cli_runner.base_env.pop("XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES", None)
        else:
            cli_runner.base_env["XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES"] = prev_clock_env

    # Above 256 GiB (including uint64 values > INT64_MAX) fails cleanly without signed wrap.
    for over_val in (max_256g + 1, 1 << 63, (1 << 64) - 1):
        bad_max = cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": str(fsdb)},
                "args": {
                    "name": "cache_override_over_256g",
                    "npi_vc_cache_max_bytes": over_val,
                },
            },
            output_format="json",
        )
        assert not bad_max.ok, (over_val, bad_max.response)

    # Explicit per-session overrides up to 256 GiB (and explicit 0) open cleanly and isolate per session.
    sid_big = "cache_override_big_256g"
    sid_zero = "cache_override_zero"
    sid_default = "cache_override_default"
    sid_override_bad_env = "cache_override_masks_bad_env"
    prev_vc_env = cli_runner.base_env.get("XDEBUG_NPI_VC_CACHE_MAX_BYTES")
    try:
        opened_big = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": str(fsdb)},
                "args": {
                    "name": sid_big,
                    "npi_vc_cache_max_bytes": max_256g,
                    "analysis_cache_max_bytes": 4 * 1024 * 1024 * 1024,
                    "analysis_cache_hard_max_bytes": max_256g,
                    "clock_edge_cache_max_bytes": max_256g,
                },
            },
        )
        assert opened_big["ok"] is True

        opened_zero = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": str(fsdb)},
                "args": {
                    "name": sid_zero,
                    "npi_vc_cache_max_bytes": 0,
                    "analysis_cache_max_bytes": 0,
                    "clock_edge_cache_max_bytes": 0,
                },
            },
        )
        assert opened_zero["ok"] is True

        opened_def = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": str(fsdb)},
                "args": {"name": sid_default},
            },
        )
        assert opened_def["ok"] is True

        # Explicit override succeeds even when parent env holds an invalid value for that same key,
        # while omitting the override still fails closed with INVALID_CONFIG.
        cli_runner.base_env["XDEBUG_NPI_VC_CACHE_MAX_BYTES"] = "bad"
        opened_masked = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": str(fsdb)},
                "args": {
                    "name": sid_override_bad_env,
                    "npi_vc_cache_max_bytes": 64 * 1024 * 1024,
                },
            },
        )
        assert opened_masked["ok"] is True
        unmasked_fail = cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": str(fsdb)},
                "args": {"name": "cache_override_unmasked_bad_env"},
            },
            output_format="json",
        )
        assert not unmasked_fail.ok
        assert unmasked_fail.response["error"]["code"] == "INVALID_CONFIG"
        if prev_vc_env is None:
            cli_runner.base_env.pop("XDEBUG_NPI_VC_CACHE_MAX_BYTES", None)
        else:
            cli_runner.base_env["XDEBUG_NPI_VC_CACHE_MAX_BYTES"] = prev_vc_env

        # Verify engine lifecycle logs confirm exact per-session cache isolation (zero parent env leak).
        def _lifecycle_events(sid: str) -> dict[str, dict[str, Any]]:
            import json
            from pathlib import Path

            home_dir = Path(cli_runner.base_env["HOME"])
            sessions_root = home_dir / ".xverif" / "xdebug" / "engine" / "sessions"
            found: dict[str, dict[str, Any]] = {}
            for log_file in sessions_root.glob("*/owners/*/logs/lifecycle.ndjson"):
                for line in log_file.read_text(encoding="utf-8").splitlines():
                    if not line.strip():
                        continue
                    evt = json.loads(line)
                    if evt.get("session_id") == sid and evt.get("phase") in {
                        "npi_vc_cache.initialized",
                        "analysis_cache.initialized",
                        "clock_edge_cache.initialized",
                    }:
                        found[evt["phase"]] = evt.get("context", {})
            return found

        big_evts = _lifecycle_events(sid_big)
        assert big_evts["npi_vc_cache.initialized"]["max_bytes"] == max_256g
        assert big_evts["analysis_cache.initialized"]["soft_max_bytes"] == 4 * 1024 * 1024 * 1024
        assert big_evts["analysis_cache.initialized"]["hard_max_bytes"] == max_256g
        assert big_evts["clock_edge_cache.initialized"]["max_bytes"] == max_256g

        zero_evts = _lifecycle_events(sid_zero)
        assert zero_evts["npi_vc_cache.initialized"]["max_bytes"] == 0
        assert zero_evts["analysis_cache.initialized"]["soft_max_bytes"] == 0
        assert zero_evts["clock_edge_cache.initialized"]["max_bytes"] == 0

        def_evts = _lifecycle_events(sid_default)
        assert def_evts["npi_vc_cache.initialized"]["max_bytes"] == 64 * 1024 * 1024
        assert def_evts["analysis_cache.initialized"]["soft_max_bytes"] == 1024 * 1024 * 1024
        assert def_evts["analysis_cache.initialized"]["hard_max_bytes"] == 2 * 1024 * 1024 * 1024
        assert def_evts["clock_edge_cache.initialized"]["max_bytes"] == 64 * 1024 * 1024

        # Verify both sessions return identical values.
        val_req = lambda sid: {
            "api_version": "xdebug.v1",
            "action": "value.at",
            "target": {"session_id": sid},
            "args": {"signal": "ai_complex_top.sig_a", "time": "20ns"},
        }
        assert _run(cli_runner, val_req(sid_big))["data"] == _run(
            cli_runner, val_req(sid_default)
        )["data"]
    finally:
        if prev_vc_env is None:
            cli_runner.base_env.pop("XDEBUG_NPI_VC_CACHE_MAX_BYTES", None)
        else:
            cli_runner.base_env["XDEBUG_NPI_VC_CACHE_MAX_BYTES"] = prev_vc_env
        _close_session(cli_runner, sid_big)
        _close_session(cli_runner, sid_zero)
        _close_session(cli_runner, sid_default)
        _close_session(cli_runner, sid_override_bad_env)


@pytest.mark.synthetic
@pytest.mark.waveform
def test_vc_cache_max_bytes_invalid_value_fails_session_open(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    fsdb = xverif_fixture("xdebug.ai_complex_wave") / "out" / "waves.fsdb"
    assert fsdb.is_file(), fsdb
    prev = cli_runner.base_env.get("XDEBUG_NPI_VC_CACHE_MAX_BYTES")
    try:
        for invalid in ("", " 64", "+64", "-1", "not_a_number"):
            cli_runner.base_env["XDEBUG_NPI_VC_CACHE_MAX_BYTES"] = invalid
            result = cli_runner.run(
                {
                    "api_version": "xdebug.v1",
                    "action": "session.open",
                    "target": {"fsdb": str(fsdb)},
                    "args": {"name": "vc_cache_invalid_env"},
                },
                output_format="json",
            )
            assert not result.ok, (invalid, result.response)
            err = result.response["error"]
            assert err["code"] == "INVALID_CONFIG", (invalid, err)
            assert err["config_key"] == "XDEBUG_NPI_VC_CACHE_MAX_BYTES", (invalid, err)
            assert err["recoverable"] is False, (invalid, err)
            assert "XDEBUG_NPI_VC_CACHE_MAX_BYTES" in err.get("startup_reason", ""), (invalid, err)
    finally:
        if prev is None:
            cli_runner.base_env.pop("XDEBUG_NPI_VC_CACHE_MAX_BYTES", None)
        else:
            cli_runner.base_env["XDEBUG_NPI_VC_CACHE_MAX_BYTES"] = prev


@pytest.mark.synthetic
@pytest.mark.waveform
def test_vc_cache_zero_budget_preserves_repeated_and_combined_queries(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    ref_sid = _design_session(cli_runner, xverif_fixture, "vc_cache_ref")
    try:
        ref_raw = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": ref_sid},
                "args": {"signal": "active_driver_tb.q", "time": "50ns"},
            },
        )
        ref_clk = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": ref_sid},
                "args": {
                    "signal": "active_driver_tb.q",
                    "time": "50ns",
                    "clock": "active_driver_tb.clk",
                    "edge": "posedge",
                },
            },
        )
        ref_trace = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "trace.active_driver",
                "target": {"session_id": ref_sid},
                "args": {"signal": "active_driver_tb.q", "time": "50ns"},
            },
        )
    finally:
        _close_session(cli_runner, ref_sid)

    prev = cli_runner.base_env.get("XDEBUG_NPI_VC_CACHE_MAX_BYTES")
    cli_runner.base_env["XDEBUG_NPI_VC_CACHE_MAX_BYTES"] = "0"
    zero_sid: str | None = None
    try:
        zero_sid = _design_session(cli_runner, xverif_fixture, "vc_cache_zero")
        for _ in range(2):
            cur_raw = _run(
                cli_runner,
                {
                    "api_version": "xdebug.v1",
                    "action": "value.at",
                    "target": {"session_id": zero_sid},
                    "args": {"signal": "active_driver_tb.q", "time": "50ns"},
                },
            )
            cur_clk = _run(
                cli_runner,
                {
                    "api_version": "xdebug.v1",
                    "action": "value.at",
                    "target": {"session_id": zero_sid},
                    "args": {
                        "signal": "active_driver_tb.q",
                        "time": "50ns",
                        "clock": "active_driver_tb.clk",
                        "edge": "posedge",
                    },
                },
            )
            cur_trace = _run(
                cli_runner,
                {
                    "api_version": "xdebug.v1",
                    "action": "trace.active_driver",
                    "target": {"session_id": zero_sid},
                    "args": {"signal": "active_driver_tb.q", "time": "50ns"},
                },
            )
            assert cur_raw["data"] == ref_raw["data"]
            assert cur_clk["data"] == ref_clk["data"]
            assert cur_trace["summary"] == ref_trace["summary"]
            assert cur_trace["data"] == ref_trace["data"]
    finally:
        if zero_sid is not None:
            _close_session(cli_runner, zero_sid)
        if prev is None:
            cli_runner.base_env.pop("XDEBUG_NPI_VC_CACHE_MAX_BYTES", None)
        else:
            cli_runner.base_env["XDEBUG_NPI_VC_CACHE_MAX_BYTES"] = prev


@pytest.mark.synthetic
@pytest.mark.waveform
def test_vc_cache_zero_budget_works_over_file_transport(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    fsdb = xverif_fixture("xdebug.ai_complex_wave") / "out" / "waves.fsdb"
    assert fsdb.is_file(), fsdb
    prev = cli_runner.base_env.get("XDEBUG_NPI_VC_CACHE_MAX_BYTES")
    cli_runner.base_env["XDEBUG_NPI_VC_CACHE_MAX_BYTES"] = "0"
    session_id: str | None = None
    try:
        opened = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "session.open",
                "target": {"fsdb": str(fsdb)},
                "args": {"name": "vc_cache_zero_file", "transport": "file"},
            },
        )
        session_id = opened["session"]["session_id"]
        first = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": session_id},
                "args": {
                    "signal": "ai_complex_top.sig_a",
                    "time": "100ns",
                    "clock": "ai_complex_top.clk",
                    "edge": "posedge",
                },
            },
        )
        second = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": session_id},
                "args": {
                    "signal": "ai_complex_top.sig_a",
                    "time": "100ns",
                    "clock": "ai_complex_top.clk",
                    "edge": "posedge",
                },
            },
        )
        assert second["data"] == first["data"]
    finally:
        if session_id is not None:
            _close_session(cli_runner, session_id)
        if prev is None:
            cli_runner.base_env.pop("XDEBUG_NPI_VC_CACHE_MAX_BYTES", None)
        else:
            cli_runner.base_env["XDEBUG_NPI_VC_CACHE_MAX_BYTES"] = prev


@pytest.mark.synthetic
@pytest.mark.waveform
def test_multi_timestamp_clock_sampled_value_at_matches_single_point(
    cli_runner: CliRunner, edge_session: str
) -> None:
    # edge_semantics_tb.clk toggles every 5ns across [0, 1000ns] (200 transitions /
    # 100 posedges / 100 negedges), so jumps between 5ns and 995ns exceed the
    # 64-step linear scan cap in BOTH forward and backward directions for BOTH
    # strict and level1 semantics.
    cases = [
        ("edge_semantics_tb.clk", "posedge", "strict", ["5ns", "995ns", "15ns", "505ns"]),
        ("edge_semantics_tb.clk", "negedge", "strict", ["990ns", "10ns", "980ns", "500ns"]),
        ("edge_semantics_tb.clk", "posedge", "level1", ["5ns", "995ns", "15ns", "505ns"]),
        ("edge_semantics_tb.clk", "dual", "level1", ["0ns", "995ns", "15ns", "500ns"]),
        ("edge_semantics_tb.clk_high0", "posedge", "strict", ["0ns", "985ns", "10ns"]),
        ("edge_semantics_tb.clk_high0", "posedge", "level1", ["0ns", "985ns", "10ns"]),
        ("edge_semantics_tb.clk_gated", "posedge", "strict", ["380ns", "5ns", "100ns"]),
        ("edge_semantics_tb.clk_x", "posedge", "strict", ["120ns", "90ns", "50ns"]),
        ("edge_semantics_tb.clk_x", "posedge", "level1", ["120ns", "90ns", "50ns"]),
    ]
    for clock, edge, semantics, times in cases:
        batch = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": edge_session},
                "args": {
                    "signal": "edge_semantics_tb.data_a",
                    "times": times,
                    "clock": clock,
                    "edge": edge,
                    "sample_point": "before",
                    "edge_semantics": semantics,
                },
            },
        )
        batch_samples = batch["data"]["samples"]
        assert len(batch_samples) == len(times)
        for sample, ts in zip(batch_samples, times):
            single = _value_at(
                cli_runner,
                edge_session,
                signal="edge_semantics_tb.data_a",
                time=ts,
                clock=clock,
                edge=edge,
                edge_semantics=semantics,
            )
            assert sample == single["data"]["samples"][0], (clock, edge, semantics, ts)

    # Also verify cycle-offset resolution across a >64-step re-anchor jump.
    offset_times = ["5ns", "975ns", "15ns"]
    offset_batch = _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "value.at",
            "target": {"session_id": edge_session},
            "args": {
                "signal": "edge_semantics_tb.data_a",
                "times": offset_times,
                "offset": {
                    "unit": "cycle",
                    "cycles": 1,
                    "clock": "edge_semantics_tb.clk",
                },
            },
        },
    )
    for sample, ts in zip(offset_batch["data"]["samples"], offset_times):
        single = _run(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": edge_session},
                "args": {
                    "signal": "edge_semantics_tb.data_a",
                    "time": ts,
                    "offset": {
                        "unit": "cycle",
                        "cycles": 1,
                        "clock": "edge_semantics_tb.clk",
                    },
                },
            },
        )
        assert sample == single["data"]["samples"][0], ts


@pytest.mark.synthetic
@pytest.mark.waveform
def test_scope_list_bounded_top_k_matches_full_list(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    session_id = _design_session(cli_runner, xverif_fixture, "scope_list_topk")
    try:
        for source in ("wave", "design", "merged"):
            full = _run(
                cli_runner,
                {
                    "api_version": "xdebug.v1",
                    "action": "scope.list",
                    "target": {"session_id": session_id},
                    "args": {
                        "source": source,
                        "path": "active_driver_tb",
                        "level": 2,
                        "kind": "all",
                    },
                    "limits": {"max_rows": 500},
                },
            )
            total_count = full["summary"]["total_count"]
            assert total_count >= 4, (source, full["summary"])

            def _flatten(resp: dict[str, Any]) -> list[dict[str, Any]]:
                data = resp["data"]
                items: list[dict[str, Any]] = []
                for key in ("modules", "ports", "signals"):
                    items.extend(data.get(key, []))
                items.sort(key=lambda item: (item["path"], item["kind"]))
                return items

            full_items = _flatten(full)
            assert len(full_items) == total_count

            one = _run(
                cli_runner,
                {
                    "api_version": "xdebug.v1",
                    "action": "scope.list",
                    "target": {"session_id": session_id},
                    "args": {
                        "source": source,
                        "path": "active_driver_tb",
                        "level": 2,
                        "kind": "all",
                    },
                    "limits": {"max_rows": 1},
                },
            )
            assert one["summary"]["returned_count"] == 1
            assert one["summary"]["total_count"] == total_count
            assert one["summary"]["total_module_count"] == full["summary"]["total_module_count"]
            assert one["summary"]["total_port_count"] == full["summary"]["total_port_count"]
            assert one["summary"]["total_signal_count"] == full["summary"]["total_signal_count"]
            assert one["summary"]["visited_count"] == full["summary"]["visited_count"]
            assert one["summary"]["response_truncated"] is True
            assert _flatten(one) == full_items[:1]

            top3 = _run(
                cli_runner,
                {
                    "api_version": "xdebug.v1",
                    "action": "scope.list",
                    "target": {"session_id": session_id},
                    "args": {
                        "source": source,
                        "path": "active_driver_tb",
                        "level": 2,
                        "kind": "all",
                    },
                    "limits": {"max_rows": 3},
                },
            )
            assert top3["summary"]["returned_count"] == 3
            assert top3["summary"]["total_count"] == total_count
            assert top3["summary"]["total_module_count"] == full["summary"]["total_module_count"]
            assert top3["summary"]["total_port_count"] == full["summary"]["total_port_count"]
            assert top3["summary"]["total_signal_count"] == full["summary"]["total_signal_count"]
            assert top3["summary"]["visited_count"] == full["summary"]["visited_count"]
            assert top3["summary"]["response_truncated"] is True
            assert _flatten(top3) == full_items[:3]

            filtered_full = _run(
                cli_runner,
                {
                    "api_version": "xdebug.v1",
                    "action": "scope.list",
                    "target": {"session_id": session_id},
                    "args": {
                        "source": source,
                        "path": "active_driver_tb",
                        "level": 2,
                        "kind": "all",
                        "exclude_patterns": ["*clk"],
                    },
                    "limits": {"max_rows": 500},
                },
            )
            filtered_items = _flatten(filtered_full)
            assert all(item["name"] != "clk" for item in filtered_items)
            if len(filtered_items) >= 2:
                filtered_one = _run(
                    cli_runner,
                    {
                        "api_version": "xdebug.v1",
                        "action": "scope.list",
                        "target": {"session_id": session_id},
                        "args": {
                            "source": source,
                            "path": "active_driver_tb",
                            "level": 2,
                            "kind": "all",
                            "exclude_patterns": ["*clk"],
                        },
                        "limits": {"max_rows": 1},
                    },
                )
                assert filtered_one["summary"]["total_count"] == len(filtered_items)
                assert _flatten(filtered_one) == filtered_items[:1]
    finally:
        _close_session(cli_runner, session_id)

