from __future__ import annotations

import re
from pathlib import Path
from typing import Any

import pytest

from runner import CliRunner


def _request(cli_runner: CliRunner, request: dict[str, Any]):
    result = cli_runner.run(request, output_format="json", timeout_sec=180.0)
    assert not result.timed_out, result.stderr_raw
    return result


@pytest.mark.synthetic
@pytest.mark.waveform
@pytest.mark.regression
def test_vf_switch_fixture_stitches_segments(
    cli_runner: CliRunner, xverif_fixture: Any
) -> None:
    resources = xverif_fixture("xdebug.ai_complex_wave_vf")
    out = resources / "out"
    vf = out / "waves.vf"
    assert vf.is_file()

    text = vf.read_text(encoding="utf-8")
    assert text.startswith("@FSDB rc file Version 1.0\n")
    assert "FileType = switch" in text
    segments = re.findall(r"^File\d+ = (.+)$", text, flags=re.MULTILINE)
    assert len(segments) >= 2, text
    for segment in segments:
        segment_path = Path(segment)
        if not segment_path.is_absolute():
            segment_path = vf.parent / segment_path
        assert segment_path.is_file(), segment

    opened = _request(
        cli_runner,
        {
            "api_version": "xdebug.v1",
            "action": "session.open",
            "target": {
                "daidir": str(out / "simv.daidir"),
                "fsdb": str(vf),
            },
            "args": {"name": "vf_switch"},
        },
    )
    assert opened.ok, opened.response
    session_id = opened.response["session"]["session_id"]
    assert opened.response["session"]["mode"] == "combined"
    try:
        values = _request(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "value.at",
                "target": {"session_id": session_id},
                "args": {
                    "signal": "ai_complex_top.counter_inc",
                    "times": ["95ns", "100ns", "105ns", "205ns", "484ns"],
                    "value_format": "hex",
                },
            },
        )
        assert values.ok, values.response
        samples = values.response["data"]["samples"]
        assert [sample["time"] for sample in samples] == [
            "95ns",
            "100ns",
            "105ns",
            "205ns",
            "484ns",
        ]
        assert {
            sample["values"][0]["value"]["value"] for sample in samples
        } == {"8'h05"}

        stable = _request(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "signal.changes",
                "target": {"session_id": session_id},
                "args": {
                    "signal": "ai_complex_top.stable_sig",
                    "time_range": {"begin": "0ns", "end": "485ns"},
                },
            },
        )
        assert stable.ok, stable.response
        change_times = {
            change["time"] for change in stable.response["data"]["changes"]
        }
        assert not ({"100ns", "200ns", "300ns", "400ns"} & change_times), change_times
        assert stable.response["data"]["final_value"]["value"] == "1'h1"

        roots = _request(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "scope.roots",
                "target": {"session_id": session_id},
                "args": {"source": "auto"},
            },
        )
        assert roots.ok, roots.response
        assert roots.response["summary"]["wave_count"] == 1
        assert roots.response["summary"]["design_count"] == 1
    finally:
        _request(
            cli_runner,
            {
                "api_version": "xdebug.v1",
                "action": "session.close",
                "target": {"session_id": session_id},
                "args": {"mode": "force"},
            },
        )
