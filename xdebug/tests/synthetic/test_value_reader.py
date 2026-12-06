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
    return value["bits"]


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
