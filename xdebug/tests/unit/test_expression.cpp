#include "waveform/common/expression.h"

#include <cassert>
#include <map>
#include <string>
#include <vector>

using namespace xdebug_waveform;

static Expression parse_ok(const std::string& text) {
    Expression expr;
    std::string error;
    bool ok = expr.parse(text, error);
    assert(ok);
    assert(error.empty());
    return expr;
}

static void parse_fails(const std::string& text) {
    Expression expr;
    std::string error;
    bool ok = expr.parse(text, error);
    assert(!ok);
    assert(!error.empty());
    assert(expression_error_code_from_message(error) == "EXPRESSION_PARSE_ERROR");
}

static ExpressionResult eval_ok(const std::string& text,
                                const std::map<std::string, ExpressionValue>& values) {
    Expression expr = parse_ok(text);
    ExpressionResult result = expr.evaluate(values);
    assert(result.ok);
    return result;
}

static ExpressionResult eval_fails(const std::string& text,
                                   const std::map<std::string, ExpressionValue>& values) {
    Expression expr = parse_ok(text);
    ExpressionResult result = expr.evaluate(values);
    assert(!result.ok);
    assert(!result.error_code.empty());
    assert(!result.message.empty());
    return result;
}

int main() {
    const std::map<std::string, ExpressionValue> values = {
        {"valid", {"1", true}},
        {"ready", {"0", true}},
        {"cnt", {"1000000000", true}},
        {"small", {"00001111", true}},
        {"payload", {"10100101", true}},
        {"xz", {"x0", false}}
    };

    ExpressionResult r = eval_ok("valid && !ready && cnt >= 10'h200", values);
    assert(r.value.bits == "1");
    assert(r.value.known);
    assert(expression_value_truthy(r.value, false));

    r = eval_ok("small < 8'd16", values);
    assert(r.value.bits == "1");

    r = eval_ok("payload[7:4] == 4'ha", values);
    assert(r.value.bits == "1");

    r = eval_ok("{payload[7:4], payload[3:0]}", values);
    assert(r.value.bits == "10100101");
    assert(expression_value_hex(r.value) == "8'ha5");

    r = eval_ok("~payload[3:0]", values);
    assert(r.value.bits == "1010");

    r = eval_ok("xz >= 1", values);
    assert(r.ok);
    assert(!r.value.known);
    assert(r.error_code == "UNKNOWN_VALUE");
    assert(expression_value_has_xz(r.value));

    r = eval_fails("missing == 1", values);
    assert(r.error_code == "MISSING_SIGNAL_VALUE");

    r = eval_fails("payload[9]", values);
    assert(r.error_code == "SELECT_OUT_OF_RANGE");

    parse_fails("cnt => 512");

    Expression expr = parse_ok("top.u.valid && ready");
    std::vector<std::string> bad_aliases = expression_aliases_that_look_like_paths(expr.aliases());
    assert(bad_aliases.size() == 1);
    assert(bad_aliases[0] == "top.u.valid");
    assert(expression_alias_name_is_simple("valid_0"));
    assert(!expression_alias_name_is_simple("top.u.valid"));

    std::map<std::string, ExpressionValue> raw_values = expression_stream_values_from_raw({
        {"cnt", "10'h200"},
        {"decimal", "16"},
        {"bits", "10xz"}
    });
    assert(raw_values["cnt"].bits == "1000000000");
    assert(raw_values["cnt"].known);
    assert(raw_values["decimal"].bits == "10000");
    assert(raw_values["bits"].bits == "10xz");
    assert(!raw_values["bits"].known);

    // Batch 2 regressions: slot-bound evaluation must match map evaluation across
    // all operators, selects, concats, literals, unknown propagation, and errors.
    {
        const std::vector<std::string> slot_names = {
            "valid", "ready", "cnt", "small", "payload", "xz"
        };
        const std::vector<ExpressionValue> slot_vals = {
            {"1", true}, {"0", true}, {"1000000000", true},
            {"00001111", true}, {"10100101", true}, {"x0", false}
        };
        const std::vector<std::string> exprs = {
            "valid && !ready && cnt >= 10'h200",
            "small < 8'd16",
            "payload[7:4] == 4'ha",
            "{payload[7:4], payload[3:0]}",
            "~payload[3:0]",
            "(payload & 8'hf0) | 8'h05",
            "xz >= 1",
            "missing == 1",
            "payload[9]"
        };
        for (const auto& text : exprs) {
            Expression e = parse_ok(text);
            e.bind_slots(slot_names);
            ExpressionResult m = e.evaluate(values);
            ExpressionResult s = e.evaluate_slots(slot_vals);
            assert(m.ok == s.ok);
            assert(m.error_code == s.error_code);
            assert(m.value.bits == s.value.bits);
            assert(m.value.known == s.value.known);
        }

        ExpressionValue ev;
        expression_value_from_binary_raw("'b1010xz", ev);
        assert(ev.bits == "1010xz");
        assert(!ev.known);
        expression_value_from_binary_raw("1100", ev);
        assert(ev.bits == "1100");
        assert(ev.known);

        // Round 1 regression (F-09): non-binary/sized/aggregate inputs must fall
        // back to expression_value_from_raw with exact semantic parity.
        const std::vector<std::string> non_binary_samples = {
            "'h1f", "'d5", "8'b0101", "'b{01,10}", "", "___"
        };
        for (const auto& sample : non_binary_samples) {
            ExpressionValue got;
            expression_value_from_binary_raw(sample, got);
            ExpressionValue expected = expression_stream_values_from_raw({{"v", sample}})["v"];
            assert(got.bits == expected.bits);
            assert(got.known == expected.known);
        }
    }

    return 0;
}
