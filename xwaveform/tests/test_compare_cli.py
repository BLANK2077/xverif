"""Black-box contract for comparing independently sampled TSVs."""

import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

CLI = Path(__file__).resolve().parents[2] / "tools/xwaveform"


@pytest.fixture
def spec():
    return {
        "version": 1,
        "expected": {"path": "ref.tsv", "source": "frozen vector", "sampling": "reset then valid"},
        "actual": {"path": "pins.tsv", "source": "capture", "sampling": "posedge before"},
        "fields": [
            {
                "name": "data",
                "type": "logic",
                "width": 8,
                "expected": {"column": "want", "format": "hex"},
                "actual": {"column": "seen", "format": "sv"},
            }
        ],
        "window": {"mode": "full"},
    }


def run_cli(cwd, args, code, status, reason):
    proc = subprocess.run(
        [CLI, "compare", *args],
        check=False,
        cwd=cwd,
        timeout=30,
        capture_output=True,
        text=True,
        env={**os.environ, "PYTHON": sys.executable},
    )
    assert proc.returncode == code, (proc.stdout, proc.stderr)
    report = json.loads(proc.stdout)
    assert (report["status"], report["reason"]) == (status, reason), report
    return report


def compare(tmp_path, spec, left, right, code, status, reason):
    # Run outside the spec directory to exercise spec-relative input paths.
    inputs = tmp_path / "inputs"
    inputs.mkdir(exist_ok=True)
    for name, content in [("ref.tsv", left), ("pins.tsv", right)]:
        if isinstance(content, str):
            content = content.encode("utf-8")
        (inputs / name).write_bytes(content)
    (inputs / "spec.json").write_text(json.dumps(spec), encoding="utf-8")
    return run_cli(tmp_path, ["--spec", "inputs/spec.json"], code, status, reason)


def test_two_sources_first_difference_and_bounded_context(tmp_path, spec):
    spec["expected"].update(key="txn", coords={"line": "original", "channel": "lane"})
    spec["actual"].update(key="beat", coords={"addr_accept": "addr_time", "complete": "time"})
    spec["window"] = {"mode": "prefix", "count": 6}
    left = ["txn\toriginal\tlane\twant"]
    right = ["addr_time\ttime\tseen\tbeat"]
    for n in range(1, 9):
        left.append(f"s{n}\t{770 + n}\tRSP[3]\t{n:02x}")
        data = 15 if n == 4 else n
        right.append(f"{2**64 + n}fs\t{2**64 + n + 1}\t8'd{data}\ts{n}")
    report = compare(tmp_path, spec, "\r\n".join(left), "\n".join(right), 1, "mismatch", "value")
    assert report["window"] == spec["window"]
    for side in ("expected", "actual"):
        src = spec[side]
        assert report["sources"][side] == {**src, "path": str(tmp_path / "inputs" / src["path"])}
    assert report["matched_prefix"] == 3
    assert report["last_match"]["ordinal"] == 3
    event = report["first_event"]
    assert (event["ordinal"], event["field"], event["difference_mask"]) == (4, "data", "0x0b")
    assert event["expected"] == {
        "table_line": 5,
        "key": "s4",
        "coords": {"line": "774", "channel": "RSP[3]"},
        "raw": {"data": "04"},
    }
    assert event["actual"] == {
        "table_line": 5,
        "key": "s4",
        "coords": {"addr_accept": "18446744073709551620fs", "complete": "18446744073709551621"},
        "raw": {"data": "8'd15"},
    }
    before, after = report["context"]["before"], report["context"]["after"]
    assert [p["ordinal"] for p in before] == [2, 3]
    assert before[-1] == report["last_match"]
    assert [p["ordinal"] for p in after] == [5, 6]
    assert after[0]["expected"]["raw"] == {"data": "05"}
    assert after[-1]["actual"]["raw"] == {"data": "8'd6"}


@pytest.mark.parametrize(
    "suffix,keyed,code,reason,token",
    [
        pytest.param(b"\r", True, 1, "key", "s09\r", id="unterminated-key"),
        pytest.param(b"\r", False, 1, "value", "s09\r", id="unterminated-text"),
        pytest.param(b"\r\n", True, 0, "complete", "s09", id="crlf"),
        pytest.param(b"\r\r\n", True, 1, "key", "s09\r", id="payload-cr-before-crlf"),
    ],
)
def test_last_cell_preserves_payload_cr(tmp_path, spec, suffix, keyed, code, reason, token):
    for side in ("expected", "actual"):
        spec[side]["coords"] = {"id": "v"}
        if keyed:
            spec[side]["key"] = "v"
    spec["fields"] = [{"name": "id", "type": "text", "expected": {"column": "v"}, "actual": {"column": "v"}}]
    spec["window"] = {"mode": "full", "count": 1}
    report = compare(tmp_path, spec, b"v\ns09\n", b"v\ns09" + suffix, code, "mismatch" if code else "match", reason)
    if code:
        assert report["matched_prefix"] == 0
        assert report["last_match"] is None
        pair = report["first_event"]
        if not keyed:
            assert pair["field"] == "id"
    else:
        assert report["matched_prefix"] == 1
        assert report["first_event"] is None
        pair = report["last_match"]
    assert pair["ordinal"] == 1
    for side, raw in [("expected", "s09"), ("actual", token)]:
        row = pair[side]
        assert (row["table_line"], row["key"]) == (2, raw if keyed else None)
        assert row["coords"]["id"] == row["raw"]["id"] == raw


def test_native_ahb_table_with_independent_expected_columns(tmp_path, spec):
    spec["expected"]["coords"] = {"vector": "vector"}
    spec["actual"]["coords"] = {"address": "addr_time", "completion": "time", "burst_index": "beat_index"}
    spec["fields"] = [
        {
            "name": "direction",
            "type": "text",
            "expected": {"column": "op"},
            "actual": {"column": "direction"},
        },
        {
            "name": "address",
            "type": "logic",
            "width": 32,
            "expected": {"column": "location", "format": "hex"},
            "actual": {"column": "addr", "format": "sv"},
        },
        {"name": "error", "type": "bool", "expected": {"column": "err"}, "actual": {"column": "has_error"}},
        {
            "name": "payload",
            "type": "logic",
            "width": 32,
            "expected": {"column": "want", "format": "hex"},
            "actual": {"column": "data", "format": "sv"},
        },
    ]
    reference = "vector\top\tlocation\terr\twant\n401\twrite\t08\t0\t80\n403\tread\t0c\t0\t81\n"
    native = (
        "time\taddr_time\tdirection\taddr\tdata\tburst\tsize\tbeat_index\tburst_length\twait_cycles\thas_error\n"
        "30ps\t20ps\twrite\t32'h00000008\t32'h00000080\t3'h0\t3'h2\t0\t1\t0\tfalse\n"
        "50ps\t30ps\tread\t32'h0000000c\t32'h00000080\t3'h0\t3'h2\t0\t1\t1\tfalse\n"
    )
    report = compare(tmp_path, spec, reference, native, 1, "mismatch", "value")
    assert report["matched_prefix"] == 1
    event = report["first_event"]
    assert (event["ordinal"], event["field"], event["difference_mask"]) == (2, "payload", "0x00000001")
    assert event["expected"]["coords"] == {"vector": "403"}
    assert event["actual"]["coords"] == {"address": "30ps", "completion": "50ps", "burst_index": "0"}
    assert event["actual"]["key"] is None


@pytest.mark.parametrize(
    "keyed,ordinal,reason,left_id,right_id",
    [
        (True, 2, "key", "009", "010"),
        (False, 3, "value", None, None),
    ],
)
def test_deleted_duplicate_without_resynchronizing(tmp_path, spec, keyed, ordinal, reason, left_id, right_id):
    if keyed:
        spec["expected"]["key"] = "txn"
        spec["actual"]["key"] = "beat"
    left = "txn\twant\n008\t02\n009\t03\n010\t03\n011\t04\n"
    right = "beat\tseen\n008\t8'd2\n010\t8'd3\n011\t8'd4\n"
    report = compare(tmp_path, spec, left, right, 1, "mismatch", reason)
    event = report["first_event"]
    assert report["matched_prefix"] == ordinal - 1
    assert event["ordinal"] == ordinal
    assert (event["expected"]["key"], event["actual"]["key"]) == (left_id, right_id)
    assert event["expected"]["raw"]["data"] == "03"
    assert event["actual"]["raw"]["data"] == ("8'd3" if keyed else "8'd4")


@pytest.mark.parametrize(
    "right_key,code,status,reason",
    [
        ("1", 1, "mismatch", "key"),
        ("", 3, "insufficient", "missing_key"),
    ],
)
def test_key_before_known_value_difference(tmp_path, spec, right_key, code, status, reason):
    spec["expected"]["key"] = spec["actual"]["key"] = "id"
    report = compare(
        tmp_path, spec, "id\twant\n01\t01\n", f"id\tseen\n{right_key}\t8'd2\n", code, status, reason
    )
    assert report["first_event"]["actual"]["key"] == right_key
    assert report["matched_prefix"] == 0
    assert report["last_match"] is None


@pytest.mark.parametrize(
    "mode,count,nleft,nright,code,status,reason,prefix",
    [
        ("full", None, 0, 0, 3, "insufficient", "empty", 0),
        ("full", None, 2, 1, 1, "mismatch", "length", 1),
        ("full", None, 0, 1, 1, "mismatch", "length", 0),
        ("full", None, 2, 2, 0, "match", "complete", 2),
        ("full", 2, 1, 1, 3, "insufficient", "short", 1),
        ("full", 2, 1, 2, 1, "mismatch", "length", 1),
        ("full", 2, 2, 3, 1, "mismatch", "length", 2),
        ("full", 2, 3, 3, 1, "mismatch", "length", 2),
        ("full", 2, 2, 2, 0, "match", "complete", 2),
        ("prefix", 2, 2, 3, 0, "match", "complete", 2),
        ("prefix", 2, 1, 2, 3, "insufficient", "short", 1),
        ("prefix", 2, 1, 1, 3, "insufficient", "short", 1),
    ],
)
def test_window_and_missing_side(tmp_path, spec, mode, count, nleft, nright, code, status, reason, prefix):
    spec["window"] = {"mode": mode}
    if count is not None:
        spec["window"]["count"] = count
    report = compare(
        tmp_path, spec, "want\n" + "01\n" * nleft, "seen\n" + "8'd1\n" * nright, code, status, reason
    )
    assert report["matched_prefix"] == prefix
    if prefix:
        assert report["last_match"]["ordinal"] == prefix
    else:
        assert report["last_match"] is None
    event = report["first_event"]
    if reason == "complete":
        assert event is None
    else:
        assert event["ordinal"] == prefix + 1
        for side, length in [("expected", nleft), ("actual", nright)]:
            if length > prefix:
                assert event[side]["table_line"] == prefix + 2
            else:
                assert event[side] is None


@pytest.mark.parametrize(
    "width,left_fmt,left,right,mask,code,status,reason,bits",
    [
        (5, "hex", "08", "5'd8", None, 0, "match", "complete", None),
        (5, "hex", "xE", "5'H0e", "5'h0f", 0, "match", "complete", None),
        (8, "bin", "Z", "8'h00", "8'h80", 3, "insufficient", "unknown", None),
        (8, "bin", "000000x1", "8'b00000000", None, 1, "mismatch", "value", "0x01"),
        (8, "hex", "00", "8'dX", None, 3, "insufficient", "unknown", None),
        (8, "dec", "016", "8'h10", None, 0, "match", "complete", None),
        (
            65,
            "dec",
            "18446744073709551617",
            "65'h00000000000000001",
            None,
            1,
            "mismatch",
            "value",
            "0x10000000000000000",
        ),
        (8, "hex", "", "", "8'h00", 0, "match", "complete", None),
        (8, "hex", "", "8'h00", None, 3, "insufficient", "missing", None),
        (8, "bin", "1010_0101", "8'b1010_0101", None, 0, "match", "complete", None),
        (8, "hex", "a_?", "8'ha_z", "8'hf0", 0, "match", "complete", None),
    ],
)
def test_logic_bits_and_masks(tmp_path, spec, width, left_fmt, left, right, mask, code, status, reason, bits):
    field = spec["fields"][0]
    field["width"] = width
    field["expected"]["format"] = left_fmt
    if mask is not None:
        field["mask"] = mask
    report = compare(tmp_path, spec, f"want\n{left}\n", f"seen\n{right}\n", code, status, reason)
    if code == 0:
        assert report["matched_prefix"] == 1
    else:
        event = report["first_event"]
        assert (event["ordinal"], event["field"], event.get("difference_mask")) == (1, "data", bits)


@pytest.mark.parametrize(
    "mask,code,status,reason", [("01", 1, "mismatch", "value"), ("", 3, "insufficient", "missing")]
)
def test_reference_row_masks(tmp_path, spec, mask, code, status, reason):
    spec["fields"][0]["mask_column"] = "enable"
    left = f"want\tenable\n0x\tf0\n01\t{mask}\n"
    right = "seen\tenable\n8'h0z\tff\n8'h00\t00\n"
    report = compare(tmp_path, spec, left, right, code, status, reason)
    assert report["matched_prefix"] == 1
    event = report["first_event"]
    assert event["expected"]["mask_raw"] == {"data": mask}
    assert event.get("difference_mask") == ("0x01" if mask else None)


@pytest.mark.parametrize(
    "flag,direction,code,status,reason,field",
    [
        ("0", "wr", 1, "mismatch", "value", "ready"),
        ("1", "wr", 1, "mismatch", "value", "direction"),
        ("1", "WR", 3, "insufficient", "unknown", "data"),
    ],
)
def test_first_undecidable_pair_and_same_pair_priority(
    tmp_path, spec, flag, direction, code, status, reason, field
):
    for name, kind in [("ready", "bool"), ("direction", "text")]:
        spec["fields"].append(
            {"name": name, "type": kind, "expected": {"column": name}, "actual": {"column": name}}
        )
    left = "want\tready\tdirection\nx\ttrue\tWR\nff\tfalse\tRD\n"
    right = f"seen\tready\tdirection\n8'd0\t{flag}\t{direction}\n8'd0\t0\tWR\n"
    report = compare(tmp_path, spec, left, right, code, status, reason)
    assert report["matched_prefix"] == 0
    assert (report["first_event"]["ordinal"], report["first_event"]["field"]) == (1, field)
    assert [p["ordinal"] for p in report["context"]["after"]] == [2]


def test_prefix_stops_at_boundary_even_with_invalid_utf8(tmp_path, spec):
    spec["window"] = {"mode": "prefix", "count": 1}
    for val, code, status, reason in [(b"8'd1", 0, "match", "complete"), (b"8'd2", 1, "mismatch", "value")]:
        report = compare(tmp_path, spec, "want\n01\n", b"seen\n" + val + b"\n\xff\n", code, status, reason)
        assert report["context"]["after"] == []
        assert "read_error" not in report["context"]


def test_lookahead_error_preserves_witness(tmp_path, spec):
    report = compare(
        tmp_path, spec, "want\n01\n02\n03\n", b"seen\n8'd9\n8'd2\n\xff\n", 1, "mismatch", "value"
    )
    assert report["first_event"]["difference_mask"] == "0x08"
    assert [p["ordinal"] for p in report["context"]["after"]] == [2]
    assert "pins.tsv:4" in report["context"]["read_error"]


@pytest.mark.parametrize(
    "right,line,detail",
    [
        (b"seen\tseen\n", 1, "header"),
        (b"seen\t\n", 1, "header"),
        (b"other\n", 1, "seen"),
        (b"seen\n8'd0\textra\n", 2, "cells"),
        (b"seen\n\xff\n", 2, "UTF-8"),
        (b"seen\n4'h0\n", 2, "4'h0"),
        (b"seen\n8'd256\n", 2, "256"),
        (b"seen\n08\n", 2, "08"),
        (b"seen\n8'b2\n", 2, "8'b2"),
    ],
)
def test_bad_table_is_located_input_error(tmp_path, spec, right, line, detail):
    report = compare(tmp_path, spec, "want\n00\n", right, 2, "error", "invalid_input")
    assert f"pins.tsv:{line}" in report["message"]
    assert detail in report["message"]


@pytest.mark.parametrize(
    "section,overrides,detail",
    [
        ("actual", {"key": "seen"}, "key"),
        ("actual", {"phase": "after"}, "phase"),
        ("expected", {"path": "absent.tsv"}, "absent.tsv"),
        ("field", {"mask": "8'hff", "mask_column": "want"}, "mask"),
        ("field", {"mask": "8'hxx"}, "mask"),
        ("window", {"mode": "prefix", "count": 0}, "count"),
        ("window", {"mode": "full", "count": True}, "count"),
        ("window", {"mode": "prefix"}, "count"),
    ],
)
def test_invalid_spec(tmp_path, spec, section, overrides, detail):
    target = spec["fields"][0] if section == "field" else spec[section]
    target.update(overrides)
    report = compare(tmp_path, spec, "want\n01\n", "seen\n8'd1\n", 2, "error", "invalid_input")
    assert detail in report["message"]


def test_unknown_row_mask_is_an_input_error(tmp_path, spec):
    spec["fields"][0]["mask_column"] = "m"
    report = compare(tmp_path, spec, "want\tm\n01\tx\n", "seen\n8'd1\n", 2, "error", "invalid_input")
    assert "ref.tsv:2" in report["message"]
    assert "mask" in report["message"]


def test_malformed_value_precedes_key_comparison(tmp_path, spec):
    spec["fields"] = [
        {"name": "ready", "type": "bool", "expected": {"column": "want"}, "actual": {"column": "seen"}}
    ]
    spec["expected"]["key"] = spec["actual"]["key"] = "id"
    report = compare(
        tmp_path, spec, "id\twant\nA\ttrue\n", "id\tseen\nB\tTrue\n", 2, "error", "invalid_input"
    )
    assert "pins.tsv:2" in report["message"]
    assert "True" in report["message"]


@pytest.mark.parametrize("content", [b"{", b"\xff", b'{"version":1,"version":1}'])
def test_bad_json_spec(tmp_path, content):
    (tmp_path / "spec.json").write_bytes(content)
    report = run_cli(tmp_path, ["--spec", "spec.json"], 2, "error", "invalid_input")
    assert "spec.json" in report["message"]
    if b"version" in content:
        assert "duplicate" in report["message"]


def test_missing_required_cli_argument(tmp_path):
    report = run_cli(tmp_path, [], 2, "error", "usage")
    assert "--spec" in report["message"]
