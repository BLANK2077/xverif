from __future__ import annotations

import json
from decimal import Decimal, InvalidOperation, localcontext
from fractions import Fraction
from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from .loader import SignalData, load_manifest, load_signal


def _known(data: SignalData) -> np.ndarray:
    if data.known_words.shape[1] == 0:
        return np.zeros(data.row_count, dtype=bool)
    full = np.ones(data.row_count, dtype=bool)
    remaining = data.width
    for idx in range(data.word_count):
        bits = min(64, max(0, remaining))
        if bits <= 0:
            break
        mask = np.uint64((1 << bits) - 1) if bits < 64 else np.uint64(0xffffffffffffffff)
        full &= (np.asarray(data.known_words[:, idx], dtype=np.uint64) & mask) == mask
        remaining -= bits
    return full


def _hex_words(words: np.ndarray, width: int | None = None) -> str:
    if width is not None:
        return hex(_words_to_int(words, width=width))
    parts = [f"{int(v):016x}" for v in reversed(words.tolist())]
    text = "".join(parts).lstrip("0") or "0"
    return "0x" + text


def _words_to_int(words: np.ndarray, width: int | None = None) -> int:
    value = 0
    for word in reversed(words.tolist()):
        value = (value << 64) | int(word)
    if width is not None:
        if width <= 0:
            return 0
        value &= (1 << width) - 1
    return value


def _ratio_from_ints(value: int, minimum: int, maximum: int) -> float:
    span = maximum - minimum
    if span <= 0:
        return 0.5
    offset = value - minimum
    shift = max(0, span.bit_length() - 53)
    return float(offset >> shift) / float(span >> shift)


def _value_y_positions(data: SignalData, high: int, low: int, mid: int) -> tuple[np.ndarray, np.ndarray]:
    known = _known(data)
    ys = np.full(data.row_count, mid, dtype=np.int64)
    if data.row_count == 0:
        return ys, known

    values = [
        _words_to_int(np.asarray(data.value_words[idx], dtype=np.uint64), width=data.width)
        for idx in range(data.row_count)
    ]
    known_values = [values[idx] for idx, is_known in enumerate(known.tolist()) if is_known]
    if not known_values:
        return ys, known

    minimum = min(known_values)
    maximum = max(known_values)
    last_y = mid
    for idx, value in enumerate(values):
        if bool(known[idx]):
            ratio = _ratio_from_ints(value, minimum, maximum)
            last_y = int(round(low - ratio * (low - high)))
            ys[idx] = last_y
        else:
            ys[idx] = last_y
    return ys, known


def _stats_for(data: SignalData) -> dict[str, Any]:
    known = _known(data)
    known_indices = np.nonzero(known)[0]
    item: dict[str, Any] = {
        "signal": data.signal,
        "row_count": data.row_count,
        "known_sample_count": int(known_indices.size),
        "unknown_sample_count": int(data.row_count - known_indices.size),
    }
    if known_indices.size:
        min_idx = max_idx = int(known_indices[0])
        min_value = max_value = _words_to_int(
            np.asarray(data.value_words[min_idx], dtype=np.uint64),
            width=data.width,
        )
        total = 0
        for raw_idx in known_indices.tolist():
            idx = int(raw_idx)
            value = _words_to_int(
                np.asarray(data.value_words[idx], dtype=np.uint64),
                width=data.width,
            )
            total += value
            if value < min_value:
                min_value = value
                min_idx = idx
            if value > max_value:
                max_value = value
                max_idx = idx
        count = int(known_indices.size)
        with localcontext() as ctx:
            ctx.prec = max(28, total.bit_length() // 3 + 20)
            mean_dec = Decimal(total) / Decimal(count)
            mean_decimal_str = f"{mean_dec:.6f}"
        try:
            mean_value: float | None = total / float(count)
            if not np.isfinite(mean_value):
                mean_value = None
        except OverflowError:
            mean_value = None
        item.update({
            "min_hex": _hex_words(np.asarray(data.value_words[min_idx], dtype=np.uint64), width=data.width),
            "max_hex": _hex_words(np.asarray(data.value_words[max_idx], dtype=np.uint64), width=data.width),
            "mean": mean_value,
            "mean_decimal": mean_decimal_str,
        })
    else:
        item.update({"min_hex": None, "max_hex": None, "mean": None, "mean_decimal": None})
    return item


def _format_time(ps: int) -> str:
    if ps % 1_000_000_000 == 0:
        return f"{ps // 1_000_000_000}ms"
    if ps % 1_000_000 == 0:
        return f"{ps // 1_000_000}us"
    if ps % 1000 == 0:
        return f"{ps // 1000}ns"
    return f"{ps}ps"


def _format_time_ns(time: int, places: int = 3) -> str:
    sign, digits, _ = Decimal(time).as_tuple()
    text = format(Decimal((sign, digits, -places)), "f")
    if "." in text:
        text = text.rstrip("0").rstrip(".")
    return f"{text}ns"


def _parse_time_spec(text: Any, default: int) -> int:
    if text is None:
        return default
    raw = str(text).strip().lower()
    if not raw:
        return default
    units = {
        "ms": 1_000_000_000,
        "us": 1_000_000,
        "ns": 1000,
        "ps": 1,
    }
    for unit, scale in units.items():
        if raw.endswith(unit):
            return int(round(float(raw[:-len(unit)].strip()) * scale))
    return int(round(float(raw) * 1000))


def _time_axis(manifest: dict[str, Any]) -> tuple[int, int, int, int]:
    """Return native bounds, integer label units per tick and decimal places in ns."""
    fields = {"begin_tick", "end_tick", "tick_fs"}
    if fields.isdisjoint(manifest):
        # Keep the historical 1 ps interpretation of exports lacking tick metadata.
        begin = _parse_time_spec(manifest.get("begin"), 0)
        end = _parse_time_spec(manifest.get("end"), begin + 1000)
        return begin, end, 1, 3
    if not fields.issubset(manifest):
        raise ValueError("incomplete manifest time axis: expected begin_tick, end_tick and tick_fs")
    begin, end = manifest["begin_tick"], manifest["end_tick"]
    if type(begin) is not int or type(end) is not int or not 0 <= begin <= end < 1 << 64:
        raise ValueError("manifest tick bounds must be ordered uint64 integers")
    raw_scale = manifest["tick_fs"]
    if type(raw_scale) not in (int, float, str):
        raise ValueError("manifest tick_fs must be a positive finite number")
    try:
        tick_fs = Decimal(str(raw_scale))
    except InvalidOperation as exc:
        raise ValueError("invalid decimal manifest tick_fs") from exc
    if not tick_fs.is_finite() or tick_fs <= 0:
        raise ValueError("manifest tick_fs must be a positive finite number")
    # File units range from attoseconds to seconds, with a finite binary64 coefficient.
    # Bound exponent expansion for the new string representation by that physical range.
    if isinstance(raw_scale, str) and not -327 <= tick_fs.adjusted() <= 323:
        raise ValueError("manifest tick_fs exceeds the FSDB scale range")
    _, digits, power = tick_fs.as_tuple()
    exponent = int(power)
    length = len(digits)
    while digits[length - 1] == 0:
        length -= 1
        exponent += 1
    # Construct the integer directly from the digits, independent of decimal context precision.
    places = max(3, 6 - exponent)
    units_per_tick = int(Decimal((0, digits[:length], exponent + places - 6)))
    return begin, end, units_per_tick, places


def _text_width(draw: ImageDraw.ImageDraw, text: str, font: ImageFont.ImageFont) -> int:
    if hasattr(draw, "textlength"):
        return int(draw.textlength(text, font=font))
    return len(text) * 6


def _label_x(draw: ImageDraw.ImageDraw, text: str, x: int, width: int, font: ImageFont.ImageFont) -> int:
    text_width = _text_width(draw, text, font)
    return max(0, min(width - text_width, x - text_width // 2))


def _signal_label(entry: dict[str, Any]) -> str:
    return str(entry.get("signal", ""))[-48:]


def _plot_left(draw: ImageDraw.ImageDraw, signals: list[dict[str, Any]],
               font: ImageFont.ImageFont, label_x: int = 8, label_gap: int = 30) -> int:
    if not signals:
        return label_x + label_gap
    max_label_width = max(_text_width(draw, _signal_label(entry), font) for entry in signals)
    return label_x + max_label_width + label_gap


def _time_to_x(time_tick: np.ndarray, begin: int, end: int, left: int, plot_width: int) -> np.ndarray:
    if end <= begin:
        return np.full(time_tick.shape, left, dtype=np.int64)
    # Subtract in native ticks before converting the relative distance to pixels.
    if 0 <= begin < 1 << 64:
        origin = np.uint64(begin)
        offsets = np.maximum(time_tick, origin) - origin
    else:
        # Older manifests can supply physical bounds outside the uint64 domain.
        offsets = time_tick.astype(np.float64) - float(begin)
    scaled = offsets.astype(np.float64) / float(end - begin)
    x = left + np.clip(np.rint(scaled * (plot_width - 1)), 0, plot_width - 1).astype(np.int64)
    return x


def _draw_signal(draw: ImageDraw.ImageDraw, data: SignalData, begin: int, end: int,
                 left: int, top: int, plot_width: int, track_height: int) -> None:
    mid = top + track_height // 2
    high = top + 5
    low = top + track_height - 6
    draw.line((left, mid, left + plot_width - 1, mid), fill=(220, 224, 230), width=1)
    if data.row_count == 0:
        return
    ticks = np.asarray(data.time_tick)
    xs = _time_to_x(ticks, begin, end, left, plot_width)
    ys, known = _value_y_positions(data, high, low, mid)
    for i in range(data.row_count):
        if int(ticks[i]) > end:
            break
        if i + 1 < data.row_count and int(ticks[i + 1]) <= begin:
            continue
        x0 = int(xs[i])
        has_next_in_window = i + 1 < data.row_count and int(ticks[i + 1]) <= end
        x1 = int(xs[i + 1]) if has_next_in_window else left + plot_width - 1
        if x1 < x0:
            x1 = x0
        color = (32, 98, 180) if bool(known[i]) else (170, 70, 170)
        draw.line((x0, int(ys[i]), x1, int(ys[i])), fill=color, width=2)
        if has_next_in_window and xs[i + 1] != xs[i]:
            draw.line((int(xs[i + 1]), int(ys[i]), int(xs[i + 1]), int(ys[i + 1])), fill=color, width=1)


def render_waveform(manifest_path: str | Path, output: str | Path,
                    width: int = 4096, height_per_signal: int = 24,
                    cursor_count: int = 32, stats_file: str | Path | None = None,
                    quality: int = 95) -> dict[str, Any]:
    manifest = load_manifest(manifest_path)
    signals = manifest.get("signals") or []
    output_path = Path(output)
    stats_path = Path(stats_file) if stats_file else output_path.with_suffix(output_path.suffix + ".stats.json")
    begin, end, label_units_per_tick, places = _time_axis(manifest)
    label_begin = begin * label_units_per_tick
    label_end = end * label_units_per_tick
    right = 24
    top = 48
    bottom = 32
    height = top + bottom + max(1, len(signals)) * height_per_signal
    image = Image.new("RGB", (width, height), (255, 255, 255))
    draw = ImageDraw.Draw(image)
    font = ImageFont.load_default()
    left = _plot_left(draw, signals, font)
    plot_width = max(1, width - left - right)

    for index, _entry in enumerate(signals):
        y = top + index * height_per_signal
        fill = (255, 255, 255) if index % 2 == 0 else (232, 234, 237)
        draw.rectangle((0, y, width, y + height_per_signal - 1), fill=fill)

    title = f"{manifest.get('list', 'list')}  {_format_time_ns(label_begin, places)} -> {_format_time_ns(label_end, places)}"
    draw.text((8, 8), title, fill=(20, 24, 31), font=font)
    if cursor_count < 2:
        cursor_count = 2
    for idx in range(cursor_count):
        ratio = idx / float(cursor_count - 1)
        x = left + int(round(ratio * (plot_width - 1)))
        t = label_begin + round(Fraction(idx * (label_end - label_begin), cursor_count - 1))
        draw.line((x, top - 12, x, height - bottom + 4), fill=(230, 200, 120), width=1)
        label = _format_time_ns(t, places)
        draw.text((_label_x(draw, label, x, width, font), height - bottom + 8), label, fill=(100, 80, 30), font=font)

    stats: dict[str, Any] = {
        "manifest_file": str(Path(manifest_path)),
        "image_file": str(output_path),
        "width": width,
        "height": height,
        "cursor_count": cursor_count,
        "time_direction": "left_to_right",
        "signals": [],
    }
    total_rows = 0
    for index, entry in enumerate(signals):
        data = load_signal(manifest, index)
        y = top + index * height_per_signal
        draw.text((8, y + 5), _signal_label(entry), fill=(20, 24, 31), font=font)
        _draw_signal(draw, data, begin, end, left, y, plot_width, height_per_signal)
        item = _stats_for(data)
        stats["signals"].append(item)
        total_rows += data.row_count

    output_path.parent.mkdir(parents=True, exist_ok=True)
    image.save(output_path, format="JPEG", quality=quality, subsampling=0)
    stats_path.parent.mkdir(parents=True, exist_ok=True)
    with stats_path.open("w", encoding="utf-8") as f:
        json.dump(stats, f, indent=2, sort_keys=True)
        f.write("\n")
    return {
        "ok": True,
        "image_file": str(output_path),
        "stats_file": str(stats_path),
        "width": width,
        "height": height,
        "signal_count": len(signals),
        "row_count": total_rows,
        "cursor_count": cursor_count,
        "time_direction": "left_to_right",
    }
