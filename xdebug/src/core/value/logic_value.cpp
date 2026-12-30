#include "logic_value.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>

namespace xdebug_core {

namespace {

thread_local ValueRenderFormat g_value_render_format = ValueRenderFormat::Hex;

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}

std::string clean_lower(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '_' || std::isspace(static_cast<unsigned char>(c))) continue;
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

bool decimal_only(const std::string& text) {
    if (text.empty()) return false;
    for (char c : text) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

std::string dec_to_bits(const std::string& text) {
    std::string clean = clean_lower(text);
    if (!decimal_only(clean)) return std::string();
    const size_t first = clean.find_first_not_of('0');
    if (first == std::string::npos) return "0";
    clean.erase(0, first);
    std::string bits;
    while (clean != "0") {
        std::string quotient;
        int carry = 0;
        for (char digit : clean) {
            const int value = carry * 10 + (digit - '0');
            const int q = value / 2;
            carry = value % 2;
            if (!quotient.empty() || q != 0)
                quotient.push_back(static_cast<char>('0' + q));
        }
        bits.push_back(carry ? '1' : '0');
        clean = quotient.empty() ? "0" : quotient;
    }
    std::reverse(bits.begin(), bits.end());
    return bits;
}

std::string bin_to_bits(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '_' || std::isspace(static_cast<unsigned char>(c))) continue;
        char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower != '0' && lower != '1' && lower != 'x' && lower != 'z')
            return std::string();
        out.push_back(lower);
    }
    return out;
}

std::string oct_to_bits(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '_' || std::isspace(static_cast<unsigned char>(c))) continue;
        char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower == 'x' || lower == 'z') {
            out.append(3, lower);
            continue;
        }
        if (lower < '0' || lower > '7') return std::string();
        const int v = lower - '0';
        for (int bit = 2; bit >= 0; --bit) out.push_back((v & (1 << bit)) ? '1' : '0');
    }
    return out;
}

std::string hex_to_bits(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '_' || std::isspace(static_cast<unsigned char>(c))) continue;
        char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower == 'x' || lower == 'z') {
            out.append(4, lower);
            continue;
        }
        int v = -1;
        if (lower >= '0' && lower <= '9') v = lower - '0';
        else if (lower >= 'a' && lower <= 'f') v = 10 + lower - 'a';
        if (v < 0) return std::string();
        for (int bit = 3; bit >= 0; --bit) out.push_back((v & (1 << bit)) ? '1' : '0');
    }
    return out;
}

constexpr int kMaxLogicLiteralWidth = 65536;

bool parse_explicit_width(const std::string& text, int& out_width) {
    if (text.empty()) {
        out_width = 0;
        return true;
    }
    long long value = 0;
    for (char c : text) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        value = value * 10 + (c - '0');
        if (value > kMaxLogicLiteralWidth) return false;
    }
    if (value <= 0) return false;
    out_width = static_cast<int>(value);
    return true;
}

std::string bits_to_hex(std::string bits) {
    bits = clean_lower(bits);
    if (bits.empty()) return "0";
    size_t pad = (4 - bits.size() % 4) % 4;
    bits.insert(bits.begin(), pad, '0');
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < bits.size(); i += 4) {
        bool has_x = false;
        bool has_z = false;
        int value = 0;
        for (size_t j = 0; j < 4; ++j) {
            char c = bits[i + j];
            if (c == 'x') has_x = true;
            else if (c == 'z') has_z = true;
            value = (value << 1) | (c == '1' ? 1 : 0);
        }
        if (has_x) out.push_back('x');
        else if (has_z) out.push_back('z');
        else out.push_back(hex[value]);
    }
    return out.empty() ? "0" : out;
}

std::string bits_to_decimal(const std::string& bits) {
    std::string decimal("0");
    for (char bit : bits) {
        int carry = bit == '1' ? 1 : 0;
        for (size_t i = decimal.size(); i > 0; --i) {
            int value = (decimal[i - 1] - '0') * 2 + carry;
            decimal[i - 1] = static_cast<char>('0' + value % 10);
            carry = value / 10;
        }
        if (carry) decimal.insert(decimal.begin(), static_cast<char>('0' + carry));
    }
    const size_t first = decimal.find_first_not_of('0');
    return first == std::string::npos ? "0" : decimal.substr(first);
}

std::string sv_literal(const LogicValue& value, char radix, const std::string& body) {
    const std::string width = value.width_reliable && value.width > 0
        ? std::to_string(value.width) : std::string();
    return width + "'" + radix + body;
}

void apply_width(LogicValue& value, int width_hint) {
    if (width_hint <= 0) return;
    value.width = width_hint;
    value.width_reliable = true;
    if (value.bits.empty()) return;
    if (static_cast<int>(value.bits.size()) < width_hint) {
        const char msb = value.bits.front();
        const char pad_bit = (msb == 'x' || msb == 'z') ? msb : '0';
        value.bits.insert(value.bits.begin(), width_hint - value.bits.size(), pad_bit);
    }
    if (static_cast<int>(value.bits.size()) > width_hint)
        value.bits = value.bits.substr(value.bits.size() - width_hint);
}

void finalize(LogicValue& value, const std::string& body_if_no_bits) {
    value.has_x = value.bits.find('x') != std::string::npos ||
                  body_if_no_bits.find('x') != std::string::npos;
    value.has_z = value.bits.find('z') != std::string::npos ||
                  body_if_no_bits.find('z') != std::string::npos;
    value.known = !value.has_x && !value.has_z;
    if (value.width_reliable && value.width <= 0 && !value.bits.empty())
        value.width = static_cast<int>(value.bits.size());

    std::string hex = value.bits.empty() ? clean_lower(body_if_no_bits) : bits_to_hex(value.bits);
    if (hex.empty()) hex = "0";
    value.display = value.width_reliable && value.width > 0
        ? std::to_string(value.width) + "'h" + hex
        : "'h" + hex;
}

LogicValue invalid_literal(const std::string& raw, const std::string& error) {
    LogicValue value;
    value.raw = raw;
    value.valid = false;
    value.known = false;
    value.error = error;
    return value;
}

bool parse_fsdb_binary_aggregate(const std::string& text,
                                 bool& has_x, bool& has_z) {
    const std::string literal = trim(text);
    const size_t tick = literal.find('\'');
    if (tick == std::string::npos || tick + 3 >= literal.size()) return false;
    for (size_t i = 0; i < tick; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(literal[i]))) return false;
    }
    const char radix = static_cast<char>(
        std::tolower(static_cast<unsigned char>(literal[tick + 1])));
    if (radix != 'b') return false;

    const std::string body = trim(literal.substr(tick + 2));
    if (body.size() < 3 || body.front() != '{' || body.back() != '}')
        return false;

    has_x = false;
    has_z = false;
    bool member_has_bit = false;
    for (size_t i = 1; i + 1 < body.size(); ++i) {
        const char c = static_cast<char>(
            std::tolower(static_cast<unsigned char>(body[i])));
        if (c == '0' || c == '1' || c == 'x' || c == 'z') {
            member_has_bit = true;
            has_x = has_x || c == 'x';
            has_z = has_z || c == 'z';
            continue;
        }
        if (c == '_' || std::isspace(static_cast<unsigned char>(c)))
            continue;
        if (c == ',') {
            if (!member_has_bit) return false;
            member_has_bit = false;
            continue;
        }
        return false;
    }
    return member_has_bit;
}

LogicValue fsdb_binary_aggregate(const std::string& raw,
                                 bool has_x, bool has_z) {
    LogicValue value;
    value.raw = raw;
    value.display = trim(raw);
    value.known = !has_x && !has_z;
    value.has_x = has_x;
    value.has_z = has_z;
    return value;
}

LogicValue from_body(const std::string& raw, char radix, const std::string& body,
                     int width_hint, bool explicit_width) {
    LogicValue value;
    value.raw = raw;
    value.width = explicit_width ? width_hint : 0;
    value.width_reliable = explicit_width && width_hint > 0;
    char r = static_cast<char>(std::tolower(static_cast<unsigned char>(radix)));
    std::string clean = clean_lower(body);
    if (r == 'b') {
        value.bits = bin_to_bits(clean);
        if (!value.width_reliable) {
            value.width = static_cast<int>(value.bits.size());
            value.width_reliable = !value.bits.empty();
        }
    } else if (r == 'o') {
        value.bits = oct_to_bits(clean);
    } else if (r == 'd') {
        if (clean.find_first_of("xz") != std::string::npos)
            return invalid_literal(raw, "decimal logic literal cannot contain x or z");
        value.bits = dec_to_bits(clean);
    } else if (r == 'h') {
        value.bits = hex_to_bits(clean);
    } else {
        return invalid_literal(raw, "unsupported radix in logic value literal: " + raw);
    }
    if (value.bits.empty()) return invalid_literal(raw, "invalid logic value literal: " + raw);
    apply_width(value, width_hint);
    finalize(value, clean);
    return value;
}

} // namespace

bool parse_value_render_format(const std::string& text, ValueRenderFormat& out) {
    const std::string normalized = clean_lower(text);
    if (normalized == "h" || normalized == "hex") { out = ValueRenderFormat::Hex; return true; }
    if (normalized == "b" || normalized == "bin" || normalized == "binary") { out = ValueRenderFormat::Bin; return true; }
    if (normalized == "d" || normalized == "dec" || normalized == "decimal") { out = ValueRenderFormat::Dec; return true; }
    return false;
}

std::string value_render_format_text(ValueRenderFormat format) {
    switch (format) {
    case ValueRenderFormat::Hex: return "hex";
    case ValueRenderFormat::Bin: return "bin";
    case ValueRenderFormat::Dec: return "dec";
    }
    return "hex";
}

ValueRenderFormat current_value_render_format() {
    return g_value_render_format;
}

ScopedValueRenderFormat::ScopedValueRenderFormat(ValueRenderFormat format)
    : previous_(g_value_render_format) {
    g_value_render_format = format;
}

ScopedValueRenderFormat::~ScopedValueRenderFormat() {
    g_value_render_format = previous_;
}

bool has_c_hex_prefix(const std::string& text) {
    std::string s = trim(text);
    return s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
}

std::string value_format_invalid_message(const std::string& value) {
    return "invalid value literal: " + value +
           "; 0x prefix is not accepted in xdebug JSON requests; use SystemVerilog literal such as 32'h22 or 'h22";
}

LogicValue logic_value_from_fsdb_raw(const std::string& raw, char radix, int width_hint) {
    std::string s = trim(raw);
    if (s.empty()) return invalid_literal(raw, "empty logic value");

    // FSDB can represent a packed struct as an aggregate binary literal such
    // as 'b{01011010,0011,0010,1010010101011010}.  It is a valid, opaque
    // value, but the commas and braces are not scalar bits and must not be
    // flattened or used to invent a width.  Preserve the structure verbatim
    // and only derive four-state knownness from aggregate member digits.
    bool aggregate_has_x = false;
    bool aggregate_has_z = false;
    if (parse_fsdb_binary_aggregate(
            s, aggregate_has_x, aggregate_has_z)) {
        return fsdb_binary_aggregate(
            raw, aggregate_has_x, aggregate_has_z);
    }

    int explicit_width = 0;
    char r = radix ? radix : 'h';
    std::string body = s;
    size_t tick = s.find('\'');
    if (tick != std::string::npos && tick + 1 < s.size()) {
        if (tick > 0 && !parse_explicit_width(s.substr(0, tick), explicit_width)) {
            return invalid_literal(raw, "invalid width in logic value literal: " + raw);
        }
        r = s[tick + 1];
        body = s.substr(tick + 2);
    } else if (has_c_hex_prefix(s)) {
        r = 'h';
        body = s.substr(2);
    } else if (s.size() > 2 && s[0] == '0' && (s[1] == 'b' || s[1] == 'B')) {
        r = 'b';
        body = s.substr(2);
    }
    int width = width_hint > 0 ? width_hint : explicit_width;
    LogicValue value = from_body(raw, r, body, width, width > 0);
    // A binary FSDB string often happens to contain every declared bit, but
    // its text length is not the signal's declared width contract.  Only an
    // explicit literal width or an NPI-derived width hint is reliable here.
    if (value.valid && width <= 0) {
        value.width = 0;
        value.width_reliable = false;
        const size_t quote = value.display.find('\'');
        if (quote != std::string::npos && quote > 0) {
            value.display.erase(0, quote);
        } else if (quote == std::string::npos) {
            value.display = "'h" + bits_to_hex(value.bits);
        }
    }
    return value;
}

LogicValue logic_value_from_bits(const std::string& bits, int width_hint) {
    LogicValue value;
    value.raw = bits;
    value.bits = bin_to_bits(bits);
    if (value.bits.empty()) return invalid_literal(bits, "invalid bit string");
    int width = width_hint > 0 ? width_hint : static_cast<int>(value.bits.size());
    apply_width(value, width);
    finalize(value, value.bits);
    return value;
}

LogicValue parse_user_logic_literal(const std::string& text) {
    std::string s = trim(text);
    if (s.empty()) return invalid_literal(text, "empty value literal");
    if (has_c_hex_prefix(s)) return invalid_literal(text, value_format_invalid_message(text));

    size_t tick = s.find('\'');
    if (tick != std::string::npos && tick + 1 < s.size()) {
        int width = 0;
        if (tick > 0 && !parse_explicit_width(s.substr(0, tick), width)) {
            return invalid_literal(
                text,
                "invalid width in logic value literal (must be integer in 1..65536): " + text);
        }
        char radix = s[tick + 1];
        std::string body = s.substr(tick + 2);
        return from_body(text, radix, body, width, width > 0);
    }

    if (!decimal_only(clean_lower(s)))
        return invalid_literal(text, "invalid value literal: " + text + "; use SystemVerilog literal such as 32'h22 or 'h22");
    return from_body(text, 'd', s, 0, false);
}

LogicJson logic_value_json(const LogicValue& value, ValueRenderFormat format) {
    bool aggregate_has_x = false;
    bool aggregate_has_z = false;
    const bool opaque_aggregate = value.valid && value.bits.empty() &&
        parse_fsdb_binary_aggregate(
            logic_value_compact_string(value),
            aggregate_has_x, aggregate_has_z);
    if (!value.valid) {
        // A rejected literal has no bit pattern.  It must not be reported as
        // real X/Z data: mark it explicitly invalid and keep the diagnostic
        // so callers can distinguish "read failed" from a genuine four-state
        // value.  The value string stays non-empty for the published schema;
        // an empty spelling falls back to a placeholder that valid=false
        // disambiguates from a real X.
        const std::string raw = trim(value.raw);
        return LogicJson{
            {"value", raw.empty() ? "'bx" : raw},
            {"known", false},
            {"has_x", false},
            {"has_z", false},
            {"valid", false},
            {"error", value.error.empty() ? "invalid logic value" : value.error},
        };
    }
    if (!opaque_aggregate && value.known && value.width_reliable && value.width > 0) {
        if (format == ValueRenderFormat::Bin) {
            return LogicJson(sv_literal(
                value, 'b', value.bits.empty() ? logic_value_compact_string(value) : value.bits));
        }
        if (format == ValueRenderFormat::Dec && !value.bits.empty()) {
            return LogicJson(sv_literal(value, 'd', bits_to_decimal(value.bits)));
        }
        return LogicJson(logic_value_compact_string(value));
    }
    LogicJson out;
    if (opaque_aggregate) {
        // An aggregate has no scalar radix conversion.  Hex, binary and
        // decimal requests all retain the FSDB aggregate spelling.
        out["value"] = logic_value_compact_string(value);
    } else if (format == ValueRenderFormat::Bin) {
        out["value"] = sv_literal(value, 'b', value.bits.empty() ? logic_value_compact_string(value) : value.bits);
    } else if (format == ValueRenderFormat::Dec && value.known && !value.bits.empty()) {
        out["value"] = sv_literal(value, 'd', bits_to_decimal(value.bits));
    } else {
        out["value"] = logic_value_compact_string(value);
        if (format == ValueRenderFormat::Dec && !value.known) {
            out["requested_value_format"] = "dec";
            out["effective_value_format"] = "bin";
            out["value_format_reason"] = "decimal cannot preserve per-bit X/Z";
            out["value"] = sv_literal(value, 'b', value.bits.empty() ? logic_value_compact_string(value) : value.bits);
        }
    }
    out["known"] = value.known;
    if (value.width_reliable && value.width > 0) out["width"] = value.width;
    if (value.width_reliable && !value.bits.empty()) out["bits"] = value.bits;
    if (!value.known) {
        out["has_x"] = value.has_x;
        out["has_z"] = value.has_z;
    }
    return out;
}

LogicJson logic_value_json(const LogicValue& value) {
    return logic_value_json(value, current_value_render_format());
}

std::string render_logic_value(const LogicValue& value,
                               ValueRenderFormat format) {
    LogicJson rendered = logic_value_json(value, format);
    if (rendered.is_string()) return rendered.get<std::string>();
    return rendered.value("value", logic_value_compact_string(value));
}

std::string render_logic_value(const LogicValue& value) {
    return render_logic_value(value, current_value_render_format());
}

namespace {

bool sv_literal_width(const std::string& text, bool& sized);

bool is_non_value_string_key(const std::string& key) {
    return key == "expr" || key == "raw_value" || key == "source" ||
           key == "message" || key == "error" || key == "query" ||
           key == "signal" || key == "path" || key == "name" ||
           key == "time" || key == "begin" || key == "end" ||
           key == "x_mask" || key == "mask" || key == "pattern" ||
           key == "condition" || key == "expression" || key == "bits" ||
           key == "raw" || key == "literal" || key == "normalized";
}

char expected_radix_char(ValueRenderFormat format) {
    switch (format) {
    case ValueRenderFormat::Bin: return 'b';
    case ValueRenderFormat::Dec: return 'd';
    case ValueRenderFormat::Hex: return 'h';
    }
    return 'h';
}

} // namespace

void apply_value_render_format(LogicJson& response, ValueRenderFormat format) {
    if (response.is_string()) {
        const std::string& text = response.get_ref<const std::string&>();
        bool sized = false;
        if (sv_literal_width(text, sized) && sized) {
            const size_t tick = text.find('\'');
            const char cur_radix = tick != std::string::npos && tick + 1 < text.size()
                ? static_cast<char>(std::tolower(static_cast<unsigned char>(text[tick + 1])))
                : '\0';
            if (cur_radix != expected_radix_char(format)) {
                LogicValue parsed = parse_user_logic_literal(text);
                if (parsed.valid && parsed.known && parsed.width_reliable && parsed.width > 0) {
                    response = logic_value_json(parsed, format);
                }
            }
        }
        return;
    }
    if (response.is_array()) {
        for (auto& item : response) apply_value_render_format(item, format);
        return;
    }
    if (!response.is_object()) return;

    // A canonical logic value object carries a bit-accurate representation.
    if (response.contains("bits") && response["bits"].is_string() &&
        response.contains("value") && response["value"].is_string()) {
        const int width = response.value("width", 0);
        LogicValue value = logic_value_from_bits(response["bits"].get<std::string>(), width);
        LogicJson rendered = logic_value_json(value, format);
        if (rendered.is_string()) {
            response = std::move(rendered);
            return;
        }
        // Replace the value object, do not merge into it.
        static const char* const kOptionalKeys[] = {
            "width",
            "bits",
            "has_x",
            "has_z",
            "requested_value_format",
            "effective_value_format",
            "value_format_reason",
        };
        for (const char* key : kOptionalKeys) {
            if (!rendered.contains(key)) response.erase(key);
        }
        for (auto it = rendered.begin(); it != rendered.end(); ++it) response[it.key()] = it.value();
        return;
    }
    for (auto it = response.begin(); it != response.end(); ++it) {
        if (it.value().is_string() && is_non_value_string_key(it.key())) continue;
        apply_value_render_format(it.value(), format);
    }
}

namespace {

bool sv_literal_width(const std::string& text, bool& sized) {
    std::string value = trim(text);
    const size_t tick = value.find('\'');
    if (tick == std::string::npos || tick + 2 > value.size()) return false;
    sized = tick > 0;
    for (size_t i = 0; i < tick; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(value[i]))) return false;
    }
    char radix = static_cast<char>(
        std::tolower(static_cast<unsigned char>(value[tick + 1])));
    if (radix != 'h' && radix != 'b' && radix != 'd') return false;
    if (tick + 2 == value.size()) return false;
    for (size_t i = tick + 2; i < value.size(); ++i) {
        char c = static_cast<char>(
            std::tolower(static_cast<unsigned char>(value[i])));
        if (c == '_') continue;
        if (radix == 'h') {
            if (!std::isdigit(static_cast<unsigned char>(c)) &&
                (c < 'a' || c > 'f') && c != 'x' && c != 'z') return false;
        } else if (radix == 'b') {
            if (c != '0' && c != '1' && c != 'x' && c != 'z') return false;
        } else if (!std::isdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    return true;
}

bool canonical_value_object(const LogicJson& value) {
    return value.is_object() && value.contains("value") &&
           value["value"].is_string() &&
           (value.contains("known") || value.contains("bits") ||
            value.contains("width"));
}

struct RoleSegment {
    const std::string* key;
    size_t index;
    bool is_index;
    RoleSegment(const std::string* k, size_t idx, bool is_idx)
        : key(k), index(idx), is_index(is_idx) {}
};

std::string format_role_path(const std::vector<RoleSegment>& path) {
    std::string out;
    for (const auto& seg : path) {
        if (seg.is_index) {
            out += "[" + std::to_string(seg.index) + "]";
        } else if (seg.key != nullptr) {
            if (!out.empty()) out.push_back('.');
            out += *seg.key;
        }
    }
    return out;
}

void collect_width_diagnostics(const LogicJson& value,
                               std::vector<RoleSegment>& role_path,
                               const std::string& inherited_signal,
                               const std::string& default_reason,
                               LogicJson& diagnostics,
                               std::set<std::string>& seen,
                               bool& found_value) {
    const std::string* signal_ptr = &inherited_signal;
    if (value.is_object()) {
        const auto sig_it = value.find("signal");
        if (sig_it != value.end() && sig_it->is_string()) {
            signal_ptr = &sig_it->get_ref<const std::string&>();
        }
    }

    auto record_literal = [&](const std::string& literal) {
        bool sized = false;
        if (!sv_literal_width(literal, sized)) return;
        found_value = true;
        if (sized) return;
        const std::string literal_role = format_role_path(role_path);
        const std::string key = *signal_ptr + "\x1f" + literal_role;
        if (!seen.insert(key).second) return;
        diagnostics.push_back({
            {"signal", signal_ptr->empty() ? LogicJson(nullptr) : LogicJson(*signal_ptr)},
            {"role", literal_role},
            {"reason", default_reason}
        });
    };

    if (canonical_value_object(value)) {
        record_literal(value["value"].get_ref<const std::string&>());
        return;
    }
    if (value.is_string()) {
        record_literal(value.get_ref<const std::string&>());
        return;
    }
    if (value.is_array()) {
        for (size_t index = 0; index < value.size(); ++index) {
            role_path.push_back({nullptr, index, true});
            collect_width_diagnostics(
                value[index],
                role_path,
                *signal_ptr,
                default_reason,
                diagnostics,
                seen,
                found_value);
            role_path.pop_back();
        }
        return;
    }
    if (!value.is_object()) return;
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (it.key() == "summary" || it.key() == "width_diagnostics") continue;
        role_path.push_back({&it.key(), 0, false});
        collect_width_diagnostics(
            it.value(), role_path, *signal_ptr, default_reason,
            diagnostics, seen, found_value);
        role_path.pop_back();
    }
}

} // namespace

void apply_value_width_summary(LogicJson& response) {
    if (!response.is_object()) return;
    std::string root_signal;
    if (response.contains("summary") && response["summary"].is_object() &&
        response["summary"].contains("signal") &&
        response["summary"]["signal"].is_string()) {
        root_signal = response["summary"]["signal"].get<std::string>();
    } else if (response.contains("signal") &&
               response["signal"].is_string()) {
        root_signal = response["signal"].get<std::string>();
    }
    LogicJson diagnostics = LogicJson::array();
    std::set<std::string> seen;
    if (response.contains("summary") && response["summary"].is_object() &&
        response["summary"].contains("width_diagnostics") &&
        response["summary"]["width_diagnostics"].is_array()) {
        for (const auto& diagnostic :
             response["summary"]["width_diagnostics"]) {
            if (!diagnostic.is_object()) continue;
            const std::string signal =
                diagnostic.contains("signal") &&
                diagnostic["signal"].is_string()
                    ? diagnostic["signal"].get<std::string>()
                    : std::string();
            const std::string role =
                diagnostic.value("role", std::string());
            seen.insert(signal + "\x1f" + role);
            diagnostics.push_back(diagnostic);
        }
    }
    const bool stream_response =
        response.contains("summary") && response["summary"].is_object() &&
        response["summary"].contains("stream");
    const std::string default_reason = stream_response
        ? "derived_width_unavailable"
        : "npi_range_size_unavailable";
    bool found_value = false;
    std::vector<RoleSegment> role_path;
    role_path.reserve(16);
    collect_width_diagnostics(
        response, role_path, root_signal, default_reason,
        diagnostics, seen, found_value);
    if (diagnostics.empty()) {
        if (response.contains("summary") && response["summary"].is_object()) {
            response["summary"].erase("value_width_complete");
            response["summary"].erase("width_diagnostics");
        }
        return;
    }
    if (!response.contains("summary") || !response["summary"].is_object())
        response["summary"] = LogicJson::object();
    response["summary"]["value_width_complete"] = false;
    response["summary"]["width_diagnostics"] = diagnostics;
}

std::string logic_value_compact_string(const LogicValue& value) {
    return value.display.empty() ? trim(value.raw) : value.display;
}

std::string logic_value_compare_key(const LogicValue& value) {
    if (!value.valid || !value.known) return std::string();
    bool aggregate_has_x = false;
    bool aggregate_has_z = false;
    if (value.bits.empty() && parse_fsdb_binary_aggregate(
            logic_value_compact_string(value),
            aggregate_has_x, aggregate_has_z))
        return std::string();
    std::string key = value.bits.empty() ? logic_value_compact_string(value) : bits_to_hex(value.bits);
    size_t first = key.find_first_not_of('0');
    return first == std::string::npos ? "0" : key.substr(first);
}

bool logic_value_has_xz(const LogicValue& value) {
    return !value.known || value.has_x || value.has_z;
}

bool fsdb_raw_has_xz_span(const char* raw, std::size_t len, char default_radix) {
    if (!raw || len == 0) return true;

    // Single-pass fast path for plain binary FSDB strings (e.g. npiFsdbBinStrVal
    // containing only '0'/'1'/'x'/'X'/'z'/'Z' with no whitespace, tick, or 0x/0b):
    // early-exits immediately on the first X/Z bit without scanning ahead for '\''.
    if (default_radix == 'b' || default_radix == 'B') {
        const unsigned char c0 = static_cast<unsigned char>(raw[0]);
        if (c0 == '0' || c0 == '1' || c0 == 'x' || c0 == 'X' ||
            c0 == 'z' || c0 == 'Z') {
            if (!(len > 2 && c0 == '0' &&
                  (raw[1] == 'x' || raw[1] == 'X' || raw[1] == 'b' || raw[1] == 'B'))) {
                bool fell_back = false;
                for (std::size_t i = 0; i < len; ++i) {
                    const char c = raw[i];
                    if (c == '0' || c == '1') continue;
                    if (c == 'x' || c == 'X' || c == 'z' || c == 'Z') return true;
                    // Encountered '\'', '_', whitespace, or unexpected char:
                    // fall through to the general parser below.
                    fell_back = true;
                    break;
                }
                if (!fell_back) return false;
            }
        }
    }

    size_t start = 0;
    size_t finish = len;
    while (start < finish &&
           std::isspace(static_cast<unsigned char>(raw[start]))) {
        ++start;
    }
    while (finish > start &&
           std::isspace(static_cast<unsigned char>(raw[finish - 1]))) {
        --finish;
    }
    if (start == finish) return true;

    // Fast path for packed struct aggregate literals such as 'b{01,x0}.
    size_t tick = std::string::npos;
    for (size_t i = start; i < finish; ++i) {
        if (raw[i] == '\'') {
            tick = i;
            break;
        }
    }
    char r = default_radix ? default_radix : 'h';
    size_t body_start = start;
    if (tick != std::string::npos && tick + 1 < finish) {
        // Check packed struct aggregate form: <digits>'b{...}
        if (tick + 3 < finish &&
            (raw[tick + 1] == 'b' || raw[tick + 1] == 'B')) {
            size_t bpos = tick + 2;
            while (bpos < finish &&
                   std::isspace(static_cast<unsigned char>(raw[bpos]))) {
                ++bpos;
            }
            if (bpos < finish && raw[bpos] == '{' && raw[finish - 1] == '}') {
                bool agg_x = false;
                bool agg_z = false;
                if (parse_fsdb_binary_aggregate(
                        std::string(raw + start, finish - start), agg_x, agg_z)) {
                    return agg_x || agg_z;
                }
            }
        }
        // Validate optional explicit width prefix.
        if (tick > start) {
            long long w = 0;
            for (size_t i = start; i < tick; ++i) {
                const unsigned char ch = static_cast<unsigned char>(raw[i]);
                if (!std::isdigit(ch)) return true;
                w = w * 10 + (raw[i] - '0');
                if (w > kMaxLogicLiteralWidth) return true;
            }
            if (w <= 0) return true;
        }
        r = raw[tick + 1];
        body_start = tick + 2;
    } else if (finish - start > 2 && raw[start] == '0' &&
               (raw[start + 1] == 'x' || raw[start + 1] == 'X')) {
        r = 'h';
        body_start = start + 2;
    } else if (finish - start > 2 && raw[start] == '0' &&
               (raw[start + 1] == 'b' || raw[start + 1] == 'B')) {
        r = 'b';
        body_start = start + 2;
    }

    const char radix = static_cast<char>(
        std::tolower(static_cast<unsigned char>(r)));
    bool any_digit = false;
    if (radix == 'b') {
        for (size_t i = body_start; i < finish; ++i) {
            const unsigned char ch = static_cast<unsigned char>(raw[i]);
            if (ch == '_' || std::isspace(ch)) continue;
            if (ch == '0' || ch == '1') {
                any_digit = true;
            } else {
                // Either 'x'/'X'/'z'/'Z' or an invalid character (both yield has_xz=true).
                return true;
            }
        }
        return !any_digit;
    }
    if (radix == 'h') {
        for (size_t i = body_start; i < finish; ++i) {
            const unsigned char ch = static_cast<unsigned char>(raw[i]);
            if (ch == '_' || std::isspace(ch)) continue;
            if ((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                (ch >= 'A' && ch <= 'F')) {
                any_digit = true;
            } else {
                return true;
            }
        }
        return !any_digit;
    }
    if (radix == 'o') {
        for (size_t i = body_start; i < finish; ++i) {
            const unsigned char ch = static_cast<unsigned char>(raw[i]);
            if (ch == '_' || std::isspace(ch)) continue;
            if (ch >= '0' && ch <= '7') {
                any_digit = true;
            } else {
                return true;
            }
        }
        return !any_digit;
    }
    if (radix == 'd') {
        for (size_t i = body_start; i < finish; ++i) {
            const unsigned char ch = static_cast<unsigned char>(raw[i]);
            if (ch == '_' || std::isspace(ch)) continue;
            if (ch >= '0' && ch <= '9') {
                any_digit = true;
            } else {
                return true;
            }
        }
        return !any_digit;
    }
    return true;
}

bool fsdb_raw_has_xz(const char* raw, char default_radix) {
    if (!raw) return true;
    return fsdb_raw_has_xz_span(raw, std::strlen(raw), default_radix);
}

bool fsdb_raw_has_xz(const std::string& raw, char default_radix) {
    return fsdb_raw_has_xz_span(raw.data(), raw.size(), default_radix);
}

} // namespace xdebug_core
