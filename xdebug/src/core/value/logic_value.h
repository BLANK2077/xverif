#pragma once

#include "json.hpp"

#include <string>

namespace xdebug_core {

using LogicJson = nlohmann::ordered_json;

struct LogicValue {
    std::string raw;
    std::string display;
    std::string bits;
    int width = 0;
    bool width_reliable = false;
    bool known = true;
    bool has_x = false;
    bool has_z = false;
    bool valid = true;
    std::string error;
};

enum class ValueRenderFormat { Hex, Bin, Dec };

bool parse_value_render_format(const std::string& text, ValueRenderFormat& out);
std::string value_render_format_text(ValueRenderFormat format);
ValueRenderFormat current_value_render_format();

class ScopedValueRenderFormat {
public:
    explicit ScopedValueRenderFormat(ValueRenderFormat format);
    ~ScopedValueRenderFormat();
private:
    ValueRenderFormat previous_;
};

LogicValue logic_value_from_fsdb_raw(const std::string& raw, char radix,
                                     int width_hint = 0);
LogicValue logic_value_from_bits(const std::string& bits, int width_hint = 0);
LogicValue parse_user_logic_literal(const std::string& text);

LogicJson logic_value_json(const LogicValue& value, ValueRenderFormat format);
LogicJson logic_value_json(const LogicValue& value);
std::string render_logic_value(const LogicValue& value,
                               ValueRenderFormat format);
std::string render_logic_value(const LogicValue& value);
// Re-render every logic-value JSON node (canonical scalar SV literal or
// diagnostic logic-value object) in a response tree.  Unrelated strings such
// as times, paths, expressions, and exported-file metadata are untouched.
void apply_value_render_format(LogicJson& response, ValueRenderFormat format);
// Inspect canonical LogicValue objects and compact SV literal strings in an
// action data tree.  When width information is incomplete, publish
// value_width_complete=false and width_diagnostics in data.summary.
void apply_value_width_summary(LogicJson& response);
std::string logic_value_compact_string(const LogicValue& value);
std::string logic_value_compare_key(const LogicValue& value);
bool logic_value_has_xz(const LogicValue& value);
bool fsdb_raw_has_xz_span(const char* raw, std::size_t len, char default_radix = 'h');
bool fsdb_raw_has_xz(const char* raw, char default_radix = 'h');
bool fsdb_raw_has_xz(const std::string& raw, char default_radix = 'h');

bool has_c_hex_prefix(const std::string& text);
std::string value_format_invalid_message(const std::string& value);

} // namespace xdebug_core
