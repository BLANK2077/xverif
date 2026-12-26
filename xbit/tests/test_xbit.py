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

from xbit.check import run_check
from xbit.errors import DivisionByZero, ParseError, ValueError2State, WidthError
from xbit.eval import parse_vars
from xbit.format import ResponseContractError, failure, success, to_xout, validate_response
from xbit.agent.stdio import validate_wrapped_response, wrap_response
from xbit.literal import parse_value
from xbit import ops


class LiteralTests(unittest.TestCase):
    def test_2state_rejects_x(self):
        with self.assertRaises(ValueError2State):
            parse_value("4'b10xz")


class OpTests(unittest.TestCase):
    def test_bad_slice(self):
        with self.assertRaises(WidthError):
            ops.slice_bits(parse_value("8'hff"), 15, 8)

    def test_division_by_zero_is_typed_for_divide_and_modulo(self):
        for op in ("/", "%"):
            with self.assertRaises(DivisionByZero):
                ops.binary_arithmetic(op, parse_value("64'd1"), parse_value("64'd0"))


class EvalTests(unittest.TestCase):
    def test_duplicate_variable_assignment_is_rejected(self):
        with self.assertRaises(ParseError):
            parse_vars(["data=8'h01", "data=8'h02"])


class CheckTests(unittest.TestCase):
    def test_check_rejects_wrapped_values_and_multiple_sources(self):
        with self.assertRaises(ParseError):
            run_check("valid", values_payload={"values": {"valid": "1'b1"}})
        with self.assertRaises(ParseError):
            run_check("valid", var_items=["valid=1'b1"],
                      values_payload={"valid": "1'b1"})


class CliTests(unittest.TestCase):
    def run_cli(self, *args):
        env = os.environ.copy()
        env["PYTHONPATH"] = os.pathsep.join(
            part for part in (str(SRC), env.get("PYTHONPATH", "")) if part
        )
        proc = subprocess.run(
            [sys.executable, "-m", "xbit.cli", *args],
            cwd=str(ROOT),
            env=env,
            check=True,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        return json.loads(proc.stdout)

    def test_default_xout_is_token_efficient_domain_text(self):
        payload = success("conv", result=parse_value("8'h5a"))
        output = to_xout(payload)
        self.assertIn("  result: 8'h5a", output)
        self.assertIn("  unsigned: 90", output)
        self.assertNotIn("pointer\tkind\tvalue", output)

    def test_response_contract_rejects_unknown_or_contradictory_fields(self):
        payload = success("conv", result=parse_value("8'h5a"))
        unknown = deepcopy(payload)
        unknown["input"] = "8'h00"
        contradictory = deepcopy(payload)
        contradictory["result"]["hex"] = "0x00"
        for mutated in (unknown, contradictory):
            with self.assertRaises(ResponseContractError):
                validate_response(mutated)

    def test_response_contract_rejects_cross_field_contradictions(self):
        known = success("conv", result=parse_value("8'h5a"))
        check = success(
            "check",
            result=parse_value("1'b1"),
            matched=True,
            evaluated={"ready": "1'b1"},
        )
        unknown = success("conv", result=parse_value("4'b10xz", state="4state"))
        mutations = []
        bad_signed = deepcopy(known)
        bad_signed["result"]["signed_value"] = True
        mutations.append(bad_signed)
        too_wide = deepcopy(known)
        too_wide["result"]["unsigned"] = 0x15A
        mutations.append(too_wide)
        mismatched = deepcopy(check)
        mismatched["matched"] = False
        mutations.append(mismatched)
        oversized_mask = deepcopy(unknown)
        oversized_mask["result"]["x_mask"] = "0x12"
        mutations.append(oversized_mask)
        for mutated in mutations:
            with self.subTest(mutated=mutated):
                with self.assertRaises(ResponseContractError):
                    validate_response(mutated)

    def test_error_expected_op_and_stdio_correlation_are_strict(self):
        payload = failure(WidthError("bad width", width=8), op="slice")
        with self.assertRaises(ResponseContractError):
            validate_response(payload, expected_op="conv")

        request = {"id": 7, "jsonrpc": "2.0"}
        response = wrap_response(request, success("conv", result=parse_value("8'h5a")))
        validate_wrapped_response(request, response)
        wrong_id = deepcopy(response)
        wrong_id["id"] = 8
        with self.assertRaises(Exception):
            validate_wrapped_response(request, wrong_id)
        missing_jsonrpc = deepcopy(response)
        del missing_jsonrpc["jsonrpc"]
        with self.assertRaises(Exception):
            validate_wrapped_response(request, missing_jsonrpc)

    def test_error_contract_rejects_unknown_detail_fields(self):
        payload = failure(
            WidthError("slice range is invalid for value width",
                       msb=15, lsb=8, width=8),
            op="slice",
        )
        payload["error"]["details"]["fallback_value"] = 0
        with self.assertRaises(ResponseContractError):
            validate_response(payload)

    def test_cli_conv_slice_index_concat_repeat(self):
        cases = [
            (("conv", "8'h5a"), 90),
            (("slice", "32'hdead_beef", "15", "8"), 0xBE),
            (("index", "8'h80", "7"), 1),
            (("concat", "4'ha", "4'h5"), 0xA5),
            (("repeat", "4", "2'b10"), 0xAA),
        ]
        for args, expected in cases:
            with self.subTest(args=args):
                payload = self.run_cli(*args, "--json")
                self.assertTrue(payload["ok"])
                self.assertEqual(payload["result"]["unsigned"], expected)

    def test_cli_resize_reverse_mask_align(self):
        cases = [
            (("trunc", "16'h12ff", "--to", "8"), 0xFF),
            (("zext", "8'h80", "--to", "16"), 0x80),
            (("sext", "8'h80", "--to", "16"), 0xFF80),
            (("reverse", "8'b1000_0000"), 0x01),
            (("mask", "--width", "13"), 0x1FFF),
            (("align", "13'd17", "--to", "8"), 24),
        ]
        for args, expected in cases:
            with self.subTest(args=args):
                payload = self.run_cli(*args, "--json")
                self.assertTrue(payload["ok"])
                self.assertEqual(payload["result"]["unsigned"], expected)

    def test_cli_unary_ops(self):
        cases = [
            (("popcount", "32'hdeadbeef"), bin(0xDEADBEEF).count("1")),
            (("onehot", "8'h20"), 1),
            (("onehot0", "8'h00"), 1),
            (("onehot0", "8'h03"), 0),
            (("gray2bin", "4'b1110"), 0b1011),
            (("bin2gray", "4'b1011"), 0b1110),
        ]
        for args, expected in cases:
            with self.subTest(args=args):
                payload = self.run_cli(*args, "--json")
                self.assertTrue(payload["ok"])
                self.assertEqual(payload["result"]["unsigned"], expected)

    def test_cli_check_success_from_vars_and_values_file(self):
        payload = self.run_cli(
            "check", "--expr", "valid && ready",
            "--var", "valid=1'b1", "--var", "ready=1'b0", "--json",
        )
        self.assertTrue(payload["ok"])
        self.assertFalse(payload["matched"])
        self.assertEqual(payload["evaluated"], {"ready": "1'h0", "valid": "1'h1"})

        with tempfile.TemporaryDirectory() as directory:
            values = Path(directory) / "values.json"
            values.write_text(json.dumps({"valid": "1'b1", "ready": "1'b0"}))
            payload = self.run_cli(
                "check", "--expr", "valid || ready", "--values", str(values), "--json",
            )
        self.assertTrue(payload["ok"])
        self.assertTrue(payload["matched"])
        self.assertEqual(payload["result"]["unsigned"], 1)

    def test_cli_conv_signed_and_four_state(self):
        payload = self.run_cli("conv", "8'h80", "--signed", "--json")
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["result"]["width"], 8)
        self.assertTrue(payload["result"]["signed"])
        self.assertEqual(payload["result"]["signed_value"], -128)

        payload = self.run_cli("conv", "-42", "--json")
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["result"]["width"], 32)
        self.assertEqual(payload["result"]["signed_value"], -42)

        payload = self.run_cli("conv", "4'b10xz", "--state", "4", "--json")
        self.assertTrue(payload["ok"])
        self.assertFalse(payload["result"]["known"])
        self.assertEqual(payload["result"]["x_mask"], "0x2")
        self.assertEqual(payload["result"]["z_mask"], "0x1")
        self.assertEqual(payload["result"]["sv"], "4'h?")

    def test_agent_stdio(self):
        env = os.environ.copy()
        env["PYTHONPATH"] = os.pathsep.join(
            part for part in (str(SRC), env.get("PYTHONPATH", "")) if part
        )
        request = {"id": 7, "method": "xbit.eval", "params": {"expr": "8'shff >>> 1"}}
        proc = subprocess.run(
            [sys.executable, "-m", "xbit.cli", "agent", "serve", "--stdio"],
            input=json.dumps(request) + "\n",
            cwd=str(ROOT),
            env=env,
            check=True,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        payload = json.loads(proc.stdout)
        self.assertEqual(payload["id"], 7)
        self.assertTrue(payload["ok"])
        self.assertEqual(payload["result"]["unsigned"], 255)

    def test_unary_postfix_precedence_and_short_circuit(self):
        from xbit.eval import eval_expr

        a = parse_value("4'b0010")
        self.assertEqual(eval_expr("!a[0]", {"a": a}).value, 1)
        self.assertEqual(eval_expr("!a[1]", {"a": a}).value, 0)
        b = parse_value("16'h0101")
        self.assertEqual(eval_expr("-b[15:8]", {"b": b}).value, 0xFF)
        self.assertEqual(eval_expr("1'b0 && (8'd1 / 8'd0)").value, 0)
        self.assertEqual(eval_expr("1'b1 || (8'd1 / 8'd0)").value, 1)
        self.assertEqual(eval_expr("1'b0 ? (8'd1 / 8'd0) : 8'h5a").value, 0x5A)

    def test_signed_unsized_positive_large_and_repeat_shift_safety(self):
        from xbit.errors import EvalError
        from xbit.eval import eval_expr

        big = parse_value("4294967295")
        self.assertEqual(big.width, 33)
        self.assertEqual(big.signed_value, 4294967295)
        self.assertEqual(eval_expr("4294967295 < 0").value, 0)
        with self.assertRaises(EvalError):
            eval_expr("{-1{4'ha}}")
        shifted = eval_expr("8'hff << 64'hffffffffffffffff")
        self.assertEqual(shifted.value, 0)
        self.assertEqual(shifted.width, 8)
        aligned = ops.align(parse_value("8'sd127"), 8)
        self.assertEqual(aligned.signed_value, 128)

    def test_four_state_literals_left_extension_hex_and_eval_serialization(self):
        from xbit.eval import eval_expr

        dec_x = parse_value("8'dx", state="4state")
        self.assertEqual(dec_x.to_bin(), "xxxx_xxxx")
        dec_z = parse_value("8'dz", state="4state")
        self.assertEqual(dec_z.to_bin(), "zzzz_zzzz")
        ext_x = parse_value("8'bx", state="4state")
        self.assertEqual(ext_x.to_bin(), "xxxx_xxxx")
        one_x = parse_value("1'bx", state="4state")
        self.assertEqual(one_x.to_sv("h"), "1'hx")
        self.assertEqual(parse_value(one_x.to_sv("h"), state="4state").to_bin(), "x")
        eval_x = success("eval", result=eval_expr("4'bx", state="4state"))
        self.assertTrue(eval_x["ok"])
        self.assertIsNone(eval_x["result"]["bool"])
        with self.assertRaises(ParseError):
            parse_value("8'b12")
        with self.assertRaises(ParseError):
            parse_value("8'b_")

    def test_signed_bitwise_and_resize_and_agent_malformed_types(self):
        from xbit.cli import parse_input
        from xbit.eval import eval_expr
        from types import SimpleNamespace

        bw = eval_expr("4'sb1111 & 8'sb11111111")
        self.assertTrue(bw.signed)
        self.assertEqual(bw.signed_value, -1)
        resized = parse_input(
            "4'shf",
            SimpleNamespace(state="2state", width=8, signed=None),
        )
        self.assertTrue(resized.signed)
        self.assertEqual(resized.signed_value, -1)

        env = os.environ.copy()
        env["PYTHONPATH"] = os.pathsep.join(
            part for part in (str(SRC), env.get("PYTHONPATH", "")) if part
        )
        proc = subprocess.run(
            [sys.executable, "-m", "xbit.cli", "agent", "serve", "--stdio"],
            input=json.dumps({"method": 123, "params": {}}) + "\n",
            cwd=str(ROOT),
            env=env,
            check=True,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        payload = json.loads(proc.stdout)
        self.assertFalse(payload["ok"])
        self.assertEqual(payload["error"]["code"], "EVAL_ERROR")


if __name__ == "__main__":
    unittest.main()
