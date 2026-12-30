#include "core/value/logic_value.h"

#include <cassert>

using namespace xdebug_core;

using Json = nlohmann::ordered_json;

int main() {
    LogicValue fsdb_hex = logic_value_from_fsdb_raw("22", 'h');
    assert(fsdb_hex.valid);
    assert(fsdb_hex.known);
    assert(logic_value_compact_string(fsdb_hex) == "'h22");

    LogicValue fsdb_sized = logic_value_from_fsdb_raw("22", 'h', 8);
    assert(fsdb_sized.valid);
    assert(fsdb_sized.known);
    assert(fsdb_sized.width == 8);
    assert(logic_value_compact_string(fsdb_sized) == "8'h22");
    assert(logic_value_json(fsdb_sized) == "8'h22");
    assert(logic_value_json(fsdb_sized, ValueRenderFormat::Dec) == "8'd34");
    assert(logic_value_json(fsdb_sized, ValueRenderFormat::Bin) == "8'b00100010");
    {
        ScopedValueRenderFormat scoped(ValueRenderFormat::Dec);
        assert(current_value_render_format() == ValueRenderFormat::Dec);
        assert(logic_value_json(fsdb_sized) == "8'd34");
        assert(render_logic_value(fsdb_sized) == "8'd34");
    }
    assert(current_value_render_format() == ValueRenderFormat::Hex);
    assert(render_logic_value(fsdb_sized) == "8'h22");

    LogicValue unsized_binary = logic_value_from_fsdb_raw("00100010", 'b');
    assert(!unsized_binary.width_reliable);
    assert(render_logic_value(unsized_binary) == "'h22");

    LogicValue unknown = logic_value_from_fsdb_raw("xz", 'h', 8);
    assert(unknown.valid);
    assert(!unknown.known);
    assert(unknown.has_x);
    assert(unknown.has_z);
    assert(logic_value_compact_string(unknown) == "8'hxz");
    Json unknown_dec = logic_value_json(unknown, ValueRenderFormat::Dec);
    assert(unknown_dec["value"] == "8'bxxxxzzzz");
    assert(unknown_dec["requested_value_format"] == "dec");
    assert(unknown_dec["effective_value_format"] == "bin");

    const std::string known_aggregate_text =
        "'b{01011010,0011,0010,1010010101011010}";
    LogicValue known_aggregate = logic_value_from_fsdb_raw(
        known_aggregate_text, 'h', 32);
    assert(known_aggregate.valid);
    assert(known_aggregate.known);
    assert(!known_aggregate.has_x);
    assert(!known_aggregate.has_z);
    assert(known_aggregate.bits.empty());
    assert(!known_aggregate.width_reliable);
    assert(known_aggregate.width == 0);
    assert(logic_value_compact_string(known_aggregate) ==
           known_aggregate_text);
    assert(logic_value_compare_key(known_aggregate).empty());
    assert(logic_value_json(known_aggregate)["value"] ==
           known_aggregate_text);
    for (ValueRenderFormat format : {
             ValueRenderFormat::Hex,
             ValueRenderFormat::Bin,
             ValueRenderFormat::Dec}) {
        Json rendered = logic_value_json(known_aggregate, format);
        assert(rendered["value"] == known_aggregate_text);
        assert(rendered["known"] == true);
        assert(!rendered.contains("width"));
        assert(!rendered.contains("bits"));
        assert(!rendered.contains("has_x"));
        assert(!rendered.contains("has_z"));
        assert(render_logic_value(known_aggregate, format) ==
               known_aggregate_text);
    }

    const std::string x_aggregate_text = "'b{010x,0011}";
    LogicValue x_aggregate = logic_value_from_fsdb_raw(
        x_aggregate_text, 'b');
    assert(x_aggregate.valid);
    assert(!x_aggregate.known);
    assert(x_aggregate.has_x);
    assert(!x_aggregate.has_z);
    assert(x_aggregate.bits.empty());
    assert(logic_value_json(x_aggregate)["value"] == x_aggregate_text);
    Json x_aggregate_dec = logic_value_json(
        x_aggregate, ValueRenderFormat::Dec);
    assert(x_aggregate_dec["value"] == x_aggregate_text);
    assert(x_aggregate_dec["known"] == false);
    assert(x_aggregate_dec["has_x"] == true);
    assert(x_aggregate_dec["has_z"] == false);
    assert(!x_aggregate_dec.contains("requested_value_format"));
    assert(!x_aggregate_dec.contains("effective_value_format"));
    for (ValueRenderFormat format : {
             ValueRenderFormat::Hex,
             ValueRenderFormat::Bin,
             ValueRenderFormat::Dec}) {
        assert(logic_value_json(x_aggregate, format)["value"] ==
               x_aggregate_text);
        assert(render_logic_value(x_aggregate, format) ==
               x_aggregate_text);
    }

    const std::string z_aggregate_text = "'b{0101,00z1}";
    LogicValue z_aggregate = logic_value_from_fsdb_raw(
        z_aggregate_text, 'h');
    assert(z_aggregate.valid);
    assert(!z_aggregate.known);
    assert(!z_aggregate.has_x);
    assert(z_aggregate.has_z);
    assert(z_aggregate.bits.empty());
    assert(logic_value_json(z_aggregate)["value"] == z_aggregate_text);
    Json z_aggregate_hex = logic_value_json(
        z_aggregate, ValueRenderFormat::Hex);
    assert(z_aggregate_hex["value"] == z_aggregate_text);
    assert(z_aggregate_hex["known"] == false);
    assert(z_aggregate_hex["has_x"] == false);
    assert(z_aggregate_hex["has_z"] == true);
    for (ValueRenderFormat format : {
             ValueRenderFormat::Hex,
             ValueRenderFormat::Bin,
             ValueRenderFormat::Dec}) {
        assert(logic_value_json(z_aggregate, format)["value"] ==
               z_aggregate_text);
        assert(render_logic_value(z_aggregate, format) ==
               z_aggregate_text);
    }

    LogicValue invalid_aggregate = logic_value_from_fsdb_raw(
        "'b{0101,bad}", 'b');
    assert(!invalid_aggregate.valid);
    assert(!invalid_aggregate.known);

    Json nested = {{"stable", unknown_dec},
                   {"changes", Json::array({{{"value", logic_value_json(fsdb_sized)}}})},
                   {"x_mask", "8'b10011001"},
                   {"time", "10ns"}};
    apply_value_render_format(nested, ValueRenderFormat::Dec);
    assert(nested["stable"]["value"] == "8'bxxxxzzzz");
    assert(nested["changes"][0]["value"] == "8'd34");
    assert(nested["x_mask"] == "8'b10011001");
    assert(nested["time"] == "10ns");
    apply_value_width_summary(nested);
    assert(!nested.contains("summary") ||
           (!nested["summary"].contains("value_width_complete") &&
            !nested["summary"].contains("width_diagnostics")));

    Json incomplete = {
        {"signal", "top.u.data"},
        {"value", logic_value_json(fsdb_hex)}
    };
    apply_value_width_summary(incomplete);
    assert(incomplete["summary"]["value_width_complete"] == false);
    assert(incomplete["summary"]["width_diagnostics"].size() == 1);
    assert(incomplete["summary"]["width_diagnostics"][0]["signal"] ==
           "top.u.data");
    assert(incomplete["summary"]["width_diagnostics"][0]["reason"] ==
           "npi_range_size_unavailable");

    Json stream_incomplete = {
        {"summary", {{"stream", "pipe0"}}},
        {"transfers", Json::array({{{"data", "'h22"}}})}
    };
    apply_value_width_summary(stream_incomplete);
    assert(stream_incomplete["summary"]["value_width_complete"] == false);
    assert(stream_incomplete["summary"]["width_diagnostics"][0]["reason"] ==
           "derived_width_unavailable");

    Json conflicting = {
        {"summary",
         {{"width_diagnostics",
           Json::array({{{"signal", nullptr},
                         {"role", "filter.addresses[0]"},
                         {"reason", "conflicting_signal_widths"}}})}}},
        {"filter", {{"addresses", Json::array({"'h22"})}}}
    };
    apply_value_width_summary(conflicting);
    assert(conflicting["summary"]["width_diagnostics"].size() == 1);
    assert(conflicting["summary"]["width_diagnostics"][0]["reason"] ==
           "conflicting_signal_widths");

    LogicValue user_sv = parse_user_logic_literal("8'h22");
    assert(user_sv.valid);
    assert(user_sv.known);
    assert(logic_value_compact_string(user_sv) == "8'h22");
    assert(logic_value_compare_key(user_sv) == "22");

    LogicValue user_bin = parse_user_logic_literal("'b1010");
    assert(user_bin.valid);
    assert(user_bin.width == 4);
    assert(logic_value_compact_string(user_bin) == "4'ha");

    LogicValue user_dec = parse_user_logic_literal("34");
    assert(user_dec.valid);
    assert(logic_value_compact_string(user_dec) == "'h22");

    LogicValue wide_dec = parse_user_logic_literal(
        "128'd340282366920938463463374607431768211455");
    assert(wide_dec.valid);
    assert(wide_dec.bits.size() == 128);
    assert(wide_dec.bits.find('0') == std::string::npos);

    LogicValue c_hex = parse_user_logic_literal("0x22");
    assert(!c_hex.valid);
    assert(c_hex.error.find("0x prefix is not accepted") != std::string::npos);

    // A rejected literal has no bit pattern.  It must not be reported as real
    // X/Z data: the object carries valid=false plus the diagnostic, while
    // has_x/has_z stay false.  value remains non-empty so the published
    // schema still accepts the object.
    {
        const LogicValue empty = logic_value_from_fsdb_raw("", 'b');
        assert(!empty.valid);
        const Json empty_json = logic_value_json(empty);
        assert(!empty_json["value"].get<std::string>().empty());
        assert(empty_json["known"] == false);
        assert(empty_json["has_x"] == false);
        assert(empty_json["has_z"] == false);
        assert(empty_json["valid"] == false);
        assert(!empty_json["error"].get<std::string>().empty());
        assert(empty_json.size() == 6);

        const Json empty_dec = logic_value_json(empty, ValueRenderFormat::Dec);
        assert(!empty_dec["value"].get<std::string>().empty());
        assert(!empty_dec.contains("requested_value_format"));
        assert(!empty_dec.contains("effective_value_format"));
        assert(!empty_dec.contains("value_format_reason"));

        const LogicValue malformed = logic_value_from_fsdb_raw("4'bg", 'b');
        assert(!malformed.valid);
        const Json malformed_json = logic_value_json(malformed);
        assert(malformed_json["value"] == "4'bg");
        assert(malformed_json["known"] == false);
        assert(malformed_json["has_x"] == false);
        assert(malformed_json["has_z"] == false);
        assert(malformed_json["valid"] == false);
        assert(!malformed_json["error"].get<std::string>().empty());

        // The NOT_FOUND sentinel that read_sig_vec_value_at_with_status writes
        // into its value vector must not escape as a value object either.
        const LogicValue sentinel = logic_value_from_fsdb_raw("NOT_FOUND", 'b');
        assert(!sentinel.valid);
        const Json sentinel_json = logic_value_json(sentinel);
        assert(sentinel_json["value"] == "NOT_FOUND");
        assert(sentinel_json["known"] == false);
        assert(sentinel_json["has_x"] == false);
        assert(sentinel_json["valid"] == false);
        assert(!sentinel_json["error"].get<std::string>().empty());

        // The still-valid invalid aggregate keeps its own diagnostics.
        const Json invalid_aggregate_json = logic_value_json(invalid_aggregate);
        assert(invalid_aggregate_json["value"] == "'b{0101,bad}");
        assert(invalid_aggregate_json["known"] == false);
        assert(invalid_aggregate_json["has_x"] == false);
        assert(invalid_aggregate_json["has_z"] == false);
        assert(invalid_aggregate_json["valid"] == false);
        assert(!invalid_aggregate_json["error"].get<std::string>().empty());
    }

    // apply_value_render_format must replace a value object, not merge into it.
    // Merging left stale has_x/has_z next to known:true and stale
    // requested_value_format keys next to a hex rendering, both of which the
    // published contract rejects.
    {
        Json known_with_stale_flags = {
            {"value", "4'h1"},
            {"known", true},
            {"width", 4},
            {"bits", "0001"},
            {"has_x", false},
            {"has_z", false},
        };
        apply_value_render_format(
            known_with_stale_flags, ValueRenderFormat::Dec);
        assert(known_with_stale_flags == "4'd1");

        Json unknown_dec = {
            {"value", "8'bxxxxzzzz"},
            {"known", false},
            {"width", 8},
            {"bits", "xxxxzzzz"},
            {"has_x", true},
            {"has_z", true},
            {"requested_value_format", "dec"},
            {"effective_value_format", "bin"},
            {"value_format_reason", "decimal cannot preserve per-bit X/Z"},
        };
        apply_value_render_format(unknown_dec, ValueRenderFormat::Hex);
        assert(unknown_dec["value"] == "8'hxz");
        assert(unknown_dec["known"] == false);
        assert(unknown_dec["has_x"] == true);
        assert(unknown_dec["has_z"] == true);
        assert(!unknown_dec.contains("requested_value_format"));
        assert(!unknown_dec.contains("effective_value_format"));
        assert(!unknown_dec.contains("value_format_reason"));
    }

    // Batch 1 regressions: octal parsing, invalid radix, empty body, width
    // bounds, invalid width prefix, and IEEE 1800 MSB x/z extension.
    {
        const LogicValue oct = parse_user_logic_literal("8'o10");
        assert(oct.valid);
        assert(oct.known);
        assert(oct.width == 8);
        assert(oct.bits == "00001000");
        assert(logic_value_compact_string(oct) == "8'h08");

        const LogicValue bad_radix = parse_user_logic_literal("8'q1");
        assert(!bad_radix.valid);

        const LogicValue empty_body = parse_user_logic_literal("'h");
        assert(!empty_body.valid);

        const LogicValue bad_width_prefix = parse_user_logic_literal("abc'h1");
        assert(!bad_width_prefix.valid);

        const LogicValue huge_width = parse_user_logic_literal("2147483647'h1");
        assert(!huge_width.valid);

        const LogicValue x_ext = parse_user_logic_literal("8'bx");
        assert(x_ext.valid);
        assert(x_ext.bits == "xxxxxxxx");

        const LogicValue z_ext = parse_user_logic_literal("8'bz1");
        assert(z_ext.valid);
        assert(z_ext.bits == "zzzzzzz1");
    }

    // Regression P1-3: pre-populated summary width_diagnostics (e.g. apb/ahb.export
    // written mode where data has no inline value cells) must be preserved.
    {
        Json written_export = {
            {"summary", {
                {"status", "written"},
                {"value_width_complete", false},
                {"width_diagnostics", Json::array({
                    {{"signal", "top.paddr"}, {"role", "artifact.addr"},
                     {"reason", "npi_range_size_unavailable"}}
                })},
            }},
        };
        apply_value_width_summary(written_export);
        assert(written_export["summary"]["value_width_complete"] == false);
        assert(written_export["summary"]["width_diagnostics"].size() == 1);
    }

    // Batch 1 perf regressions: fsdb_raw_has_xz equivalence across scalar,
    // wide-bus (1024-bit), sized, aggregate, and invalid literals, plus
    // unsized display deduplication.
    {
        const std::string wide_zeros(1024, '0');
        std::string wide_with_x = wide_zeros;
        wide_with_x[512] = 'x';
        std::string wide_with_z = wide_zeros;
        wide_with_z[1023] = 'Z';
        const std::vector<std::pair<std::string, char>> cases = {
            {"0", 'b'}, {"1", 'b'}, {"0101_1010", 'b'}, {"x", 'b'}, {"01z0", 'b'},
            {"0000_0000", 'h'}, {"dead_beef", 'h'}, {"deax", 'h'}, {"1Z0", 'h'},
            {"0x12af", 'h'}, {"0x12gx", 'h'}, {"0b0101", 'h'}, {"0b01x1", 'h'},
            {"8'hff", 'h'}, {"8'hfx", 'h'}, {"8'b01010101", 'h'}, {"8'b0101z101", 'h'},
            {"8'o77", 'h'}, {"8'o7x", 'h'}, {"8'd255", 'h'}, {"8'd2x5", 'h'},
            {"16'b{0101,1010}", 'b'}, {"16'b{0101,10x0}", 'b'}, {"16'b{01z1,1010}", 'b'},
            {"", 'h'}, {"   ", 'b'}, {"'h", 'h'}, {"8'q1", 'h'}, {"abc'h1", 'h'},
            {"999999'h1", 'h'}, {"0'h1", 'h'}, {"not_a_value", 'h'},
            {wide_zeros, 'b'}, {wide_zeros, 'h'}, {wide_with_x, 'b'}, {wide_with_z, 'b'},
        };
        for (const auto& item : cases) {
            const bool fast = fsdb_raw_has_xz(item.first, item.second);
            const bool oracle = logic_value_has_xz(
                logic_value_from_fsdb_raw(item.first, item.second));
            assert(fast == oracle);
        }
        // Unsized binary raw display must remain "'h..." without width prefix.
        const LogicValue unsized_bin = logic_value_from_fsdb_raw("10101100", 'b', 0);
        assert(unsized_bin.valid);
        assert(!unsized_bin.width_reliable);
        assert(unsized_bin.display == "'hac");

        // Round 3 regression (P1-5): fsdb_raw_has_xz_span must respect explicit
        // length on non-NUL-terminated substrings (never reading past len).
        const char buf_bin[] = "0101x";
        assert(!fsdb_raw_has_xz_span(buf_bin, 4, 'b'));
        assert(fsdb_raw_has_xz_span(buf_bin, 5, 'b'));
        const char buf_hex[] = "deadbeefz";
        assert(!fsdb_raw_has_xz_span(buf_hex, 8, 'h'));
        assert(fsdb_raw_has_xz_span(buf_hex, 9, 'h'));
        const char buf_sized[] = "8'hfx99";
        assert(!fsdb_raw_has_xz_span(buf_sized, 4, 'h'));
        assert(fsdb_raw_has_xz_span(buf_sized, 5, 'h'));
        const char buf_agg[] = "16'b{01,10}x";
        assert(!fsdb_raw_has_xz_span(buf_agg, 11, 'b'));
        // Empty/null raw string matches oracle logic_value_has_xz(invalid) == true.
        assert(fsdb_raw_has_xz_span(nullptr, 0, 'b'));
    }

    return 0;
}
