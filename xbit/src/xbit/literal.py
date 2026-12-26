from __future__ import annotations

import re

from .bitvector import BitVector
from .errors import ParseError, ValueError2State

_BASED_RE = re.compile(
    r"^(?P<neg>-)?(?P<size>\d+)?'(?P<signed>[sS])?(?P<base>[bBoOdDhH])(?P<digits>[+-]?[0-9a-fA-F_xXzZ?]+)$"
)
_UNSIZED_FILL_RE = re.compile(r"^'(?P<bit>[01xXzZ])$")
_DEC_RE = re.compile(r"^[+-]?\d[\d_]*$")
_VALID_DIGITS = {
    "b": set("01"),
    "o": set("01234567"),
    "d": set("0123456789"),
    "h": set("0123456789abcdef"),
}


def _digits_width(base: str, digits: str) -> int:
    clean = digits.replace("_", "").lstrip("+-")
    if not clean:
        raise ParseError("based literal has no digits", literal=digits)
    if base == "b":
        return len(clean)
    if base == "o":
        return len(clean) * 3
    if base == "h":
        return len(clean) * 4
    if any(ch in clean.lower() for ch in "xz?"):
        return 32
    try:
        int_val = int(clean, 10)
    except ValueError as exc:
        raise ParseError("invalid decimal literal digits", literal=digits) from exc
    return max(32, int_val.bit_length() or 1)


def _parse_based_digits(base: str, digits: str, width: int, state: str) -> tuple[int, int, int, bool]:
    clean = digits.replace("_", "")
    negative = clean.startswith("-")
    if clean[:1] in "+-":
        clean = clean[1:]
    if not clean:
        raise ParseError("based literal has no digits", literal=digits)
    lower = clean.lower()
    if any(ch in lower for ch in "xz?"):
        if state != "4state":
            raise ValueError2State("literal contains x/z/? bits; pass --state 4 to preserve them", literal=digits)
        if base == "d":
            # IEEE 1800-2017 5.7.1: decimal literals may contain a single x, z, or ?
            # filling the entire vector; mixing digits with x/z is illegal.
            if lower not in {"x", "z", "?"}:
                raise ParseError("decimal literal cannot mix digits with x/z/?", literal=digits)
            mask = (1 << width) - 1
            if lower == "x":
                return 0, mask, 0, negative
            return 0, 0, mask, negative
        value = 0
        x_mask = 0
        z_mask = 0
        bit = 0
        per_digit = {"b": 1, "o": 3, "h": 4}[base]
        radix = {"b": 2, "o": 8, "h": 16}[base]
        allowed = _VALID_DIGITS[base]
        for ch in reversed(lower):
            # A `?` in a numeric literal is the same as `z`, not `x`; only casez/`==?` treat z as a
            # don't-care. (Dave Rich, sv-bc, 2014-07-02; IEEE 1800-2017 5.7.1.)
            if ch == "?":
                ch = "z"
            if ch == "x":
                x_mask |= ((1 << per_digit) - 1) << bit
            elif ch == "z":
                z_mask |= ((1 << per_digit) - 1) << bit
            elif ch in allowed:
                value |= int(ch, radix) << bit
            else:
                raise ParseError("invalid digit for literal base", literal=digits)
            bit += per_digit
        # IEEE 1800-2017 5.7.1: left-extend MSB x or z/? across remaining upper bits.
        if bit < width:
            msb_ch = "z" if lower[0] == "?" else lower[0]
            high = ((1 << (width - bit)) - 1) << bit
            if msb_ch == "x":
                x_mask |= high
            elif msb_ch == "z":
                z_mask |= high
        mask = (1 << width) - 1
        return value & mask, x_mask & mask, z_mask & mask, negative
    allowed = _VALID_DIGITS[base]
    if any(ch not in allowed for ch in lower):
        raise ParseError("invalid digit for literal base", literal=digits)
    radix = {"b": 2, "o": 8, "d": 10, "h": 16}[base]
    value = int(lower, radix)
    if negative:
        value = -value
    return value, 0, 0, negative


def parse_value(text: str | int | bool | BitVector, *, state: str = "2state", default_signed: bool = False) -> BitVector:
    if isinstance(text, BitVector):
        return text
    if isinstance(text, bool):
        return BitVector.bool(text)
    if isinstance(text, int):
        return BitVector.from_int(text, signed=default_signed)
    raw = str(text).strip()
    if not raw:
        raise ParseError("empty value")
    fill = _UNSIZED_FILL_RE.match(raw)
    if fill:
        bit = fill.group("bit").lower()
        if bit in {"x", "z"}:
            if state != "4state":
                raise ValueError2State("literal contains x/z/? bits; pass --state 4 to preserve them", literal=raw)
            return BitVector(
                1,
                0,
                signed=default_signed,
                state="4state",
                x_mask=1 if bit == "x" else 0,
                z_mask=1 if bit == "z" else 0,
            )
        return BitVector(1, 1 if bit == "1" else 0, signed=default_signed, state=state)
    based = _BASED_RE.match(raw)
    if based:
        base = based.group("base").lower()
        digits = based.group("digits")
        size_text = based.group("size")
        width = int(size_text) if size_text else _digits_width(base, digits)
        signed = bool(based.group("signed")) or default_signed
        value, x_mask, z_mask, digit_negative = _parse_based_digits(base, digits, width, state)
        if based.group("neg"):
            value = -value
            signed = True
        if digit_negative:
            signed = True
        return BitVector(width, value, signed=signed, state=state, x_mask=x_mask, z_mask=z_mask)
    if _DEC_RE.match(raw):
        value = int(raw.replace("_", ""), 10)
        # An unsized decimal integer literal is signed in SystemVerilog.
        signed = True
        return BitVector.from_int(value, signed=signed)
    raise ParseError("unsupported value literal", literal=raw)
