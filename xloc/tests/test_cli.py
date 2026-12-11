import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "xloc"


def run_cli(*args: str) -> subprocess.CompletedProcess[str]:
    env = os.environ.copy()
    env["PYTHONPATH"] = os.pathsep.join(
        part for part in (str(SRC), env.get("PYTHONPATH", "")) if part
    )
    return subprocess.run(
        [sys.executable, "-m", "xloc", *args],
        cwd=str(ROOT),
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )


def run_cli_raw(*args: str) -> subprocess.CompletedProcess[bytes]:
    env = os.environ.copy()
    env["PYTHONPATH"] = os.pathsep.join(
        part for part in (str(SRC), env.get("PYTHONPATH", "")) if part
    )
    return subprocess.run(
        [sys.executable, "-m", "xloc", *args],
        cwd=str(ROOT),
        env=env,
        text=False,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )


class CliTests(unittest.TestCase):
    def setUp(self):
        self.tmpdir = tempfile.TemporaryDirectory()
        base = Path(self.tmpdir.name)
        self.source = base / "scoreboard.sv"
        self.source.write_text("first  \nsecond\t \nthird\n", encoding="utf-8")
        self.other = base / "monitor.sv"
        self.other.write_text("alpha\nbeta\n", encoding="utf-8")
        self.map_path = base / "log.xloc.jsonl"
        self.map_path.write_text(
            json.dumps({"loc_id": "L_00000001", "file": str(self.source)}) + "\n",
            encoding="utf-8",
        )
        self.log = base / "sim.log"
        self.log.write_text(
            "UVM_ERROR L_00000001 @ 10ns\n"
            "UVM_ERROR L_00000001 @ 20ns\n"
            "UVM_WARNING L_00000002 @ 30ns\n",
            encoding="utf-8",
        )

    def tearDown(self):
        self.tmpdir.cleanup()

    def test_resolve_json_returns_canonical_payload(self):
        result = run_cli(
            "resolve",
            "L_00000001",
            "--map",
            str(self.map_path),
            "--json",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["status"], "complete")
        self.assertEqual(payload["loc_id"], "L_00000001")
        self.assertEqual(payload["file"], str(self.source))

    def test_context_json_preserves_lines_and_marks_hit(self):
        result = run_cli(
            "context",
            "L_00000001",
            "--map",
            str(self.map_path),
            "--line",
            "2",
            "--before",
            "1",
            "--after",
            "1",
            "--json",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertTrue(payload["ok"])
        self.assertEqual(
            payload["context"],
            [
                {"line": 1, "hit": False, "text": "first  "},
                {"line": 2, "hit": True, "text": "second\t "},
                {"line": 3, "hit": False, "text": "third"},
            ],
        )

    def test_stats_json_reports_counts_and_truncation(self):
        result = run_cli(
            "stats",
            str(self.log),
            "--map",
            str(self.map_path),
            "--top",
            "1",
            "--json",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["total_occurrence_count"], 3)
        self.assertEqual(payload["unique_location_count"], 2)
        self.assertEqual(payload["resolved_location_count"], 1)
        self.assertEqual(payload["unresolved_location_count"], 1)
        self.assertTrue(payload["response_truncated"])
        self.assertEqual(payload["rows"][0]["loc_id"], "L_00000001")
        self.assertEqual(payload["rows"][0]["count"], 2)
        self.assertEqual(payload["rows"][0]["resolution_status"], "resolved")

    def test_annotate_marks_resolved_and_reports_unresolved(self):
        result = run_cli(
            "annotate",
            str(self.log),
            "--map",
            str(self.map_path),
            "--format",
            "json",
        )

        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["annotation_count"], 1)
        self.assertEqual(payload["unresolved_location_count"], 1)
        self.assertIn(
            f"[loc] L_00000001 -> {self.source}", "\n".join(payload["lines"])
        )

    def test_annotate_raw_rejects_incomplete_resolution(self):
        result = run_cli(
            "annotate",
            str(self.log),
            "--map",
            str(self.map_path),
            "--format",
            "raw",
        )

        self.assertEqual(result.returncode, 1)
        self.assertIn("RAW_OUTPUT_INCOMPLETE", result.stderr)

    def test_resolve_not_found_uses_xout_and_exit_1(self):
        result = run_cli(
            "resolve",
            "L_99999999",
            "--map",
            str(self.map_path),
        )

        self.assertEqual(result.returncode, 1)
        self.assertIn("LOC_ID_NOT_FOUND", result.stdout)

    def test_resolve_success_xout(self):
        result = run_cli("resolve", "L_00000001", "--map", str(self.map_path))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("@xloc.resolve.v1", result.stdout)
        self.assertIn("loc_id: L_00000001", result.stdout)
        self.assertIn(f"file: {self.source}", result.stdout)

    def test_context_success_xout(self):
        result = run_cli(
            "context", "L_00000001", "--map", str(self.map_path),
            "--line", "2", "--before", "1", "--after", "1",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("@xloc.context.v1", result.stdout)
        self.assertIn("first", result.stdout)
        self.assertIn("second", result.stdout)
        self.assertIn("third", result.stdout)

    def test_stats_success_xout_keeps_unresolved_rows(self):
        result = run_cli(
            "stats", str(self.log), "--map", str(self.map_path), "--top", "20",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("@xloc.stats.v1", result.stdout)
        self.assertIn("L_00000001", result.stdout)
        self.assertIn("L_00000002", result.stdout)
        self.assertIn("unresolved", result.stdout)
        self.assertNotIn("None", result.stdout)

    def test_annotate_without_map_reports_map_unavailable(self):
        result = run_cli("annotate", str(self.log), "--format", "json")
        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["status"], "partial")
        self.assertEqual(payload["annotation_count"], 0)
        self.assertEqual(payload["unresolved_location_count"], 2)
        self.assertEqual(payload["diagnostics"][0]["code"], "MAP_UNAVAILABLE")

    def test_annotate_raw_and_xout_success(self):
        resolved = Path(self.tmpdir.name) / "resolved.log"
        resolved.write_text("UVM_ERROR L_00000001 @ 1ns\n", encoding="utf-8")
        raw = run_cli(
            "annotate", str(resolved), "--map", str(self.map_path), "--format", "raw",
        )
        self.assertEqual(raw.returncode, 0, raw.stderr)
        self.assertIn(f"[loc] L_00000001 -> {self.source}", raw.stdout)
        self.assertTrue(raw.stdout.endswith("UVM_ERROR L_00000001 @ 1ns\n"))

        xout = run_cli(
            "annotate", str(resolved), "--map", str(self.map_path), "--format", "xout",
        )
        self.assertEqual(xout.returncode, 0, xout.stderr)
        self.assertIn("@xloc.annotate.v1", xout.stdout)
        self.assertIn("annotation_count: 1", xout.stdout)

    def test_context_handles_crlf_and_missing_final_newline(self):
        base = Path(self.tmpdir.name)
        crlf_source = base / "crlf.sv"
        crlf_source.write_text("first\r\nsecond\r\n", encoding="utf-8")
        crlf_map = base / "crlf.xloc.jsonl"
        crlf_map.write_text(json.dumps({"loc_id": "L_00000010", "file": str(crlf_source)}) + "\n")
        result = run_cli(
            "context", "L_00000010", "--map", str(crlf_map),
            "--line", "1", "--before", "0", "--after", "1", "--json",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        context = json.loads(result.stdout)["context"]
        self.assertEqual([row["text"] for row in context], ["first", "second"])

        bare_source = base / "bare.sv"
        bare_source.write_text("only", encoding="utf-8")
        bare_map = base / "bare.xloc.jsonl"
        bare_map.write_text(json.dumps({"loc_id": "L_00000011", "file": str(bare_source)}) + "\n")
        result = run_cli(
            "context", "L_00000011", "--map", str(bare_map),
            "--line", "1", "--before", "0", "--after", "0", "--json",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["context"][0]["text"], "only")

    def test_annotate_preserves_crlf_line_endings(self):
        crlf_log = Path(self.tmpdir.name) / "crlf.log"
        crlf_log.write_text("UVM_ERROR L_00000001 @ 1ns\r\n", encoding="utf-8")
        result = run_cli_raw(
            "annotate", str(crlf_log), "--map", str(self.map_path), "--format", "raw",
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(
            f"[loc] L_00000001 -> {self.source}\r\n".encode(),
            result.stdout,
        )
        self.assertTrue(result.stdout.endswith(b"\r\n"))

    def test_invalid_line_is_rejected_by_argparse(self):
        result = run_cli(
            "context",
            "L_00000001",
            "--map",
            str(self.map_path),
            "--line",
            "0",
        )

        self.assertEqual(result.returncode, 2)
        self.assertIn("positive integer", result.stderr)


if __name__ == "__main__":
    unittest.main()
