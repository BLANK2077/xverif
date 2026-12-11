"""Bound Python allocations while consuming a complete pair of sampled streams."""

import importlib
import json
import tracemalloc


def test_complete_long_stream_keeps_bounded_memory(tmp_path):
    # Keep the baseline's missing compare module a test failure during execution, not collection.
    compare = importlib.import_module("xwaveform.compare").compare
    nrows = 81_920
    # Unique coordinates make retention and bulk reads visible even if all values match.
    ref = tmp_path / "left.tsv"
    pins = tmp_path / "right.tsv"
    with ref.open("w", encoding="utf-8") as left, pins.open("w", encoding="utf-8") as right:
        left.write("line\tvalue\n")
        right.write("stamp\tvalue\n")
        for i in range(1, nrows + 1):
            left.write(f"{i:064d}\t{i % 32:02x}\n")
            right.write(f"{2**64 + i}\t{i % 32}\n")

    spec = {
        "version": 1,
        "expected": {
            "path": ref.name,
            "source": "frozen",
            "sampling": "valid after reset",
            "coords": {"line": "line"},
        },
        "actual": {
            "path": pins.name,
            "source": "capture",
            "sampling": "valid at posedge",
            "coords": {"tick": "stamp"},
        },
        "fields": [
            {
                "name": "pin",
                "type": "logic",
                "width": 5,
                "expected": {"column": "value", "format": "hex"},
                "actual": {"column": "value", "format": "dec"},
            }
        ],
    }
    peaks = []
    for mode, count in [("prefix", 128), ("full", nrows)]:
        spec["window"] = {"mode": mode, "count": count}
        path = tmp_path / "spec.json"
        path.write_text(json.dumps(spec), encoding="utf-8")
        tracing = tracemalloc.is_tracing()
        if not tracing:
            tracemalloc.start()
        try:
            initial = tracemalloc.get_traced_memory()[0]
            tracemalloc.reset_peak()
            report = compare(path)
            peaks.append(tracemalloc.get_traced_memory()[1] - initial)
        finally:
            if not tracing:
                tracemalloc.stop()
        assert (report["status"], report["reason"], report["matched_prefix"]) == ("match", "complete", count)
        assert report["first_event"] is None
        assert report["last_match"]["expected"]["coords"] == {"line": f"{count:064d}"}
        assert report["last_match"]["actual"]["coords"] == {"tick": str(2**64 + count)}
    print(f"traced peak bytes for 128 and {nrows} pairs: {peaks}")
    # Allow allocator noise while detecting even a single full-file read of the 5 MiB reference.
    assert peaks[1] <= peaks[0] + 256 * 1024, peaks
