#include "engine_action_handler.h"

#include "core/diagnostic_error.h"
#include "waveform/cache/analysis_repository.h"
#include "../../api/text_response_builder.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <vector>

namespace xdebug_design {

namespace {

bool is_omitted_scalar_key(const std::string& key, const Json& value) {
    return key == "known" && value.is_boolean() && value.get<bool>();
}

bool should_emit_scalar_key(const std::string& key, const Json& value) {
    if (is_omitted_scalar_key(key, value)) return false;
    return xdebug::is_xout_scalar_json(value);
}

std::string scalar_text(const Json& object, const char* key) {
    if (!object.is_object() || !object.contains(key)) return std::string();
    const Json& value = object[key];
    if (!xdebug::is_xout_scalar_json(value)) return std::string();
    return xdebug::json_to_xout_value(value);
}

std::string lowercase(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool contains_text(const std::string& haystack, const char* needle) {
    return haystack.find(needle) != std::string::npos;
}

std::string canonical_code_prefix(const std::string& message) {
    const size_t colon = message.find(':');
    if (colon == std::string::npos || colon == 0) return "";
    for (size_t index = 0; index < colon; ++index) {
        const unsigned char character =
            static_cast<unsigned char>(message[index]);
        if ((character < 'A' || character > 'Z') &&
            (character < '0' || character > '9') && character != '_') {
            return "";
        }
    }
    return message.substr(0, colon);
}

std::string code_for_handler_message(const std::string& message) {
    const std::string explicit_code = canonical_code_prefix(message);
    if (!explicit_code.empty()) return explicit_code;
    std::string lower = lowercase(message);
    if (contains_text(lower, "value_not_available") ||
        contains_text(lower, "value not available")) {
        return "VALUE_NOT_AVAILABLE";
    }
    if (contains_text(lower, "clock") && contains_text(lower, "not found")) {
        return "CLOCK_NOT_FOUND";
    }
    if (contains_text(lower, "signal not found") ||
        contains_text(lower, "failed to read value for signal")) {
        return "SIGNAL_NOT_FOUND";
    }
    if (contains_text(lower, "config not found") ||
        contains_text(lower, "configuration not found")) {
        return "CONFIG_NOT_FOUND";
    }
    if (contains_text(lower, "list not found")) return "LIST_NOT_FOUND";
    if (contains_text(lower, "file not found") ||
        contains_text(lower, "no such file")) {
        return "FILE_NOT_FOUND";
    }
    if (contains_text(lower, "requires") ||
        contains_text(lower, "must ") ||
        contains_text(lower, "invalid") ||
        contains_text(lower, "unsupported") ||
        contains_text(lower, "unknown")) {
        return "INVALID_ARGUMENT";
    }
    return "PRECONDITION_FAILED";
}

} // namespace

Json make_handler_error(const std::string& code, const std::string& message) {
    return make_handler_error(code, message, Json::object());
}

Json make_handler_error(const std::string& code, const std::string& message,
                        const Json& details) {
    Json error = xdebug_core::DiagnosticErrorBuilder::handler(code, message).to_json();
    if (details.is_object()) {
        for (auto it = details.begin(); it != details.end(); ++it) {
            error[it.key()] = it.value();
        }
    }
    return Json{{"error", error}};
}

Json make_handler_error_from_message(const std::string& message) {
    const std::string explicit_code = canonical_code_prefix(message);
    std::string clean_message = message;
    if (!explicit_code.empty()) {
        size_t begin = explicit_code.size() + 1;
        while (begin < message.size() &&
               std::isspace(static_cast<unsigned char>(message[begin]))) {
            ++begin;
        }
        clean_message = message.substr(begin);
    }
    const std::string code =
        explicit_code.empty() ? code_for_handler_message(message) : explicit_code;
    Json details = Json::object();
    const size_t arg_pos = clean_message.find("args.");
    if (arg_pos != std::string::npos) {
        size_t end = arg_pos;
        while (end < clean_message.size()) {
            const char ch = clean_message[end];
            if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' ||
                  ch == '.' || ch == '[' || ch == ']'))
                break;
            ++end;
        }
        std::string invalid = clean_message.substr(arg_pos, end - arg_pos);
        if (!invalid.empty()) {
            details["invalid_arg"] = invalid;
            details["expected"] = "valid value for " + invalid;
        }
    } else if (code == "CLOCK_NOT_FOUND") {
        details["invalid_arg"] = "args.clock";
        details["expected"] = "existing clock signal path";
    } else if (code == "SIGNAL_NOT_FOUND") {
        details["invalid_arg"] = "args.signal";
        details["expected"] = "existing signal path";
    } else if (code == "CONFIG_NOT_FOUND") {
        details["invalid_arg"] = "args.name";
        details["expected"] = "name of a previously loaded config";
    } else if (code == "CURSOR_NOT_FOUND") {
        details["invalid_arg"] = "args.name";
        details["expected"] = "existing cursor name";
        details["missing_resource"] = "cursor";
        const std::string marker = "cursor not found: ";
        const size_t pos = clean_message.find(marker);
        if (pos != std::string::npos)
            details["missing_name"] = clean_message.substr(pos + marker.size());
        details["next_actions"] = Json::array({
            "Call waveform.cursor.list to inspect saved cursor names.",
            "Call waveform.cursor.set to create a cursor with this name."});
    } else if (clean_message.find("cursor name contains unsupported") !=
               std::string::npos) {
        details["invalid_arg"] = "args.name";
        details["expected"] = "cursor name using only ASCII letters, digits, '_', '-', or '.'";
        details["next_actions"] = Json::array({
            "Use a non-empty cursor name matching ^[A-Za-z0-9_.-]+$."});
    }
    return make_handler_error(code, clean_message, details);
}

Json make_analysis_cache_error(
    const xdebug_waveform::AnalysisCacheError& error) {
    Json next_actions = Json::array();
    for (const std::string& suggestion : error.suggestions)
        next_actions.push_back(suggestion);
    return make_handler_error(
        error.code.empty() ? "ANALYSIS_BUILD_FAILED" : error.code,
        error.message.empty() ? "analysis build failed" : error.message,
        {{"recoverable", error.recoverable},
         {"current_estimated_bytes", error.current_estimated_bytes},
         {"hard_max_bytes", error.hard_max_bytes},
         {"protocol", error.protocol},
         {"key_summary", error.key_summary},
         {"next_actions", next_actions}});
}

std::string append_common_blocks_xout(std::string text, const Json& response) {
    const Json data = response.value("data", Json::object());
    if (!data.is_object() || !data.contains("common_blocks") ||
        !data["common_blocks"].is_array() || data["common_blocks"].empty()) {
        return text;
    }
    xdebug::TextResponseBuilder out("xdebug");
    out.emit_section("common_blocks");
    for (const auto& item : data["common_blocks"]) {
        if (!item.is_object()) continue;
        std::string message = scalar_text(item, "message");
        std::string file = scalar_text(item, "file");
        std::string card = scalar_text(item, "card");
        if (!message.empty()) out.emit_row({message});
        if (!file.empty()) out.emit_kv("file", file);
        if (!card.empty()) out.emit_kv("card", card);
    }
    std::string addition = out.str();
    if (addition == "\n") return text;
    if (!text.empty() && text.back() != '\n') text.push_back('\n');
    if (!text.empty()) text.push_back('\n');
    text += addition;
    return text;
}

Json project_xout_summary_fields(
    const Json& summary, std::initializer_list<const char*> keys) {
    Json projected = Json::object();
    if (!summary.is_object()) return projected;
    for (const char* key : keys) {
        if (summary.contains(key)) projected[key] = summary[key];
    }
    return projected;
}

Json project_xout_summary_fields_with_nonzero(
    const Json& summary,
    std::initializer_list<const char*> always_keys,
    std::initializer_list<const char*> nonzero_keys) {
    Json projected = project_xout_summary_fields(summary, always_keys);
    if (!summary.is_object()) return projected;
    for (const char* key : nonzero_keys) {
        if (!summary.contains(key)) continue;
        const Json& val = summary[key];
        bool is_nonzero = false;
        if (val.is_number_integer()) is_nonzero = val.get<long long>() > 0;
        else if (val.is_number_unsigned()) is_nonzero = val.get<unsigned long long>() > 0;
        else if (val.is_number_float()) is_nonzero = val.get<double>() > 0.0;
        if (is_nonzero) projected[key] = val;
    }
    return projected;
}

// Helper: recursively render a JSON value.
static void render_data_value(xdebug::TextResponseBuilder& out,
                              const std::string& key, const Json& val) {
    if (should_emit_scalar_key(key, val)) {
        out.emit_kv(key, val);
    } else if (val.is_array() && val.empty()) {
        out.emit_kv(key, "[empty]");
    } else if (val.is_array() && val.size() > 0 &&
               xdebug::is_xout_scalar_json(val[0])) {
        out.emit_section(key);
        for (const auto& item : val)
            out.emit_row({xdebug::json_to_xout_value(item)});
    } else if (val.is_array() && val.size() > 0 && val[0].is_object()) {
        out.emit_section(key);
        out.emit_json_table(val, static_cast<int>(val.size()));
    } else if (val.is_object()) {
        // Dynamic maps whose keys contain characters mangled by
        // sanitize_xout_key (e.g. "vld=1'h1", "a=1'h1|b=1'h0") are rendered
        // as a 2-column value table so keys are preserved verbatim.
        bool all_scalar_values = !val.empty();
        bool has_non_identifier_key = false;
        for (auto it = val.begin(); it != val.end(); ++it) {
            if (!xdebug::is_xout_scalar_json(it.value())) {
                all_scalar_values = false;
                break;
            }
            if (xdebug::sanitize_xout_key(it.key()) != it.key()) {
                has_non_identifier_key = true;
            }
        }
        if (all_scalar_values && has_non_identifier_key) {
            const bool is_groups =
                key == "groups" ||
                (key.size() > 7 && key.compare(key.size() - 7, 7, ".groups") == 0);
            out.emit_section(key);
            std::vector<std::vector<std::string>> rows;
            rows.reserve(val.size());
            for (auto it = val.begin(); it != val.end(); ++it) {
                rows.push_back({xdebug::sanitize_xout_value(it.key()),
                                xdebug::json_to_xout_value(it.value())});
            }
            out.emit_table(
                is_groups ? std::vector<std::string>{"group", "count"}
                          : std::vector<std::string>{"key", "value"},
                rows);
            return;
        }
        bool has_direct_fields = false;
        for (auto it = val.begin(); it != val.end(); ++it) {
            if (is_omitted_scalar_key(it.key(), it.value())) continue;
            if (should_emit_scalar_key(it.key(), it.value()) ||
                (it.value().is_array() && it.value().empty())) {
                if (!has_direct_fields) out.emit_section(key);
                if (should_emit_scalar_key(it.key(), it.value()))
                    out.emit_kv(it.key(), it.value());
                else
                    out.emit_kv(it.key(), "[empty]");
                has_direct_fields = true;
            }
        }
        for (auto it = val.begin(); it != val.end(); ++it) {
            if (is_omitted_scalar_key(it.key(), it.value()) ||
                should_emit_scalar_key(it.key(), it.value()) ||
                (it.value().is_array() && it.value().empty())) continue;
            render_data_value(out, key + "." + it.key(), it.value());
        }
    }
}

namespace {

void emit_derived_finding_summary(xdebug::TextResponseBuilder& out,
                                  const Json& summary,
                                  const Json& data) {
    const auto findings_it = data.find("findings");
    if (findings_it == data.end() || !findings_it->is_array() ||
        findings_it->empty()) {
        return;
    }
    const Json& findings = *findings_it;
    if (!summary.contains("finding_count")) {
        auto is_nonneg_int = [](const Json& v) {
            return v.is_number_unsigned() ||
                   (v.is_number_integer() && v.get<long long>() >= 0);
        };
        Json effective_count(findings.size());
        if (summary.contains("total_count") &&
            is_nonneg_int(summary["total_count"]) &&
            summary.contains("returned_count") &&
            is_nonneg_int(summary["returned_count"]) &&
            summary["returned_count"].get<std::size_t>() == findings.size()) {
            effective_count = summary["total_count"];
        }
        out.emit_kv("finding_count", effective_count);
    }
    if (!summary.contains("highest_severity")) {
        std::string highest;
        for (const char* severity : {"error", "warning", "info"}) {
            for (const auto& finding : findings) {
                if (finding.is_object() &&
                    finding.value("severity", std::string()) == severity) {
                    highest = severity;
                    break;
                }
            }
            if (!highest.empty()) break;
        }
        if (!highest.empty()) out.emit_kv("highest_severity", highest);
    }
}

void emit_trailing_response_sections(xdebug::TextResponseBuilder& out,
                                     const Json& response,
                                     const Json& data) {
    // ── findings ──
    if (response.contains("findings") && response["findings"].is_array() &&
        !response["findings"].empty()) {
        render_data_value(out, "findings", response["findings"]);
    }

    // ── warnings ── render top-level or not-yet-promoted data.warnings
    const Json* warnings_ptr = nullptr;
    if (response.contains("warnings") && response["warnings"].is_array() &&
        !response["warnings"].empty()) {
        warnings_ptr = &response["warnings"];
    } else if (data.is_object() && data.contains("warnings") &&
               data["warnings"].is_array() && !data["warnings"].empty()) {
        warnings_ptr = &data["warnings"];
    }
    if (warnings_ptr != nullptr) {
        out.emit_section("warnings");
        std::vector<std::vector<std::string>> rows;
        for (const auto& item : *warnings_ptr) {
            if (item.is_object()) {
                rows.push_back({scalar_text(item, "code"), scalar_text(item, "message")});
            } else {
                rows.push_back({std::string(), xdebug::json_to_xout_value(item)});
            }
        }
        out.emit_table({"code", "message"}, rows);
    }

    // ── advisories ──
    const Json* advisories_ptr = nullptr;
    if (response.contains("advisories") && response["advisories"].is_array() &&
        !response["advisories"].empty()) {
        advisories_ptr = &response["advisories"];
    } else if (data.is_object() && data.contains("advisories") &&
               data["advisories"].is_array() && !data["advisories"].empty()) {
        advisories_ptr = &data["advisories"];
    }
    if (advisories_ptr != nullptr) {
        out.emit_section("advisories");
        bool all_objects = true;
        for (const auto& item : *advisories_ptr) {
            if (!item.is_object()) { all_objects = false; break; }
        }
        if (all_objects) {
            out.emit_json_table(*advisories_ptr,
                                static_cast<int>(advisories_ptr->size()));
        } else {
            for (const auto& item : *advisories_ptr) {
                out.emit_row({xdebug::json_to_xout_value(item)});
            }
        }
    }

    // ── suggested_next_actions ──
    const Json* next_ptr = nullptr;
    if (response.contains("suggested_next_actions") &&
        response["suggested_next_actions"].is_array() &&
        !response["suggested_next_actions"].empty()) {
        next_ptr = &response["suggested_next_actions"];
    } else if (data.is_object() && data.contains("suggested_next_actions") &&
               data["suggested_next_actions"].is_array() &&
               !data["suggested_next_actions"].empty()) {
        next_ptr = &data["suggested_next_actions"];
    }
    if (next_ptr != nullptr) {
        out.emit_section("next");
        for (const auto& item : *next_ptr) {
            if (item.is_object()) {
                out.emit_row({scalar_text(item, "action"), scalar_text(item, "reason")});
            } else {
                out.emit_row({xdebug::json_to_xout_value(item)});
            }
        }
    }
}

} // namespace

std::string EngineActionHandler::render_xout(const Json& response) const {
    xdebug::TextResponseBuilder out("xdebug");
    out.emit_header(action_name());

    static const Json kEmptyObj = Json::object();
    const Json& raw_summary =
        (response.contains("summary") && response["summary"].is_object())
            ? response["summary"] : kEmptyObj;
    const Json& data =
        (response.contains("data") && response["data"].is_object())
            ? response["data"] : kEmptyObj;

    // ── summary ── avoid deep-copying `response["data"]` just to project summary.
    const bool show_summary = include_xout_summary(response);
    if (show_summary) {
        const Json projected = project_xout_summary(raw_summary);
        xdebug::emit_xout_summary(out, projected);
        emit_derived_finding_summary(out, projected, data);
    }

    // ── data ── two-pass so top-level scalars stay under data: instead of bleeding
    // into a preceding nested section such as sampling.effective:.
    // When summary is intentionally omitted (e.g. stream.describe, *.config.list),
    // keep the primary nested object section first and defer empty arrays so a
    // synthetic `data: issues: [empty]` block does not displace `config:`.
    if (data.is_object() && !data.empty()) {
        const bool hoist_empty_arrays = show_summary;
        bool emitted_top_scalar = false;
        for (auto it = data.begin(); it != data.end(); ++it) {
            if (it.key() == "summary" || it.key() == "common_blocks" ||
                it.key() == "warnings" || it.key() == "advisories" ||
                it.key() == "suggested_next_actions") {
                continue;
            }
            const bool is_empty_array =
                it.value().is_array() && it.value().empty();
            if (should_emit_scalar_key(it.key(), it.value()) ||
                (hoist_empty_arrays && is_empty_array)) {
                if (!emitted_top_scalar) out.emit_section("data");
                render_data_value(out, it.key(), it.value());
                emitted_top_scalar = true;
            }
        }
        for (auto it = data.begin(); it != data.end(); ++it) {
            if (it.key() == "summary" || it.key() == "common_blocks" ||
                it.key() == "warnings" || it.key() == "advisories" ||
                it.key() == "suggested_next_actions") {
                continue;
            }
            if (is_omitted_scalar_key(it.key(), it.value()) ||
                should_emit_scalar_key(it.key(), it.value()) ||
                (it.value().is_array() && it.value().empty())) {
                continue;
            }
            render_data_value(out, it.key(), it.value());
        }
        if (!hoist_empty_arrays) {
            bool emitted_deferred_empty = false;
            for (auto it = data.begin(); it != data.end(); ++it) {
                if (it.key() == "summary" || it.key() == "common_blocks" ||
                    it.key() == "warnings" || it.key() == "advisories" ||
                    it.key() == "suggested_next_actions") {
                    continue;
                }
                if (it.value().is_array() && it.value().empty()) {
                    if (!emitted_deferred_empty) out.emit_section("data");
                    render_data_value(out, it.key(), it.value());
                    emitted_deferred_empty = true;
                }
            }
        }
    }

    emit_trailing_response_sections(out, response, data);
    return append_common_blocks_xout(out.str(), response);
}

std::string render_tabular_xout(const std::string& action,
                                const Json& response) {
    xdebug::TextResponseBuilder out("xdebug");
    out.emit_header(action);
    const Json data = response.value("data", Json::object());
    const Json summary = response.contains("summary")
        ? response["summary"] : data.value("summary", Json::object());
    xdebug::emit_xout_summary(out, summary);
    emit_derived_finding_summary(out, summary, data);
    if (data.is_object()) {
        // Isolate top-level scalar metadata (e.g. hint:) into its own section
        // so scalars never bleed into a preceding rows:/packets: table.
        bool emitted_top_scalar = false;
        for (auto it = data.begin(); it != data.end(); ++it) {
            if (it.key() == "summary" || it.key() == "common_blocks" ||
                it.key() == "warnings" || it.key() == "advisories" ||
                it.key() == "suggested_next_actions") {
                continue;
            }
            if (should_emit_scalar_key(it.key(), it.value())) {
                if (!emitted_top_scalar) out.emit_section("data");
                render_data_value(out, it.key(), it.value());
                emitted_top_scalar = true;
            }
        }
        for (auto it = data.begin(); it != data.end(); ++it) {
            if (it.key() == "summary" || it.key() == "common_blocks" ||
                it.key() == "warnings" || it.key() == "advisories" ||
                it.key() == "suggested_next_actions") {
                continue;
            }
            if (is_omitted_scalar_key(it.key(), it.value()) ||
                should_emit_scalar_key(it.key(), it.value())) {
                continue;
            }
            if (it.value().is_array()) {
                if (it.value().empty()) continue;
                out.emit_section(it.key());
                bool all_objects = true;
                for (const auto& item : it.value()) {
                    all_objects = all_objects && item.is_object();
                }
                if (all_objects) {
                    out.emit_json_table(
                        it.value(), static_cast<int>(it.value().size()));
                } else {
                    for (const auto& item : it.value()) {
                        out.emit_row({xdebug::json_to_xout_value(item)});
                    }
                }
            } else {
                render_data_value(out, it.key(), it.value());
            }
        }
    }
    emit_trailing_response_sections(out, response, data);
    return append_common_blocks_xout(out.str(), response);
}

} // namespace xdebug_design
