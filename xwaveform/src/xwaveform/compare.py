"""Compare two already sampled UTF-8 TSV streams in acquisition order."""

from __future__ import annotations

import json
import re
from contextlib import ExitStack
from dataclasses import dataclass
from pathlib import Path
from typing import BinaryIO

EXIT_CODES = {"match": 0, "mismatch": 1, "error": 2, "insufficient": 3}
SIDES = ("expected", "actual")
FORMATS = {"bin", "hex", "dec", "sv"}
BOOL_VALUES = {"true": True, "false": False, "1": True, "0": False}
SV = re.compile(r"([0-9]+)'([bhd])(.+)", re.IGNORECASE | re.ASCII)
DIGITS = {
    base: re.compile(pattern, re.IGNORECASE | re.ASCII)
    for base, pattern in (("bin", r"[01xz]+"), ("hex", r"[0-9a-fxz]+"), ("dec", r"[0-9]+|[xz]"))
}


def properties(obj, required, optional=()):
    if not isinstance(obj, dict):
        raise TypeError("expected a JSON object")
    missing = set(required) - obj.keys()
    extra = obj.keys() - set(required) - set(optional)
    if missing or extra:
        raise ValueError(
            f"missing properties {sorted(missing)}, unexpected properties {sorted(extra)}"
        )


def label(value, name):
    if not isinstance(value, str) or not value.strip():
        raise ValueError(f"{name} must be a nonempty string")
    return value


def positive(value, name):
    if type(value) is not int or value <= 0:
        raise ValueError(f"{name} must be a positive integer")
    return value


def unique_properties(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError(f"duplicate JSON property {key!r}")
        obj[key] = value
    return obj


def based_bits(digits: str, base: int, width: int) -> tuple[int, int]:
    value = int(digits.replace("x", "0").replace("z", "0"), base)
    if "x" not in digits and "z" not in digits:
        return value, 0
    step, ones = (4, "f") if base == 16 else (1, "1")
    unknown = int("".join(ones if c in "xz" else "0" for c in digits), base)
    if unknown.bit_length() > ((width + step - 1) // step) * step:
        raise ValueError(f"unknown digits exceed {width} bits")
    # The high partial hex digit may contain fewer than four signal bits.
    limit = (1 << width) - 1
    if digits[0] in "xz" and len(digits) * step < width:
        unknown |= limit ^ ((1 << (len(digits) * step)) - 1)
    return value, unknown & limit


def logic(token: str, encoding: str, width: int) -> tuple[int, int]:
    """Return known-one bits and unknown bits, checking width before narrowing."""
    if encoding == "sv":
        match = SV.fullmatch(token)
        if not match or int(match[1]) != width:
            raise ValueError(f"expected a sized {width}-bit b/h/d literal")
        encoding = {"b": "bin", "h": "hex", "d": "dec"}[match[2].lower()]
        token = match[3]
    digits = token.lower().replace("_", "").replace("?", "z")
    if not DIGITS[encoding].fullmatch(digits):
        raise ValueError(f"invalid {encoding} digits")
    if encoding == "dec":
        if digits in ("x", "z"):
            return 0, (1 << width) - 1
        # Chunk very wide decimal vectors so conversion is independent of the
        # interpreter's process-wide integer-to-decimal string length limit.
        value = int(digits[:500], 10)
        for start in range(500, len(digits), 500):
            chunk = digits[start : start + 500]
            value = value * 10 ** len(chunk) + int(chunk, 10)
        unknown = 0
    else:
        value, unknown = based_bits(digits, 16 if encoding == "hex" else 2, width)
    if value.bit_length() > width:
        raise ValueError(f"value exceeds {width} bits")
    return value, unknown


def known_mask(token, encoding, width):
    value, unknown = logic(token, encoding, width)
    if unknown:
        raise ValueError("mask must contain only known bits")
    return value


@dataclass(frozen=True)
class Field:
    name: str
    kind: str
    columns: dict[str, str]
    formats: dict[str, str]
    width: int
    mask: int
    mask_column: str | None

    @classmethod
    def from_spec(cls, obj):
        properties(obj, ("name", "type", *SIDES), ("width", "mask", "mask_column"))
        name = label(obj["name"], "field name")
        kind = obj["type"]
        if kind not in ("text", "bool", "logic"):
            raise ValueError(f"unknown field type for {name!r}")
        width = mask = 0
        mask_column = None
        if kind == "logic":
            width = positive(obj.get("width"), "width")
            if "mask" in obj and "mask_column" in obj:
                raise ValueError("mask and mask_column are mutually exclusive")
            mask = (
                known_mask(label(obj["mask"], "mask"), "sv", width)
                if "mask" in obj
                else (1 << width) - 1
            )
            if "mask_column" in obj:
                mask_column = label(obj["mask_column"], "mask_column")
        elif obj.keys() & {"mask", "mask_column", "width"}:
            raise ValueError(f"only logic fields accept width/mask/mask_column: {name!r}")
        columns, formats = {}, {}
        for side in SIDES:
            mapping = obj[side]
            properties(mapping, ("column", "format") if kind == "logic" else ("column",))
            columns[side] = label(mapping["column"], "column")
            if kind == "logic":
                encoding = label(mapping["format"], "format")
                if encoding not in FORMATS:
                    raise ValueError(f"unknown format {encoding!r}")
                formats[side] = encoding
        return cls(name, kind, columns, formats, width, mask, mask_column)

    def parse(self, side, token):
        if token == "":
            return None
        if self.kind == "logic":
            return logic(token, self.formats[side], self.width)
        if self.kind == "bool":
            if token not in BOOL_VALUES:
                raise ValueError("expected true/false/1/0")
            return BOOL_VALUES[token]
        return token


def load_spec(path):
    with path.open(encoding="utf-8") as stream:
        spec = json.load(stream, object_pairs_hook=unique_properties)
    properties(spec, ("version", *SIDES, "fields", "window"))
    if type(spec["version"]) is not int or spec["version"] != 1:
        raise ValueError("expected version 1")
    for side in SIDES:
        src = spec[side]
        properties(src, ("path", "source", "sampling"), ("coords", "key"))
        for key in ("path", "source", "sampling"):
            label(src[key], key)
        src["path"] = str(path.absolute().parent / src["path"])
        coords = src.get("coords", {})
        if not isinstance(coords, dict):
            raise TypeError("coords must map coordinate names to columns")
        for coord, column in coords.items():
            label(coord, "coordinate name")
            label(column, "coordinate column")
        if "key" in src:
            label(src["key"], "key")
    if ("key" in spec["expected"]) != ("key" in spec["actual"]):
        raise ValueError("key must be mapped on both sides")
    if not isinstance(spec["fields"], list) or not spec["fields"]:
        raise ValueError("fields must be a nonempty array")
    fields = [Field.from_spec(obj) for obj in spec["fields"]]
    if len({field.name for field in fields}) != len(fields):
        raise ValueError("duplicate field name")
    window = spec["window"]
    properties(window, ("mode",), ("count",))
    if window["mode"] not in ("full", "prefix"):
        raise ValueError("window.mode must be prefix or full")
    if "count" in window or window["mode"] == "prefix":
        positive(window.get("count"), "window.count")
    return spec, fields


@dataclass
class Sample:
    evidence: dict
    values: dict
    masks: dict


class Table:
    def __init__(self, stream: BinaryIO, side, src, fields):
        self.stream = stream
        self.side = side
        self.path = src["path"]
        self.line = 0
        self.fields = fields
        header = self.cells()
        if not header or any(not col.strip() for col in header) or len(set(header)) != len(header):
            raise self.error("expected a header of unique nonempty column names")
        self.columns = {col: i for i, col in enumerate(header)}
        self.key = src.get("key")
        self.coords = src.get("coords", {})
        required = {field.columns[side] for field in fields} | set(self.coords.values())
        if self.key:
            required.add(self.key)
        if side == "expected":
            required.update(field.mask_column for field in fields if field.mask_column)
        if missing := required - self.columns.keys():
            raise self.error(f"missing columns {sorted(missing)}")

    def error(self, detail):
        return ValueError(f"{self.side} {self.path}:{self.line}: {detail}")

    def cells(self):
        data = self.stream.readline()
        if not data:
            return None
        self.line += 1
        try:
            ending = b"\r\n" if data.endswith(b"\r\n") else b"\n"
            return data.removesuffix(ending).decode("utf-8").split("\t")
        except UnicodeDecodeError as err:
            raise self.error("invalid UTF-8") from err

    def read(self):
        cells = self.cells()
        if cells is None:
            return None
        if len(cells) != len(self.columns):
            raise self.error(f"expected {len(self.columns)} cells, got {len(cells)}")
        row = {
            "table_line": self.line,
            "key": cells[self.columns[self.key]] if self.key else None,
            "coords": {k: cells[self.columns[c]] for k, c in self.coords.items()},
            "raw": {},
        }
        values, masks = {}, {}
        for field in self.fields:
            column = field.columns[self.side]
            token = cells[self.columns[column]]
            row["raw"][field.name] = token
            try:
                values[field.name] = field.parse(self.side, token)
                if self.side == "expected" and field.mask_column:
                    column = field.mask_column
                    token = cells[self.columns[column]]
                    row.setdefault("mask_raw", {})[field.name] = token
                    masks[field.name] = known_mask(token, "hex", field.width) if token else None
            except ValueError as err:
                raise self.error(f"column {column!r}, token {token!r}: {err}") from err
        return Sample(row, values, masks)


def field_difference(field, left, right, mask):
    if mask == 0 and field.kind == "logic":
        return None, None
    if left is None or right is None or mask is None:
        return "missing", None
    if field.kind != "logic":
        return ("value" if left != right else None), None
    unknown = mask & (left[1] | right[1])
    difference = mask & ~unknown & (left[0] ^ right[0])
    if difference:
        return "value", f"0x{difference:0{(field.width + 3) // 4}x}"
    return ("unknown" if unknown else None), None


def decide(left, right, fields, keyed):
    if keyed:
        lhs, rhs = left.evidence["key"], right.evidence["key"]
        if not lhs or not rhs:
            return "insufficient", "missing_key", None, None
        if lhs != rhs:
            return "mismatch", "key", None, None
    pending = None
    for field in fields:
        mask = left.masks.get(field.name, field.mask)
        kind, bits = field_difference(
            field, left.values[field.name], right.values[field.name], mask
        )
        if kind == "value":
            return "mismatch", kind, field.name, bits
        if kind and not pending:
            pending = ("insufficient", kind, field.name, None)
    return pending


def pair(ordinal, left, right):
    return {
        "ordinal": ordinal,
        "expected": left.evidence if left else None,
        "actual": right.evidence if right else None,
    }


def new_result():
    return {
        "version": 1,
        "status": "error",
        "reason": "invalid_input",
        "window": None,
        "sources": None,
        "matched_prefix": 0,
        "last_match": None,
        "first_event": None,
        "context": {"before": [], "after": []},
    }


def run_tables(result, expected, actual, fields):
    window = result["window"]
    count = window.get("count")
    prefix = window["mode"] == "prefix"
    before = result["context"]["before"]
    while True:
        ordinal = result["matched_prefix"] + 1
        if prefix and ordinal > count:
            result.update(status="match", reason="complete")
            break
        left, right = expected.read(), actual.read()
        here = pair(ordinal, left, right)
        past_end = count is not None and ordinal > count
        if left is None and right is None:
            if ordinal == 1:
                decision = ("insufficient", "empty", None, None)
            elif count is not None and ordinal <= count:
                decision = ("insufficient", "short", None, None)
            else:
                result.update(status="match", reason="complete")
                break
        elif past_end or left is None or right is None:
            decision = (
                ("insufficient", "short", None, None)
                if prefix
                else ("mismatch", "length", None, None)
            )
        else:
            decision = decide(left, right, fields, expected.key is not None)
        if not decision:
            result.update(matched_prefix=ordinal, last_match=here)
            before.append(here)
            del before[:-2]
            continue
        status, kind, field, bits = decision
        event = dict(here, kind=kind, field=field)
        if bits is not None:
            event["difference_mask"] = bits
        result.update(status=status, reason=kind, first_event=event)
        for following in range(ordinal + 1, ordinal + 3):
            if count is not None and following > count:
                break
            try:
                left, right = expected.read(), actual.read()
            except (ValueError, OSError) as err:
                result["context"]["read_error"] = str(err)
                break
            if left is None and right is None:
                break
            result["context"]["after"].append(pair(following, left, right))
        break


def compare(path: Path) -> dict:
    result = new_result()
    try:
        try:
            spec, fields = load_spec(path)
        except (TypeError, ValueError) as err:
            raise ValueError(f"spec {path}: {err}") from err
        result.update(window=spec["window"], sources={side: spec[side] for side in SIDES})
        with ExitStack() as stack:
            tables = {}
            for side in SIDES:
                src = spec[side]
                stream = stack.enter_context(Path(src["path"]).open("rb"))
                tables[side] = Table(stream, side, src, fields)
            run_tables(result, tables["expected"], tables["actual"], fields)
    except (OSError, ValueError, OverflowError, RecursionError) as err:
        result.update(status="error", reason="invalid_input", message=str(err))
    return result
