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


def test_immediate_assertion_skipped_and_inline_concurrent_preserves_clock_disable():
    source = """
always_comb begin
  assert (x == 1);
end
a_inline: assert property (@(posedge clk) disable iff (!rst_n) req |-> ack);
property p_after;
  @(posedge clk) a |-> b;
endproperty
"""
    surfaces = _parse(source)
    assert [s.name for s in surfaces] == ["__inline_a_inline", "p_after"]
    inline = surfaces[0]
    assert inline.clock.edge == "posedge"
    assert inline.clock.signal == "clk"
    assert inline.disable_expr == "! rst_n"
    assert inline.implication == "|->"


def test_list_and_scan_handle_formal_property_param_and_inline_assertions():
    source = """
property p_formal(property sub_p, logic sig);
  @(posedge clk) sig |-> sub_p;
endproperty
assert (immediate_ok == 1);
a_inline: assert property (@(posedge clk) a |-> b);
"""
    diag = DiagnosticBag()
    parser = PropertyParser(Scanner(source, file="<test>"), diag)
    listed = parser.list_properties()
    props = [item for item in listed if item["type"] == "property"]
    asserts = [item for item in listed if item["type"] == "assert"]
    assert [p["name"] for p in props] == ["p_formal"]
    assert asserts == [{"type": "assert", "name": "__inline_a_inline", "label": "a_inline"}]

    stats = PropertyParser(Scanner(source, file="<test>"), diag).scan_statistics()
    assert stats["property_blocks"] == 1
    assert stats["inline_assertions"] == 1


def test_multi_local_var_declarations_with_initializers():
    source = """
property p_vars;
  logic [7:0] a = 8'h0, b = data;
  int c, d = 1;
  @(posedge clk) req |-> ack;
endproperty
"""
    surfaces = _parse(source)
    assert [(v.name, v.var_type) for v in surfaces[0].local_vars] == [
        ("a", "logic [ 7 : 0 ]"),
        ("b", "logic [ 7 : 0 ]"),
        ("c", "int"),
        ("d", "int"),
    ]


def test_repeat_shorthands_and_invalid_delay_diagnostics():
    from xsva.parser.sequence_parser import SequenceParser

    diag = DiagnosticBag()
    nodes = SequenceParser(Scanner("b[*] ##1 c[+]"), diag).parse_sequence()
    assert not diag.errors()
    assert nodes[0].repeat_kind == "consecutive"
    assert (nodes[0].repeat_min, nodes[0].repeat_unbounded) == (0, True)
    assert nodes[2].repeat_kind == "consecutive"
    assert (nodes[2].repeat_min, nodes[2].repeat_unbounded) == (1, True)

    bad_diag = DiagnosticBag()
    SequenceParser(Scanner("a ##[5:2] b[*4:1]"), bad_diag).parse_sequence()
    assert len(bad_diag.errors()) >= 2
