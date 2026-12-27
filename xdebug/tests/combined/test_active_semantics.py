from __future__ import annotations

import json
import re
from pathlib import Path
from typing import Any

import pytest

from runner import ArtifactWriter, CliRunner, RunResult


DATA_POINTER = "/data"


def _require_success(
    result: RunResult,
    *,
    case_name: str,
    artifact_root: Path,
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
    extra: dict[str, Any] | None = None,
) -> dict[str, Any]:
    result = cli_runner.run(request, timeout_sec=120)
    return _require_success(
        result,
        case_name=case_name,
        artifact_root=artifact_root,
        extra=extra,
    )


def _xout(
    cli_runner: CliRunner,
    request: dict[str, Any],
    *,
    case_name: str,
    artifact_root: Path,
    extra: dict[str, Any] | None = None,
) -> str:
    result = cli_runner.run(request, output_format="xout", timeout_sec=120)
    if result.returncode == 0 and not result.timed_out and isinstance(result.response, str):
        return result.response
    artifact_dir = ArtifactWriter(artifact_root).write(
        case_name,
        result,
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


def _marker_lines(source: Path) -> dict[str, int]:
    markers: dict[str, int] = {}
    pattern = re.compile(r"//\s*([A-Z][A-Z0-9_]+)")
    for line_no, line in enumerate(source.read_text(encoding="utf-8").splitlines(), 1):
        match = pattern.search(line)
        if match:
            markers[match.group(1)] = line_no
    return markers


@pytest.mark.combined
@pytest.mark.active_trace
@pytest.mark.synthetic
@pytest.mark.regression
@pytest.mark.slow
def test_active_trace_semantic_branches_and_gates(
    cli_runner: CliRunner,
    xdebug_root: Path,
    artifact_root: Path,
    xverif_fixture: Any,
) -> None:
    fixture_dir = xdebug_root / "testdata" / "combined" / "active_semantics"
    source = fixture_dir / "active_semantics_tb.sv"
    marker_lines = _marker_lines(source)

    resources = xverif_fixture("xdebug.active_semantics")
    daidir = resources / "out" / "simv.daidir"
    fsdb = resources / "out" / "waves.fsdb"
    assert daidir.is_dir()
    assert fsdb.is_file() and fsdb.stat().st_size > 0

    open_response = _query(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {"daidir": str(daidir), "fsdb": str(fsdb)},
            "args": {"name": "active_semantics"},
        },
        case_name="active_semantics_session_open",
        artifact_root=artifact_root,
    )
    session = open_response["session"]
    session_id = session["session_id"]

    def active_driver(
        signal: str,
        requested_time: str,
        *,
        limits: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        request: dict[str, Any] = {
            "api_version": "xdebug.v1",
            "action": "trace.active_driver",
            "target": {"session_id": session_id},
            "args": {
                "signal": signal,
                "time": requested_time,
            },
        }
        if limits is not None:
            request["limits"] = limits
        return _query(
            cli_runner,
            request,
            case_name="active-semantics-" + signal.rsplit(".", 1)[-1],
            artifact_root=artifact_root,
            extra={"marker_lines": marker_lines, "request": request},
        )

    def active_driver_chain(
        signal: str,
        requested_time: str,
        *,
        limits: dict[str, Any] | None = None,
    ) -> dict[str, Any]:
        request: dict[str, Any] = {
            "api_version": "xdebug.v1",
            "action": "trace.active_driver_chain",
            "target": {"session_id": session_id},
            "args": {
                "signal": signal,
                "time": requested_time,
            },
        }
        if limits is not None:
            request["limits"] = limits
        return _query(
            cli_runner,
            request,
            case_name="active-chain-" + signal.rsplit(".", 1)[-1],
            artifact_root=artifact_root,
            extra={"marker_lines": marker_lines, "request": request},
        )

    def active_driver_xout(signal: str, requested_time: str) -> str:
        request: dict[str, Any] = {
            "api_version": "xdebug.v1",
            "action": "trace.active_driver",
            "target": {"session_id": session_id},
            "args": {
                "signal": signal,
                "time": requested_time,
            },
        }
        return _xout(
            cli_runner,
            request,
            case_name="active-driver-xout-" + signal.rsplit(".", 1)[-1],
            artifact_root=artifact_root,
            extra={"marker_lines": marker_lines, "request": request},
        )

    def active_driver_chain_xout(signal: str, requested_time: str) -> str:
        request: dict[str, Any] = {
            "api_version": "xdebug.v1",
            "action": "trace.active_driver_chain",
            "target": {"session_id": session_id},
            "args": {
                "signal": signal,
                "time": requested_time,
            },
        }
        return _xout(
            cli_runner,
            request,
            case_name="active-driver-chain-xout-" + signal.rsplit(".", 1)[-1],
            artifact_root=artifact_root,
            extra={"marker_lines": marker_lines, "request": request},
        )

    def _active_lines(item: dict[str, Any]) -> list[int]:
        return [
            row["line"]
            for row in item.get("source_context", [])
            if row.get("active") is True
        ]

    def _path_lines(response: dict[str, Any]) -> set[int]:
        lines: set[int] = set()
        for item in response.get("data", {}).get("paths", []):
            lines.update(_active_lines(item))
        return lines

    def _assert_source_paths(response: dict[str, Any], *, min_count: int = 1) -> None:
        paths = response.get("data", {}).get("paths", [])
        assert isinstance(paths, list)
        assert len(paths) >= min_count
        assert response["summary"]["returned_count"] == len(paths)
        assert response["summary"]["total_count"] >= len(paths)
        for item in paths:
            assert item.get("signal_path")
            assert _active_lines(item)

    def _assert_path_line(response: dict[str, Any], marker: str) -> None:
        _assert_source_paths(response)
        assert marker_lines[marker] in _path_lines(response)

    try:
        mux_b = active_driver("active_semantics_tb.u_dut.mux_y", "26ns")
        _assert_path_line(mux_b, "MUX_ACTIVE_B")
        assert marker_lines["MUX_ACTIVE_A"] not in _path_lines(mux_b)

        en_hold = active_driver("active_semantics_tb.u_dut.q_en", "26ns")
        _assert_path_line(en_hold, "ENABLE_Q_EN_DATA")
        assert en_hold["summary"]["active_time"] == "15ns"
        assert marker_lines["HOLD_Q_EN"] not in _path_lines(en_hold)

        handshake_hold = active_driver(
            "active_semantics_tb.u_dut.handshake_q", "26ns"
        )
        _assert_path_line(handshake_hold, "HANDSHAKE_PAYLOAD")
        assert handshake_hold["summary"]["active_time"] == "15ns"

        handshake_payload = active_driver(
            "active_semantics_tb.u_dut.handshake_q", "36ns"
        )
        _assert_path_line(handshake_payload, "HANDSHAKE_PAYLOAD")
        assert handshake_payload["summary"]["active_time"] == "35ns"

        arbiter_winner_1 = active_driver("active_semantics_tb.u_dut.arb_q", "26ns")
        _assert_path_line(arbiter_winner_1, "ARB_WINNER_1")
        assert marker_lines["ARB_WINNER_0"] not in _path_lines(arbiter_winner_1)

        arbiter_idle = active_driver("active_semantics_tb.u_dut.arb_q", "36ns")
        _assert_path_line(arbiter_idle, "ARB_IDLE")

        analysis_limited = active_driver(
            "active_semantics_tb.u_dut.q_en",
            "16ns",
            limits={"max_nodes": 1},
        )
        assert analysis_limited["summary"]["analysis_complete"] is False
        assert "response_truncated" not in analysis_limited["summary"]
        assert "analysis_trace" in analysis_limited["summary"]["truncation_scopes"]

        chain = active_driver_chain(
            "active_semantics_tb.u_dut.chain_out",
            "26ns",
        )
        assert "text" not in chain["data"]
        assert "chain" not in chain["data"]
        assert chain["summary"]["total_count"] == 4
        assert chain["summary"]["returned_count"] == 4
        assert chain["summary"]["termination"] == "assignment"
        assert chain["summary"]["termination_detail"] == "constant_or_no_rhs_signal"
        hops = chain["data"]["hops"]
        assert [hop["index"] for hop in hops] == [0, 1, 2, 3]
        assert [_active_lines(hop)[0] for hop in hops] == [
            marker_lines["CHAIN_OUT_ASSIGN"],
            marker_lines["CHAIN_MID_ASSIGN"],
            marker_lines["CHAIN_SRC_DRIVE"],
            marker_lines["CHAIN_SRC_DRIVE"],
        ]
        for hop in hops:
            assert hop["signal_path"]

        ambiguous_rhs = active_driver_chain(
            "active_semantics_tb.u_dut.ambiguous_rhs_out",
            "26ns",
        )
        assert ambiguous_rhs["summary"]["termination"] == "ambiguous"
        assert ambiguous_rhs["summary"]["termination_detail"] == "multiple_rhs_sources"
        rhs_evidence = ambiguous_rhs["data"]["ambiguity_evidence"]
        assert rhs_evidence["kind"] == "multiple_rhs_sources"
        assert rhs_evidence["active_time"] == "22ns"
        assert rhs_evidence["analysis_complete"] is True
        assert rhs_evidence["statement_count"] == 1
        assert rhs_evidence["rhs_signal_count"] == 2
        rhs_samples = rhs_evidence["statements"][0]["rhs_samples"]
        assert {sample["signal"] for sample in rhs_samples} == {
            "active_semantics_tb.u_dut.data_a",
            "active_semantics_tb.u_dut.data_b",
        }
        rhs_samples_by_signal = {
            sample["signal"]: sample
            for sample in rhs_samples
        }
        assert rhs_samples_by_signal[
            "active_semantics_tb.u_dut.data_a"
        ]["before"]["value"] == "8'ha0"
        assert rhs_samples_by_signal[
            "active_semantics_tb.u_dut.data_a"
        ]["after"]["value"] == "8'ha1"
        assert rhs_samples_by_signal[
            "active_semantics_tb.u_dut.data_b"
        ]["before"]["value"] == "8'hb0"
        assert rhs_samples_by_signal[
            "active_semantics_tb.u_dut.data_b"
        ]["after"]["value"] == "8'hb2"
        for sample in rhs_samples:
            assert sample["before"]["value_time"] == "0ns"
            assert sample["after"]["value_time"] == "22ns"
            assert sample["changed"] is True

        ambiguous_xz = active_driver_chain(
            "active_semantics_tb.u_dut.ambiguous_rhs_out",
            "36ns",
        )
        xz_evidence = ambiguous_xz["data"]["ambiguity_evidence"]
        assert xz_evidence["active_time"] == "32ns"
        xz_samples = {
            sample["signal"]: sample
            for sample in xz_evidence["statements"][0]["rhs_samples"]
        }
        data_a_sample = xz_samples["active_semantics_tb.u_dut.data_a"]
        assert data_a_sample["after"]["status"] == "ok"
        assert data_a_sample["after"]["known"] is False
        assert "x" in data_a_sample["after"]["value"].lower()
        assert data_a_sample["after"]["value_time"] == "32ns"

        missing_rhs = active_driver_chain(
            "active_semantics_tb.u_missing_probe.result",
            "26ns",
        )
        assert missing_rhs["summary"]["termination_detail"] == "multiple_rhs_sources"
        missing_samples = {
            sample["signal"]: sample
            for sample in missing_rhs["data"]["ambiguity_evidence"]["statements"][0]["rhs_samples"]
        }
        assert missing_samples[
            "active_semantics_tb.u_missing_probe.recorded_rhs"
        ]["after"]["status"] == "ok"
        undumped = missing_samples[
            "active_semantics_tb.u_missing_probe.undumped_rhs"
        ]
        assert undumped["before"]["status"] == "signal_not_found"
        assert undumped["after"]["status"] == "signal_not_found"
        assert undumped["before"]["value"] is None
        assert undumped["after"]["value"] is None
        assert undumped["changed"] is None

        ambiguous_limited = active_driver_chain(
            "active_semantics_tb.u_dut.ambiguous_rhs_out",
            "26ns",
            limits={"max_trace_signals": 1},
        )
        limited_evidence = ambiguous_limited["data"]["ambiguity_evidence"]
        assert ambiguous_limited["summary"]["termination"] == "ambiguous"
        assert limited_evidence["analysis_complete"] is False
        assert limited_evidence["returned_rhs_signal_count"] == 1
        assert limited_evidence["omitted_rhs_signal_count"] == 1
        assert limited_evidence["truncation_scopes"] == ["ambiguity_rhs_samples"]
        assert ambiguous_limited["summary"]["analysis_complete"] is False
        assert "response_truncated" not in ambiguous_limited["summary"]
        assert "analysis_trace" in ambiguous_limited["summary"]["truncation_scopes"]

        multiple_active = active_driver_chain(
            "active_semantics_tb.u_dut.multiple_driver_out",
            "26ns",
        )
        assert multiple_active["summary"]["termination"] == "ambiguous"
        assert multiple_active["summary"]["termination_detail"] == "multiple_active_candidates"
        multiple_evidence = multiple_active["data"]["ambiguity_evidence"]
        assert multiple_evidence["kind"] == "multiple_active_candidates"
        assert multiple_evidence["statement_count"] == 2
        assert multiple_evidence["active_time"] == "22ns"

        active_xout = active_driver_xout("active_semantics_tb.u_dut.q_en", "16ns")
        assert active_xout.startswith("@xdebug.trace.active_driver.v1")
        assert "\nsummary:\n" in active_xout
        assert "\nsource: " in active_xout
        assert "\nactive_signals:\n" in active_xout
        assert "line  signal_path" in active_xout
        assert "\n>" in active_xout
        assert "pointer\tkind\tvalue" not in active_xout
        for removed_section in ("\ndriver:\n", "\ncontrols:\n", "\nevents:\n", "\nroot_cause:\n"):
            assert removed_section not in active_xout

        chain_xout = active_driver_chain_xout(
            "active_semantics_tb.u_dut.chain_out",
            "26ns",
        )
        assert chain_xout.startswith("@xdebug.trace.active_driver_chain.v1")
        assert "\nsummary:\n" in chain_xout
        assert "\nsource: " in chain_xout
        assert "\nactive_signals:\n" in chain_xout
        assert "chain  hop  time" in chain_xout
        assert "relation  line  signal_path" in chain_xout
        assert "pointer\tkind\tvalue" not in chain_xout
        assert re.search(r"^  termination\s+: assignment$", chain_xout, re.MULTILINE)
        assert re.search(
            r"^  termination_detail\s+: constant_or_no_rhs_signal$",
            chain_xout,
            re.MULTILINE,
        )
        assert "\n>" in chain_xout
        for expected_signal in (
            "active_semantics_tb.u_dut.chain_out",
            "active_semantics_tb.u_dut.chain_mid",
            "active_semantics_tb.u_dut.chain_src",
            "active_semantics_tb.chain_src",
        ):
            assert expected_signal in chain_xout
        for removed_section in ("\nchain:\n", "\nstats:\n", "\nchain_path:\n"):
            assert removed_section not in chain_xout
        assert "\ntarget:\n" not in chain_xout
        assert "text:" not in chain_xout

        ambiguous_xout = active_driver_chain_xout(
            "active_semantics_tb.u_dut.ambiguous_rhs_out",
            "26ns",
        )
        assert "pointer\tkind\tvalue" not in ambiguous_xout
        ambiguity_pos = ambiguous_xout.index("\nambiguous_rhs_samples:\n")
        ambiguity_section = ambiguous_xout[ambiguity_pos:]
        assert re.search(
            r"signal\s+before_time\s+time\s+before\s+after\s+changed",
            ambiguity_section,
        ), ambiguity_section
        assert re.search(
            r"active_semantics_tb\.u_dut\.data_a\s+0ns\s+22ns\s+8'ha0\s+8'ha1",
            ambiguity_section,
        ), ambiguity_section
        assert re.search(
            r"active_semantics_tb\.u_dut\.data_b\s+0ns\s+22ns\s+8'hb0\s+8'hb2",
            ambiguity_section,
        ), ambiguity_section
        assert "\nambiguity:\n" not in ambiguous_xout
        assert "changed" in ambiguity_section
        for removed_column in ("statement", "status"):
            assert removed_column not in ambiguity_section
        for removed_metadata in (
            "kind", "complete", "rhs_signal_count", "returned_rhs_signal_count",
            "omitted_rhs_signal_count", "truncation_scope",
        ):
            assert removed_metadata not in ambiguity_section

        chain_limited = active_driver_chain(
            "active_semantics_tb.u_dut.chain_out",
            "26ns",
            limits={"max_depth": 8, "max_nodes": 1},
        )
        assert chain_limited["summary"]["termination"] == "limit"
        assert chain_limited["summary"]["termination_detail"] == "max_nodes"
        assert chain_limited["summary"]["analysis_complete"] is False
        assert "response_truncated" not in chain_limited["summary"]
        assert "analysis_trace" in chain_limited["summary"]["truncation_scopes"]

        canonical = _query(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "signal.canonicalize",
                "target": {"session_id": session_id},
                "args": {"signal": "active_semantics_tb.u_dut.chain_src"},
            },
            case_name="active-semantics-canonical-port",
            artifact_root=artifact_root,
        )
        canonical_data = canonical["data"]
        assert (
            canonical_data["resolved_path"]
            == "active_semantics_tb.u_dut.chain_src"
        )
        assert (
            canonical_data["canonical_path"]
            == canonical_data["connected_path"]
            == "active_semantics_tb.chain_src"
        )
        assert canonical_data["mapping_kind"] == "static_port_connection"
        assert canonical_data["selection_basis"] == "unique_exact_design_match"
        assert (
            canonical_data["connection"]["evidence"]
            == "npi_static_port_connection"
        )
        assert "canonical" not in canonical_data
        assert "port_mappings" not in canonical_data
    finally:
        cli_runner.run(
            {
                "api_version": "xdebug.v1",
                "action": "session.close", "args": {"mode": "force"},
                "target": {"session_id": session_id},
            },
            timeout_sec=60,
        )
