import subprocess
import sys
import os
from pathlib import Path


def test_cli_help() -> None:
    env = os.environ.copy()
    env["PYTHONPATH"] = str(Path(__file__).resolve().parents[1] / "src")
    result = subprocess.run(
        [sys.executable, "-m", "xwaveform.cli", "--help"],
        text=True,
        capture_output=True,
        env=env,
        timeout=30,
    )
    assert result.returncode == 0, result.stderr
    assert "usage:" in result.stdout.lower()

def test_cli_render_default_text_output(tmp_path: Path) -> None:
    import json
    import struct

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

