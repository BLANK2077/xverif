from __future__ import annotations

from xsva.ir.diagnostics import DiagnosticBag
from xsva.parser.property_parser import PropertyParser
from xsva.parser.scanner import Scanner


def _parse(source: str):
    diag = DiagnosticBag()
    return PropertyParser(Scanner(source, file="<test>"), diag).parse_file()


def test_unterminated_disable_iff_stops_at_eof():
    surfaces = _parse("property p; disable iff (req |-> ack")
    assert len(surfaces) == 1
    assert surfaces[0].name == "p"
    assert surfaces[0].disable_expr == "req |-> ack"
    assert not hasattr(surfaces[0].clock, "disable_expr")


def test_unterminated_property_formals_stop_at_eof():
    surfaces = _parse("property p (sig")
    assert len(surfaces) == 1
    assert surfaces[0].name == "p"
