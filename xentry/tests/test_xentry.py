from __future__ import annotations

from copy import deepcopy
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"
sys.path.insert(0, str(SRC))

from xentry.config import load_config_text, normalize_config
from xentry.contracts import ResponseContractError, validate_response
from xentry.decode import decode_entry
from xentry.errors import ConfigError, FragmentError, UnsupportedConfigField
from xentry.format import error_response, to_xout
from xentry.fragments import bytes_to_bits, load_fragments_file, parse_hex_bytes


CONFIG = {
    "name": "entry",
    "version": 1,
    "total_bits": 20,
    "fragment_byte_order": "msb_first",
    "bit_numbering": "byte_lsb0",
    "fields": [
        {"name": "opcode", "bits": "[3:0]"},
        {"name": "cross", "bits": "[15:8]"},
        {"name": "tail", "bits": "[19:16]"},
    ],
}


class ConfigTests(unittest.TestCase):
    def test_yaml_subset(self):
        cfg = load_config_text(
            """
name: entry
version: 1
total_bits: 8
fragment_byte_order: msb_first
bit_numbering: byte_lsb0
fields:
  - name: low
    bits: "[3:0]"
"""
        )
        config, warnings = normalize_config(cfg)
        self.assertEqual(config.name, "entry")
        self.assertEqual(config.fields[0].width, 4)
        self.assertEqual(warnings, [])

    def test_invalid_bits(self):
        cfg = dict(CONFIG)
        cfg["fields"] = [{"name": "bad", "bits": "[0:3]"}]
        with self.assertRaises(ConfigError):
            normalize_config(cfg)

    def test_unsupported_type(self):
        cfg = dict(CONFIG)
        cfg["fields"] = [{"name": "bad", "bits": "[0:0]", "type": "bool"}]
        with self.assertRaises(UnsupportedConfigField):
            normalize_config(cfg)

    def test_overlap_warning(self):
        cfg = dict(CONFIG)
        cfg["fields"] = [{"name": "a", "bits": "[3:0]"}, {"name": "b", "bits": "[2:1]"}]
        _, warnings = normalize_config(cfg)
        self.assertEqual(warnings[0]["code"], "FIELD_OVERLAP")


class FragmentTests(unittest.TestCase):
    def test_parse_hex_bytes(self):
        self.assertEqual(parse_hex_bytes("0x1122_33"), bytes.fromhex("112233"))
        self.assertEqual(parse_hex_bytes("11 22 33"), bytes.fromhex("112233"))
        with self.assertRaises(FragmentError):
            parse_hex_bytes("abc")

    def test_byte_order_and_numbering(self):
        self.assertEqual(bytes_to_bits(bytes.fromhex("80"), "lsb_first", "byte_lsb0")[7], 1)
        self.assertEqual(bytes_to_bits(bytes.fromhex("80"), "lsb_first", "byte_msb0")[0], 1)
        self.assertEqual(bytes_to_bits(bytes.fromhex("1234"), "msb_first", "byte_lsb0")[0], 0x34 & 1)
        self.assertEqual(bytes_to_bits(bytes.fromhex("1234"), "lsb_first", "byte_lsb0")[0], 0x12 & 1)

    def test_fragment_metadata_types_are_strict(self):
        base = {"seq": 0, "data": "0x12", "valid_lsb": 0, "valid_width": 8}
        config = {
            **CONFIG,
            "total_bits": 8,
            "fields": [{"name": "byte", "bits": "[7:0]"}],
        }
        for mutation in (
            {"entry_id": True},
            {"time": ""},
            {"source": 4},
            {"line": 0},
            {"tag": ""},
        ):
            with self.subTest(mutation=mutation):
                with self.assertRaises(FragmentError):
                    decode_entry(config, [{**base, **mutation}])

    def test_load_fragments_file_invalid_json_preserves_parse_message(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "fragments.jsonl"
            path.write_text("{invalid json}\n", encoding="utf-8")
            with self.assertRaises(FragmentError) as raised:
                load_fragments_file(str(path))
            self.assertEqual(raised.exception.details["line"], 1)
            self.assertIn("message", raised.exception.details)
            payload = error_response(raised.exception, action="decode")
            validate_response(payload, expected_action="decode")


class DecodeTests(unittest.TestCase):
    def test_decode_cross_fragment(self):
        payload = decode_entry(
            CONFIG,
            [
                {"seq": 0, "data": "0x1234", "valid_lsb": 0, "valid_width": 12, "source": "a"},
                {"seq": 1, "data": "0xab", "valid_lsb": 0, "valid_width": 8, "source": "b"},
            ],
        )
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["entry_raw"], "0xab234")
        self.assertEqual(payload["fields"]["opcode"]["raw_hex"], "0x4")
        self.assertEqual(payload["fields"]["cross"]["source"][0]["seq"], 0)
        self.assertEqual(payload["fields"]["cross"]["source"][1]["seq"], 1)
        self.assertEqual(payload["fields"]["tail"]["raw_hex"], "0xa")

    def test_total_bits_mismatch(self):
        with self.assertRaises(FragmentError):
            decode_entry(CONFIG, [{"seq": 0, "data": "0x12", "valid_lsb": 0, "valid_width": 8}])

    def test_valid_range_overflow(self):
        with self.assertRaises(FragmentError):
            decode_entry(CONFIG, [{"seq": 0, "data": "0x12", "valid_lsb": 4, "valid_width": 9}])


class ContractTests(unittest.TestCase):
    def payload(self):
        return decode_entry(
            {
                **CONFIG,
                "total_bits": 8,
                "fields": [{"name": "byte", "bits": "[7:0]"}],
            },
            [{"seq": 0, "data": "0xaa", "valid_lsb": 0, "valid_width": 8}],
        )

    def test_nested_objects_are_closed(self):
        payload = self.payload()
        mutations = []
        for target, key, value in (
            ("envelope", "errors", []),
            ("field", "decoded", 0xAA),
            ("source", "fallback", True),
            ("schema", "revision", 1),
        ):
            mutated = deepcopy(payload)
            if target == "envelope":
                mutated[key] = value
            elif target == "field":
                mutated["fields"]["byte"][key] = value
            elif target == "source":
                mutated["fields"]["byte"]["source"][0][key] = value
            else:
                mutated["schema"][key] = value
            mutations.append(mutated)
        for mutated in mutations:
            with self.subTest(mutated=mutated):
                with self.assertRaises(ResponseContractError):
                    validate_response(mutated)
                with self.assertRaises(ResponseContractError):
                    to_xout(mutated)

    def test_cross_field_facts_are_bound(self):
        payload = self.payload()
        mutations = []
        changes = (
            ("bits", "[6:0]"),
            ("raw_bin", "10101011"),
            ("raw_hex", "0xab"),
        )
        for key, value in changes:
            mutated = deepcopy(payload)
            mutated["fields"]["byte"][key] = value
            mutations.append(mutated)
        mutated = deepcopy(payload)
        mutated["entry_raw"] = "0xab"
        mutations.append(mutated)
        mutated = deepcopy(payload)
        mutated["total_bits"] = 7
        mutations.append(mutated)
        mutated = deepcopy(payload)
        source = mutated["fields"]["byte"]["source"][0]
        source["entry_bits"] = "[6:0]"
        source["fragment_bits"] = "[6:0]"
        mutations.append(mutated)
        for mutated in mutations:
            with self.subTest(mutated=mutated):
                with self.assertRaises(ResponseContractError):
                    validate_response(mutated, expected_action="decode")

    def test_warning_error_and_expected_action_contracts(self):
        error = error_response(
            FragmentError("valid_width must be positive", seq=0, valid_width=0),
            action="decode",
        )
        validate_response(error, expected_action="decode")
        error["error"]["details"]["fallback"] = 1
        with self.assertRaises(ResponseContractError):
            validate_response(error, expected_action="decode")
        with self.assertRaises(ResponseContractError):
            validate_response(self.payload(), expected_action="explain")

    def test_xout_does_not_hide_long_values(self):
        config = deepcopy(CONFIG)
        config["total_bits"] = 8
        config["fields"] = [
            {"name": "a", "bits": "[3:0]"},
            {"name": "b", "bits": "[2:1]"},
        ]
        payload = decode_entry(
            config,
            [{"seq": 0, "data": "0xaa", "valid_lsb": 0, "valid_width": 8}],
        )
        message = "m" * 5000
        payload["warnings"][0]["message"] = message
        output = to_xout(payload)
        self.assertIn(message, output)
        self.assertNotIn("...", output)


class CliTests(unittest.TestCase):
    def run_cli_proc(self, *args, input_text=None, check=False):
        env = os.environ.copy()
        env["PYTHONPATH"] = os.pathsep.join(
            part for part in (str(SRC), env.get("PYTHONPATH", "")) if part
        )
        return subprocess.run(
            [sys.executable, "-m", "xentry.cli", *args],
            cwd=str(ROOT),
            env=env,
            input=input_text,
            check=check,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )

    def run_cli(self, *args, input_text=None):
        return json.loads(self.run_cli_proc(*args, input_text=input_text, check=True).stdout)

    def test_json_stdin(self):
        request = {"api_version": "xentry.v1", "action": "decode", "config": CONFIG, "fragments": [
            {"seq": 0, "data": "0x1234", "valid_lsb": 0, "valid_width": 12},
            {"seq": 1, "data": "0xab", "valid_lsb": 0, "valid_width": 8},
        ]}
        payload = self.run_cli("--json", "-", input_text=json.dumps(request))
        self.assertTrue(payload["ok"])

    def test_json_arg(self):
        request = {"api_version": "xentry.v1", "action": "explain", "config": CONFIG}
        payload = self.run_cli("--json", json.dumps(request))
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["action"], "explain")

    def test_json_file(self):
        request = {"api_version": "xentry.v1", "action": "validate", "config": CONFIG}
        with tempfile.NamedTemporaryFile("w", encoding="utf-8", delete=False) as fh:
            json.dump(request, fh)
            path = fh.name
        try:
            payload = self.run_cli("--json", path)
            self.assertTrue(payload["ok"])
        finally:
            os.unlink(path)

    def test_xout_default(self):
        request = {"api_version": "xentry.v1", "action": "explain", "config": CONFIG}
        env = os.environ.copy()
        env["PYTHONPATH"] = os.pathsep.join(
            part for part in (str(SRC), env.get("PYTHONPATH", "")) if part
        )
        proc = subprocess.run(
            [sys.executable, "-m", "xentry.cli", json.dumps(request)],
            cwd=str(ROOT),
            env=env,
            check=True,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        self.assertTrue(proc.stdout.startswith("@xentry.explain.v1"))

    def test_json_config_text_and_file(self):
        cfg = load_config_text(json.dumps(CONFIG))
        config, _ = normalize_config(cfg)
        self.assertEqual(config.name, "entry")
        self.assertEqual(len(config.fields), 3)

        with tempfile.NamedTemporaryFile("w", encoding="utf-8", suffix=".json", delete=False) as fh:
            json.dump(CONFIG, fh)
            path = fh.name
        try:
            request = {
                "api_version": "xentry.v1", "action": "explain",
                "config_path": path, "request_id": "req-json",
            }
            payload = self.run_cli("--json", "-", input_text=json.dumps(request))
            self.assertTrue(payload["ok"])
            self.assertEqual(payload["request_id"], "req-json")
        finally:
            os.unlink(path)

    def test_yaml_comments_empty_lines_and_empty_scalar(self):
        cfg = load_config_text(
            """
# leading comment
name: entry
version: 1

total_bits: 8
fragment_byte_order: msb_first
bit_numbering: byte_lsb0
fields:
  # field comment
  - name: low
    bits: "[3:0]"
    description:
enabled: true
"""
        )
        self.assertEqual(cfg["name"], "entry")
        self.assertIn(cfg["fields"][0]["description"], ("", None))
        self.assertIs(cfg["enabled"], True)

    def test_error_xout_and_validate_xout(self):
        payload = error_response(
            FragmentError("valid_width must be positive", seq=0, valid_width=0),
            action="decode",
        )
        output = to_xout(payload)
        self.assertIn("@xentry.decode.v1", output)
        self.assertIn("INVALID_FRAGMENT", output)

        request = {"api_version": "xentry.v1", "action": "validate", "config": CONFIG}
        proc = self.run_cli_proc(json.dumps(request))
        self.assertEqual(proc.returncode, 0, proc.stderr)
        self.assertTrue(proc.stdout.startswith("@xentry.validate.v1"))

    def test_request_id_echo_on_error(self):
        request = {
            "api_version": "xentry.v1", "action": "decode",
            "config": CONFIG, "fragments": [], "request_id": "req-error",
        }
        proc = self.run_cli_proc("--json", "-", input_text=json.dumps(request))
        self.assertEqual(proc.returncode, 1)
        payload = json.loads(proc.stdout)
        self.assertEqual(payload["request_id"], "req-error")
        self.assertFalse(payload["ok"])

    def test_description_and_fragment_metadata_contract(self):
        config = {
            **CONFIG, "total_bits": 8,
            "fields": [{"name": "byte", "bits": "[7:0]", "description": "payload byte"}],
        }
        payload = decode_entry(
            config,
            [{
                "seq": 0, "data": "0xaa", "valid_lsb": 0, "valid_width": 8,
                "entry_id": 7, "time": "10ns", "source": "monitor", "line": 3, "tag": "t1",
            }],
        )
        field = payload["fields"]["byte"]
        self.assertEqual(field["description"], "payload byte")
        source = field["source"][0]
        self.assertEqual(source["entry_id"], 7)
        self.assertEqual(source["time"], "10ns")
        self.assertEqual(source["source"], "monitor")
        self.assertEqual(source["line"], 3)
        self.assertEqual(source["tag"], "t1")

    def test_validate_accepts_fragments(self):
        request = {
            "api_version": "xentry.v1", "action": "validate",
            "config": {
                **CONFIG, "total_bits": 8,
                "fields": [{"name": "byte", "bits": "[7:0]"}],
            },
            "fragments": [{"seq": 0, "data": "0xaa", "valid_lsb": 0, "valid_width": 8}],
        }
        payload = self.run_cli("--json", "-", input_text=json.dumps(request))
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["action"], "validate")

    def test_request_output_is_rejected(self):
        request = {
            "api_version": "xentry.v1",
            "action": "explain",
            "config": CONFIG,
            "output": {"format": "json"},
        }
        proc = self.run_cli_proc("--json", json.dumps(request))
        self.assertEqual(proc.returncode, 1)
        self.assertEqual(json.loads(proc.stdout)["error"]["code"], "INVALID_REQUEST")

    def test_retired_subcommands_and_aliases_are_rejected(self):
        request = json.dumps({"api_version": "xentry.v1", "action": "explain", "config": CONFIG})
        for invocation in (
            ("decode", "--config", "examples/entry.yaml"),
            ("--text", request),
            ("--xout", request),
            ("-help",),
        ):
            with self.subTest(invocation=invocation):
                self.assertEqual(self.run_cli_proc(*invocation).returncode, 2)

    def test_pretty_requires_json(self):
        request = json.dumps({"api_version": "xentry.v1", "action": "explain", "config": CONFIG})
        self.assertEqual(self.run_cli_proc("--pretty", request).returncode, 2)

    def test_error_response_sanitizes_empty_and_non_str_details(self):
        from xentry.decode import validate_entry

        bad_config = {
            **CONFIG,
            "fields": [{"type": "u8"}],
        }
        try:
            validate_entry(bad_config)
            self.fail("expected UnsupportedConfigField")
        except Exception as exc:
            payload = error_response(exc, action="validate")
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["error"]["code"], "UNSUPPORTED_CONFIG_FIELD")
        self.assertNotIn("field", payload["error"].get("details", {}))

    def test_canonicalizes_bits_and_yaml_edge_cases_and_single_warnings_header(self):
        from xentry.config import load_config_text
        from xentry.decode import explain_config
        from xentry.errors import ConfigError

        padded = {
            **CONFIG,
            "total_bits": 8,
            "fields": [{"name": "a", "bits": " [07:00] "}],
        }
        explained = explain_config(padded)
        self.assertEqual(explained["fields"][0]["bits"], "[7:0]")

        parsed = load_config_text(
            'name: "demo\\" # keep"\n'
            'fields:\n'
            '  -\n'
            '    name: f0\n'
            '    bits: "[3:0]"\n'
        )
        self.assertEqual(parsed["name"], 'demo\\" # keep')
        self.assertEqual(parsed["fields"][0]["name"], "f0")
        self.assertEqual(load_config_text('name: "\n')["name"], '"')
        with self.assertRaises(ConfigError):
            load_config_text("\tname: bad\n")

        overlap_cfg = {
            **CONFIG,
            "total_bits": 8,
            "fields": [
                {"name": "f0", "bits": "[7:0]"},
                {"name": "f1", "bits": "[3:0]"},
                {"name": "f2", "bits": "[7:4]"},
            ],
        }
        xout = to_xout(explain_config(overlap_cfg))
        self.assertEqual(xout.count("warnings:"), 1)


if __name__ == "__main__":
    unittest.main()
