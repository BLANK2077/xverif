import json
import struct
import tempfile
import unittest
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from xwaveform.loader import load_manifest, load_signal
from xwaveform.loader import SignalData
from xwaveform.render import (
    _format_time_ns,
    _plot_left,
    _stats_for,
    _text_width,
    _time_axis,
    _value_y_positions,
    render_waveform,
)


class XwaveformTest(unittest.TestCase):
    def _write_u64bin(self, path, rows, word_count=1):
        with path.open("wb") as f:
            for row in rows:
                time_tick, value_words, known_words = row
                f.write(struct.pack("<Q", time_tick))
                for word in value_words:
                    f.write(struct.pack("<Q", word))
                for word in known_words:
                    f.write(struct.pack("<Q", word))

    def _write_manifest(self, root, signals):
        manifest = {
            "version": 1,
            "format": "u64bin.v1",
            "list": "basic",
            "begin": "0ns",
            "end": "256ns",
            "signals": signals,
        }
        manifest_path = root / "manifest.json"
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        return manifest_path

    def test_load_and_render_u64bin(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            data = root / "sig.u64bin"
            self._write_u64bin(data, [
                (0, [0], [1]),
                (128000, [1], [1]),
                (256000, [0], [1]),
            ])
            manifest_path = self._write_manifest(root, [{
                    "index": 0,
                    "signal": "top.sig",
                    "file": "sig.u64bin",
                    "row_count": 3,
                    "width": 1,
                    "word_count": 1,
                    "columns": 3,
                }])
            loaded = load_manifest(manifest_path)
            sig = load_signal(loaded, "top.sig")
            self.assertEqual(sig.row_count, 3)
            out = root / "wave.jpg"
            result = render_waveform(manifest_path, out, width=4096)
            self.assertTrue(out.exists())
            self.assertEqual(result["width"], 4096)
            stats = json.loads((root / "wave.jpg.stats.json").read_text())
            self.assertEqual(stats["signals"][0]["min_hex"], "0x0")
            self.assertEqual(stats["signals"][0]["max_hex"], "0x1")

    def test_render_native_ticks_with_large_nonzero_origin(self):
        # At 100 ns per tick this four-tick window spans 400 ns. Converting the
        # absolute ticks to float before subtracting the origin loses the edge.
        begin = (1 << 60) + 1
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "sig.u64bin", [
                (begin, [0], [1]),
                (begin + 2, [1], [1]),
            ])
            signal = {"signal": "top.sig", "file": "sig.u64bin", "row_count": 2,
                      "width": 1, "word_count": 1, "columns": 3}
            path = self._write_manifest(root, [signal])
            manifest = json.loads(path.read_text())
            manifest.update(begin=f"{begin * 100}ns", end=f"{(begin + 4) * 100}ns",
                            begin_tick=begin, end_tick=begin + 4, tick_fs=100_000_000)
            path.write_text(json.dumps(manifest))
            out = root / "wave.jpg"
            render_waveform(path, out, width=1000, quality=100, cursor_count=2)
            with Image.open(out) as image:
                pixels = np.asarray(image.convert("RGB")).astype(int)
            guides = np.flatnonzero(pixels[40, :, 0] - pixels[40, :, 2] > 50)
            left, right = guides[0], guides[-1]
            high = pixels[53, left:right + 1, :]
            rising_x = left + np.flatnonzero(high[:, 2] - high[:, 0] > 85)[0]
            self.assertAlmostEqual(rising_x, (left + right) / 2, delta=1)

    def test_render_numeric_values_and_alternating_background(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "sig_a.u64bin", [
                (0, [0], [0xff]),
                (128000, [7], [0xff]),
                (256000, [3], [0xff]),
            ])
            self._write_u64bin(root / "sig_b.u64bin", [
                (0, [1], [0xff]),
                (128000, [2], [0xff]),
                (256000, [1], [0xff]),
            ])
            manifest_path = self._write_manifest(root, [
                {
                    "index": 0,
                    "signal": "top.sig_a",
                    "file": "sig_a.u64bin",
                    "row_count": 3,
                    "width": 8,
                    "word_count": 1,
                    "columns": 3,
                },
                {
                    "index": 1,
                    "signal": "top.sig_b",
                    "file": "sig_b.u64bin",
                    "row_count": 3,
                    "width": 8,
                    "word_count": 1,
                    "columns": 3,
                },
            ])
            out = root / "wave.jpg"
            result = render_waveform(manifest_path, out, width=512, height_per_signal=24, quality=100)
            self.assertEqual(result["signal_count"], 2)
            stats = json.loads((root / "wave.jpg.stats.json").read_text())
            self.assertEqual(stats["signals"][0]["min_hex"], "0x0")
            self.assertEqual(stats["signals"][0]["max_hex"], "0x7")
            image = Image.open(out).convert("RGB")
            row0 = image.getpixel((4, 50))
            row1 = image.getpixel((4, 74))
            self.assertNotEqual(row0, row1)
            self.assertLess(sum(row1), sum(row0))

    def test_value_plot_uses_full_width_words(self):
        data = SignalData(
            signal="top.wide",
            time_tick=np.array([0, 128000, 256000], dtype=np.uint64),
            value_words=np.array([[0, 0], [0, 1], [0, 2]], dtype=np.uint64),
            known_words=np.array([[0xffffffffffffffff, 0xffffffffffffffff],
                                  [0xffffffffffffffff, 0xffffffffffffffff],
                                  [0xffffffffffffffff, 0xffffffffffffffff]], dtype=np.uint64),
            width=128,
            word_count=2,
            row_count=3,
        )
        ys, known = _value_y_positions(data, high=10, low=30, mid=20)
        self.assertTrue(known.all())
        self.assertEqual(ys.tolist(), [30, 20, 10])

    def test_cursor_time_labels_use_ns(self):
        self.assertEqual(_format_time_ns(0), "0ns")
        self.assertEqual(_format_time_ns(1000), "1ns")
        self.assertEqual(_format_time_ns(145455), "145.455ns")
        self.assertEqual(_format_time_ns(1_000_000), "1000ns")

    def test_fractional_tick_scale_preserves_all_manifest_digits(self):
        # One million ticks converts fs to ns without changing the decimal digits.
        scale = "1.00000000000000000000000000001"
        begin, _, units_per_tick, places = _time_axis({
            "begin_tick": 1_000_000, "end_tick": 2_000_000, "tick_fs": scale,
        })
        self.assertEqual(_format_time_ns(begin * units_per_tick, places), scale + "ns")

    def test_plot_left_tracks_label_right_edge(self):
        image = Image.new("RGB", (512, 128), (255, 255, 255))
        draw = ImageDraw.Draw(image)
        font = ImageFont.load_default()
        signals = [
            {"signal": "top.short"},
            {"signal": "very.long.hierarchy.u_subsystem.u_block.u_if.payload_valid"},
        ]
        expected = 8 + _text_width(draw, signals[1]["signal"][-48:], font) + 30
        self.assertEqual(_plot_left(draw, signals, font), expected)


    def test_value_y_positions_constant_and_unknown_samples(self):
        constant = SignalData(
            signal="top.const",
            time_tick=np.array([0, 1, 2], dtype=np.uint64),
            value_words=np.array([[5], [5], [5]], dtype=np.uint64),
            known_words=np.array([[0xff], [0xff], [0xff]], dtype=np.uint64),
            width=8, word_count=1, row_count=3,
        )
        ys, known = _value_y_positions(constant, high=10, low=30, mid=20)
        self.assertTrue(known.all())
        self.assertEqual(ys.tolist(), [20, 20, 20])

        mixed = SignalData(
            signal="top.mixed",
            time_tick=np.array([0, 1, 2], dtype=np.uint64),
            value_words=np.array([[0], [7], [3]], dtype=np.uint64),
            known_words=np.array([[0xff], [0], [0xff]], dtype=np.uint64),
            width=8, word_count=1, row_count=3,
        )
        ys, known = _value_y_positions(mixed, high=10, low=30, mid=20)
        self.assertEqual(known.tolist(), [True, False, True])
        self.assertEqual(int(ys[1]), int(ys[0]))
        self.assertLess(int(ys[2]), int(ys[0]))

    def test_render_all_unknown_samples_has_null_numeric_stats(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "unknown.u64bin", [
                (0, [0], [0]),
                (128000, [1], [0]),
                (256000, [2], [0]),
            ])
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.unknown", "file": "unknown.u64bin",
                "row_count": 3, "width": 8, "word_count": 1, "columns": 3,
            }])
            out = root / "unknown.jpg"
            result = render_waveform(manifest_path, out, width=512)
            self.assertTrue(out.exists())
            stats = json.loads((out.with_suffix(".jpg.stats.json")).read_text())
            signal = stats["signals"][0]
            self.assertEqual(signal["known_sample_count"], 0)
            self.assertEqual(signal["unknown_sample_count"], 3)
            for key in ("min_hex", "max_hex", "mean", "mean_decimal"):
                self.assertIsNone(signal[key], key)

    def test_render_min_value_updates_after_first_sample(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "min.u64bin", [
                (0, [5], [0xff]),
                (128000, [1], [0xff]),
                (256000, [3], [0xff]),
            ])
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.min", "file": "min.u64bin",
                "row_count": 3, "width": 8, "word_count": 1, "columns": 3,
            }])
            out = root / "min.jpg"
            render_waveform(manifest_path, out, width=512)
            stats = json.loads((out.with_suffix(".jpg.stats.json")).read_text())
            signal = stats["signals"][0]
            self.assertEqual(signal["min_hex"], "0x1")
            self.assertEqual(signal["max_hex"], "0x5")

    def test_render_cursor_count_has_minimum_two(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "sig.u64bin", [(0, [0], [1]), (256000, [1], [1])])
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.sig", "file": "sig.u64bin",
                "row_count": 2, "width": 1, "word_count": 1, "columns": 2,
            }])
            result = render_waveform(manifest_path, root / "wave.jpg", width=512, cursor_count=1)
            self.assertEqual(result["cursor_count"], 2)

    def test_load_signal_unknown_name_raises_key_error(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "sig.u64bin", [(0, [0], [1])])
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.sig", "file": "sig.u64bin",
                "row_count": 1, "width": 1, "word_count": 1, "columns": 1,
            }])
            loaded = load_manifest(manifest_path)
            with self.assertRaisesRegex(KeyError, "signal not found in manifest"):
                load_signal(loaded, "top.missing")

    def _assert_rising_edge_x(self, manifest_path, image_path, expected):
        render_waveform(manifest_path, image_path, width=1000, quality=100, cursor_count=3)
        with Image.open(image_path) as image:
            pixels = np.asarray(image.convert("RGB")).astype(int)
        guides = np.flatnonzero(pixels[40, :, 0] - pixels[40, :, 2] > 50)
        left, right = guides[0], guides[-1]
        high = pixels[53, left:right + 1, :]
        rising_x = left + np.flatnonzero(high[:, 2] - high[:, 0] > 85)[0]
        self.assertAlmostEqual(rising_x, expected, delta=1)

    def test_render_uses_manifest_tick_scale(self):
        # 10 ps/tick: the 2560 ns edge is the midpoint of a 0-5120 ns window (x=521).
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "sig.u64bin", [(0, [0], [1]), (256000, [1], [1])])
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.sig", "file": "sig.u64bin",
                "row_count": 2, "width": 1, "word_count": 1, "columns": 3,
            }])
            manifest = json.loads(manifest_path.read_text())
            manifest.update(begin="0ns", end="5120ns", begin_tick=0,
                            end_tick=512000, tick_fs=10000)
            manifest_path.write_text(json.dumps(manifest))
            self._assert_rising_edge_x(manifest_path, root / "scale.jpg", 521)

    def test_render_without_tick_fields_keeps_1ps_interpretation(self):
        # Legacy manifests have no tick fields; the same ticks then mean 256 ns (x=112).
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "sig.u64bin", [(0, [0], [1]), (256000, [1], [1])])
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.sig", "file": "sig.u64bin",
                "row_count": 2, "width": 1, "word_count": 1, "columns": 3,
            }])
            manifest = json.loads(manifest_path.read_text())
            manifest.update(begin="0ns", end="5120ns")
            manifest_path.write_text(json.dumps(manifest))
            self._assert_rising_edge_x(manifest_path, root / "legacy.jpg", 112)

    def test_render_rejects_incomplete_tick_fields(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "sig.u64bin", [(0, [0], [1]), (256000, [1], [1])])
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.sig", "file": "sig.u64bin",
                "row_count": 2, "width": 1, "word_count": 1, "columns": 3,
            }])
            manifest = json.loads(manifest_path.read_text())
            manifest.update(begin="0ns", end="5120ns", begin_tick=0, end_tick=512000)
            manifest_path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "incomplete manifest time axis"):
                render_waveform(manifest_path, root / "incomplete.jpg", width=1000)

    def test_render_rejects_max_end_without_tick_fields(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            self._write_u64bin(root / "sig.u64bin", [(0, [0], [1]), (256000, [1], [1])])
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.sig", "file": "sig.u64bin",
                "row_count": 2, "width": 1, "word_count": 1, "columns": 3,
            }])
            manifest = json.loads(manifest_path.read_text())
            manifest.update(begin="0ns", end="max")
            manifest_path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "could not convert string to float"):
                render_waveform(manifest_path, root / "max.jpg", width=1000)

    def test_empty_signal_row_count_zero_loads_and_renders(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "empty.u64bin").write_bytes(b"")
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.empty", "file": "empty.u64bin",
                "row_count": 0, "width": 8, "word_count": 1, "columns": 3,
            }])
            loaded = load_manifest(manifest_path)
            sig = load_signal(loaded, "top.empty")
            self.assertEqual(sig.row_count, 0)
            self.assertEqual(sig.time_tick.shape, (0,))
            out = root / "empty.jpg"
            result = render_waveform(manifest_path, out, width=512)
            self.assertTrue(out.exists())
            self.assertEqual(result["row_count"], 0)
            stats = json.loads((root / "empty.jpg.stats.json").read_text())
            self.assertIsNone(stats["signals"][0]["mean"])

    def test_wide_1088_bit_stats_and_high_bit_masking(self):
        # 1088-bit all-ones must not raise OverflowError when computing mean_decimal
        word_count = 17
        all_ones = np.full((1, word_count), 0xffffffffffffffff, dtype=np.uint64)
        wide = SignalData(
            signal="top.wide1088",
            time_tick=np.array([0], dtype=np.uint64),
            value_words=all_ones,
            known_words=all_ones,
            width=1088,
            word_count=word_count,
            row_count=1,
        )
        stats = _stats_for(wide)
        self.assertIsNone(stats["mean"])
        self.assertEqual(stats["mean_decimal"], f"{(1 << 1088) - 1}.000000")
        self.assertEqual(stats["max_hex"], hex((1 << 1088) - 1))

        # Unused high padding bits above width=8 must be masked out
        padded = SignalData(
            signal="top.padded",
            time_tick=np.array([0], dtype=np.uint64),
            value_words=np.array([[0xdeadbeef000000a5]], dtype=np.uint64),
            known_words=np.array([[0x00000000000000ff]], dtype=np.uint64),
            width=8,
            word_count=1,
            row_count=1,
        )
        pstats = _stats_for(padded)
        self.assertEqual(pstats["min_hex"], "0xa5")
        self.assertEqual(pstats["max_hex"], "0xa5")
        self.assertAlmostEqual(pstats["mean"], 0xa5)

    def test_out_of_window_sample_does_not_draw_false_right_edge(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            # Sample 0 at 0ns is 0; sample 1 at 512ns (beyond end=256ns) is 1
            self._write_u64bin(root / "sig.u64bin", [
                (0, [0], [1]),
                (512000, [1], [1]),
            ])
            manifest_path = self._write_manifest(root, [{
                "index": 0, "signal": "top.sig", "file": "sig.u64bin",
                "row_count": 2, "width": 1, "word_count": 1, "columns": 3,
            }])
            out = root / "clip.jpg"
            render_waveform(manifest_path, out, width=512, quality=100, cursor_count=2)
            with Image.open(out) as image:
                pixels = np.asarray(image.convert("RGB")).astype(int)
            guides = np.flatnonzero(pixels[40, :, 0] - pixels[40, :, 2] > 50)
            right = guides[-1]
            # High row (y=53) at right edge should NOT have blue waveform pixel
            self.assertLessEqual(int(pixels[53, right, 2] - pixels[53, right, 0]), 50)


if __name__ == "__main__":
    unittest.main()
