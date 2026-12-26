import json
import os
import struct
import subprocess
import sys
from pathlib import Path

from PIL import Image


def test_cli_help() -> None:
    env = os.environ.copy()
    env["PYTHONPATH"] = str(Path(__file__).resolve().parents[1] / "src")
    result = subprocess.run(
        [sys.executable, "-m", "xwaveform.cli", "--help"],
        check=False,
        text=True,
        capture_output=True,
        env=env,
        timeout=30,
    )
    assert result.returncode == 0, result.stderr
    assert "usage:" in result.stdout.lower()


def test_cli_render_default_text_output(tmp_path: Path) -> None:
    data = tmp_path / "sig.u64bin"
    with data.open("wb") as stream:
        for tick, value in ((0, 0), (256000, 1)):
            stream.write(struct.pack("<Q", tick))
            stream.write(struct.pack("<Q", value))
            stream.write(struct.pack("<Q", 0xFF))
    manifest = tmp_path / "manifest.json"
    manifest.write_text(json.dumps({
        "version": 1,
        "format": "u64bin.v1",
        "list": "basic",
        "begin": "0ns",
        "end": "256ns",
        "signals": [{
            "index": 0,
            "signal": "top.sig",
            "file": "sig.u64bin",
            "row_count": 2,
            "width": 8,
            "word_count": 1,
            "columns": 2,
        }],
    }), encoding="utf-8")
    output = tmp_path / "wave.jpg"
    env = os.environ.copy()
    env["PYTHONPATH"] = str(Path(__file__).resolve().parents[1] / "src")
    result = subprocess.run(
        [
            sys.executable, "-m", "xwaveform.cli", "render",
            "--manifest", str(manifest), "--output", str(output),
            "--width", "512",
        ],
        text=True,
        capture_output=True,
        env=env,
        timeout=60,
    )
    assert result.returncode == 0, result.stderr
    assert f"image_file={output}" in result.stdout
    assert "stats_file=" in result.stdout
    assert output.is_file()
    assert output.with_suffix(".jpg.stats.json").is_file()


def test_public_render_creates_jpeg_and_stats(tmp_path):
    cli = Path(__file__).resolve().parents[2] / "tools/xwaveform"
    (tmp_path / "sample.bin").write_bytes(struct.pack("<6Q", 0, 1, 3, 1000, 2, 3))
    manifest = {
        "version": 1,
        "format": "u64bin.v1",
        "list": "pins",
        "begin": "0ns",
        "end": "1ns",
        "signals": [
            {
                "index": 0,
                "signal": "dut.pin",
                "file": "sample.bin",
                "row_count": 2,
                "width": 2,
                "word_count": 1,
                "columns": 3,
            }
        ],
    }
    (tmp_path / "manifest.json").write_text(json.dumps(manifest), encoding="utf-8")
    proc = subprocess.run(
        [
            cli,
            "render",
            "--manifest",
            "manifest.json",
            "--output",
            "image.jpg",
            "--stats-file",
            "custom.json",
            "--width",
            "512",
            "--json",
        ],
        check=False,
        text=True,
        capture_output=True,
        cwd=tmp_path,
        timeout=30,
        env={**os.environ, "PYTHON": sys.executable},
    )
    assert proc.returncode == 0, proc.stderr
    report = json.loads(proc.stdout)
    assert (report["row_count"], report["signal_count"]) == (2, 1)
    assert Path(report["stats_file"]).name == "custom.json"
    with Image.open(tmp_path / report["image_file"]) as image:
        image.load()
        assert (image.format, image.width) == ("JPEG", 512)
    sig = json.loads((tmp_path / report["stats_file"]).read_text(encoding="utf-8"))["signals"][0]
    assert (sig["signal"], sig["min_hex"], sig["max_hex"]) == ("dut.pin", "0x1", "0x2")


def test_render_json_returns_structured_error_on_missing_manifest(tmp_path):
    cli = Path(__file__).resolve().parents[2] / "tools/xwaveform"
    proc = subprocess.run(
        [
            cli,
            "render",
            "--manifest",
            str(tmp_path / "does_not_exist.json"),
            "--output",
            str(tmp_path / "out.jpg"),
            "--json",
        ],
        check=False,
        text=True,
        capture_output=True,
        cwd=tmp_path,
        timeout=30,
        env={**os.environ, "PYTHON": sys.executable},
    )
    assert proc.returncode == 1
    payload = json.loads(proc.stdout)
    assert payload["ok"] is False
    assert payload["error"]["code"] == "RENDER_ERROR"
    assert payload["error"]["message"]
