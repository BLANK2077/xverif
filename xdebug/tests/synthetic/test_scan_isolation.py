from __future__ import annotations

from typing import Any
from uuid import uuid4

import pytest

from runner import CliRunner

# Window that exercises clock sampling on the shared fixture.
NARROW = {"begin": "20ns", "end": "130ns"}
# 120ns is inside the narrow window; 136ns/146ns are outside it.
PROBE_TIMES = ["120ns", "136ns", "146ns"]

CLK = "ai_complex_top.clk"
HS_VALID = "ai_complex_top.hs_valid"
HS_READY = "ai_complex_top.hs_ready"
HS_DATA = "ai_complex_top.hs_data"
COUNTER = "ai_complex_top.counter_inc"
RST_N = "ai_complex_top.rst_n"


def _run(cli_runner: CliRunner, request: dict[str, Any]) -> dict[str, Any]:
    result = cli_runner.run(request, output_format="json")
    assert result.ok, (
        f"request failed: {request}\n"
        f"response={result.response}\n"
        f"stderr tail:\n{result.stderr_raw[-2000:]}"
    )
    return result.response


def _open_session(cli_runner: CliRunner, fsdb: Any) -> str:
    name = f"scan_iso_{uuid4().hex[:10]}"
    _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"fsdb": str(fsdb)},
            "args": {"name": name},
        },
    )
    return name


def _close_session(cli_runner: CliRunner, session_id: str) -> None:
    cli_runner.run(
        {
            "api_version": "xdebug.v1",
            "action": "session.close",
            "target": {"session_id": session_id},
            "args": {"mode": "force"},
        },
        output_format="json",
    )


def _action(
    cli_runner: CliRunner,
    session_id: str,
    action: str,
    args: dict[str, Any],
) -> dict[str, Any]:
    return _run(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": action,
            "target": {"session_id": session_id},
            "args": args,
        },
    )


def _cell_value(cell: dict[str, Any]) -> str:
    if cell.get("status") != "ok":
        return str(cell.get("status"))
    value = cell["value"]
    return value if isinstance(value, str) else value["value"]


def _read(
    cli_runner: CliRunner,
    session_id: str,
    signal: str,
    times: list[str],
) -> dict[str, str]:
    response = _action(
        cli_runner,
        session_id,
        "value.at",
        {"signal": signal, "times": times},
    )
    values: dict[str, str] = {}
    for sample in response["data"]["samples"]:
        values[sample["time"]] = _cell_value(sample["values"][0])
    return values


def _snapshot(cli_runner: CliRunner, session_id: str) -> dict[str, Any]:
    return {
        signal: _read(cli_runner, session_id, signal, PROBE_TIMES)
        for signal in (CLK, HS_DATA, HS_VALID)
    }


SCAN_CASES: list[tuple[str, str, dict[str, Any]]] = [
    (
        "protocol.handshake.inspect",
        "protocol.handshake.inspect",
        {
            "clock": CLK,
            "valid": HS_VALID,
            "ready": HS_READY,
            "time_range": dict(NARROW),
        },
    ),
    (
        "signal.changes",
        "signal.changes",
        {"signal": CLK, "time_range": dict(NARROW)},
    ),
    (
        "signal.statistics",
        "signal.statistics",
        {"signal": HS_DATA, "clock": CLK, "time_range": dict(NARROW)},
    ),
    (
        "signal.stability",
        "signal.stability",
        {"signal": HS_DATA, "time_range": dict(NARROW)},
    ),
    (
        "window.verify",
        "window.verify",
        {
            "clock": CLK,
            "signals": {"v": HS_VALID},
            "conditions": [{"expr": "v == 0", "mode": "always"}],
            "time_range": dict(NARROW),
        },
    ),
    (
        "counter.statistics",
        "counter.statistics",
        {
            "clock": CLK,
            "edge": "posedge",
            "vld": RST_N,
            "cnt": COUNTER,
            "time_range": dict(NARROW),
        },
    ),
]


def _decode_full_changes(
    cli_runner: CliRunner, session_id: str
) -> dict[str, Any]:
    return _action(cli_runner, session_id, "signal.changes", {"signal": CLK})


def _decode_full_handshake(
    cli_runner: CliRunner, session_id: str
) -> dict[str, Any]:
    return _action(
        cli_runner,
        session_id,
        "protocol.handshake.inspect",
        {"clock": CLK, "valid": HS_VALID, "ready": HS_READY},
    )


@pytest.mark.synthetic
@pytest.mark.waveform
@pytest.mark.parametrize(
    "label,action,args",
    SCAN_CASES,
    ids=[case[0] for case in SCAN_CASES],
)
def test_scan_action_does_not_change_later_raw_reads(
    cli_runner: CliRunner,
    complex_wave_fsdb: Any,
    label: str,
    action: str,
    args: dict[str, Any],
) -> None:
    session_id = _open_session(cli_runner, complex_wave_fsdb)
    try:
        before = _snapshot(cli_runner, session_id)
        _action(cli_runner, session_id, action, args)
        after = _snapshot(cli_runner, session_id)
    finally:
        _close_session(cli_runner, session_id)
    assert after == before, f"{label} changed later raw value.at reads"


@pytest.mark.synthetic
@pytest.mark.waveform
def test_consecutive_mixed_actions_keep_reads_stable(
    cli_runner: CliRunner, complex_wave_fsdb: Any
) -> None:
    # A single session that interleaves every scan family with point reads.  The
    # point reads must not drift as more actions run, no matter which action ran
    # before them.
    sequence: list[tuple[str, str, dict[str, Any]]] = []
    for scan in SCAN_CASES:
        sequence.append(scan)
        sequence.append(
            (
                "value.at(clock-sampled)",
                "value.at",
                {"signal": HS_DATA, "clock": CLK, "time": "136ns"},
            )
        )
        sequence.append(
            (
                "expr.eval_at",
                "expr.eval_at",
                {
                    "expr": "d == 0",
                    "clock": CLK,
                    "time": "136ns",
                    "signals": {"d": HS_DATA},
                },
            )
        )
        sequence.append(
            (
                "verify.conditions",
                "verify.conditions",
                {
                    "clock": CLK,
                    "time": "136ns",
                    "signals": {"d": HS_DATA},
                    "conditions": [{"name": "data_nonzero", "expr": "d != 0"}],
                },
            )
        )

    session_id = _open_session(cli_runner, complex_wave_fsdb)
    try:
        baseline = _snapshot(cli_runner, session_id)
        for label, action, args in sequence:
            _action(cli_runner, session_id, action, args)
            current = _snapshot(cli_runner, session_id)
            assert current == baseline, (
                f"value.at changed after action #{label} "
                f"(action={action})"
            )
    finally:
        _close_session(cli_runner, session_id)


@pytest.mark.synthetic
@pytest.mark.waveform
@pytest.mark.parametrize(
    "decode",
    [_decode_full_changes, _decode_full_handshake],
    ids=["signal.changes", "protocol.handshake.inspect"],
)
def test_full_range_scan_after_narrow_scan_matches_fresh_session(
    cli_runner: CliRunner, complex_wave_fsdb: Any, decode: Any
) -> None:
    # Reference: a fresh session that only runs the full-range scan.
    reference_session = _open_session(cli_runner, complex_wave_fsdb)
    try:
        reference = decode(cli_runner, reference_session)
    finally:
        _close_session(cli_runner, reference_session)

    # Same scan after a narrow-window scan in the same session.
    session_id = _open_session(cli_runner, complex_wave_fsdb)
    try:
        _action(
            cli_runner,
            session_id,
            "signal.changes",
            {"signal": CLK, "time_range": dict(NARROW)},
        )
        after_narrow = decode(cli_runner, session_id)
    finally:
        _close_session(cli_runner, session_id)

    assert after_narrow["summary"] == reference["summary"]
    assert after_narrow["data"] == reference["data"]


@pytest.mark.synthetic
@pytest.mark.waveform
def test_scan_result_is_repeatable_within_one_session(
    cli_runner: CliRunner, complex_wave_fsdb: Any
) -> None:
    session_id = _open_session(cli_runner, complex_wave_fsdb)
    try:
        first = _decode_full_handshake(cli_runner, session_id)
        second = _decode_full_handshake(cli_runner, session_id)
        third = _decode_full_handshake(cli_runner, session_id)
    finally:
        _close_session(cli_runner, session_id)
    assert first["summary"] == second["summary"] == third["summary"]
    assert first["data"] == second["data"] == third["data"]


@pytest.mark.synthetic
@pytest.mark.waveform
def test_clock_sampled_read_after_scan_stays_bracketed(
    cli_runner: CliRunner, complex_wave_fsdb: Any
) -> None:
    request = {
        "signal": HS_DATA,
        "clock": CLK,
        "edge": "posedge",
        "time": "136ns",
    }

    def sample(session_id: str) -> tuple[str, bool, str | None, str | None]:
        response = _action(cli_runner, session_id, "value.at", request)
        row = response["data"]["samples"][0]
        context = row["clock_context"]
        return (
            _cell_value(row["values"][0]),
            bool(context["bracket_complete"]),
            context["next_sample_time"],
            context["previous_sample_time"],
        )

    session_id = _open_session(cli_runner, complex_wave_fsdb)
    try:
        before = sample(session_id)
        _action(
            cli_runner,
            session_id,
            "protocol.handshake.inspect",
            {
                "clock": CLK,
                "valid": HS_VALID,
                "ready": HS_READY,
                "time_range": dict(NARROW),
            },
        )
        after = sample(session_id)
    finally:
        _close_session(cli_runner, session_id)

    assert before == after
    assert after[1] is True, "clock bracket after the scan is incomplete"
    assert after[2] is not None


@pytest.mark.synthetic
@pytest.mark.waveform
def test_signal_changes_and_raw_statistics_streaming_limit_preserves_exact_totals(
    cli_runner: CliRunner, complex_wave_fsdb: Any
) -> None:
    session_id = _open_session(cli_runner, complex_wave_fsdb)
    try:
        full_changes = _action(
            cli_runner,
            session_id,
            "signal.changes",
            {"signal": CLK, "mode": "timeline", "line_limit": 500},
        )
        limited_changes = _action(
            cli_runner,
            session_id,
            "signal.changes",
            {"signal": CLK, "mode": "timeline", "line_limit": 2},
        )
        summary_changes = _action(
            cli_runner,
            session_id,
            "signal.changes",
            {"signal": CLK, "mode": "summary"},
        )

        assert full_changes["summary"]["total_count"] > 2
        for key in ("total_count", "actual_transition_count"):
            assert limited_changes["summary"][key] == full_changes["summary"][key], key
            assert summary_changes["summary"][key] == full_changes["summary"][key], key
        for key in ("initial_value", "final_value", "first_change", "last_change"):
            assert limited_changes["data"][key] == full_changes["data"][key], key
            assert summary_changes["data"][key] == full_changes["data"][key], key

        assert limited_changes["summary"]["returned_count"] == 2
        assert limited_changes["summary"]["response_truncated"] is True
        assert limited_changes["data"]["changes"] == full_changes["data"]["changes"][:2]
        assert summary_changes["summary"]["returned_count"] == 0
        assert "changes" not in summary_changes["data"]

        full_stats = _action(
            cli_runner,
            session_id,
            "signal.statistics",
            {"signal": HS_DATA, "line_limit": 500},
        )
        limited_stats = _action(
            cli_runner,
            session_id,
            "signal.statistics",
            {"signal": HS_DATA, "line_limit": 2},
        )
        for key in ("total_count", "actual_transition_count"):
            assert limited_stats["summary"][key] == full_stats["summary"][key], key
        for key in (
            "initial_value",
            "final_value",
            "first_change_time",
            "last_change_time",
            "activity",
        ):
            assert limited_stats["data"][key] == full_stats["data"][key], key
        assert len(limited_stats["data"]["evidence"]) == 2
        assert limited_stats["summary"]["returned_count"] == 2
        assert limited_stats["summary"]["response_truncated"] is True
        assert (
            limited_stats["data"]["evidence"]
            == full_stats["data"]["evidence"][:2]
        )
    finally:
        _close_session(cli_runner, session_id)
