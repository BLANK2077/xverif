#include "api/protocol.h"

#include "api/schema.h"
#include "core/errors.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>

namespace xcov {

namespace {

const std::string kActionTokenChars =
    "abcdefghijklmnopqrstuvwxyz"
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "0123456789"
    "._-";

std::string scalar(const nlohmann::json& value) {
    if (value.is_null()) return "null";
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_string()) return value.get<std::string>();
    if (value.is_array()) {
        std::ostringstream out;
        bool first = true;
        for (const auto& item : value) {
            if (!first) out << ",";
            out << scalar(item);
            first = false;
        }
        return out.str();
    }
    if (value.is_object()) return value.dump();
    if (value.is_number_integer()) return std::to_string(value.get<long long>());
    if (value.is_number_unsigned()) return std::to_string(value.get<unsigned long long>());
    if (value.is_number_float()) {
        return value.dump();
    }
    return value.dump();
}

nlohmann::json flatten_item(const nlohmann::json& item) {
    nlohmann::json flat = nlohmann::json::object();
    for (auto it = item.begin(); it != item.end(); ++it) {
        const std::string key = it.key();
        const nlohmann::json& value = it.value();
        if (key == "evidence" && value.is_object()) {
            for (const char* field : {"file", "line"}) {
                if (value.contains(field) && !value.at(field).is_null()) {
                    flat[field] = value.at(field);
                }
            }
        } else if ((key == "evidence_source" || key == "branch_mask" ||
                    key == "toggle_0_to_1" || key == "toggle_1_to_0") &&
                   value.is_object()) {
            for (auto nested = value.begin(); nested != value.end(); ++nested) {
                flat[key + "." + nested.key()] = nested.value();
            }
        } else if ((key == "annotations" || key == "bits") && value.is_array()) {
            flat[key + "_count"] = value.size();
        } else {
            flat[key] = value;
        }
    }
    return flat;
}

std::vector<std::string> render_table(const nlohmann::json& items,
                                      const std::string& indent) {
    std::vector<nlohmann::json> rows;
    for (const auto& item : items) {
        if (item.is_object()) rows.push_back(flatten_item(item));
    }
    if (rows.empty()) return {};
    std::vector<std::string> columns;
    for (const auto& row : rows) {
        for (auto it = row.begin(); it != row.end(); ++it) {
            if (std::find(columns.begin(), columns.end(), it.key()) == columns.end()) {
                columns.push_back(it.key());
            }
        }
    }
    // Keep semantic column order consistent with Python URG XOUT instead of
    // nlohmann::json's lexicographical key sort.
    auto column_rank = [](const std::string& key) -> std::size_t {
        static const std::vector<std::string> kOrder = {
            "name", "full_name", "scope", "metric", "type", "object_kind",
            "covergroup", "coverpoint", "cross", "bin", "assertion_kind",
            "coverage_ref", "coverage_kind", "path", "source_file",
            "csv_line", "row", "status", "validity",
            "covered", "coverable", "missing", "coverage_pct",
            "attempts", "real_successes", "all_successes", "failures", "incomplete",
            "group_count", "record_count", "before_count", "after_count",
            "before", "after", "target_count", "match_count",
            "reason", "metadata_status", "gap_id", "file", "line",
            "use_when", "do_not_use_when", "message", "error", "note",
        };
        for (std::size_t i = 0; i < kOrder.size(); ++i) {
            if (kOrder[i] == key) return i;
        }
        return kOrder.size();
    };
    std::stable_sort(columns.begin(), columns.end(),
                     [&](const std::string& a, const std::string& b) {
                         const std::size_t ra = column_rank(a);
                         const std::size_t rb = column_rank(b);
                         if (ra != rb) return ra < rb;
                         return a < b;
                     });
    std::vector<std::vector<std::string>> values;
    std::map<std::string, std::size_t> widths;
    for (const auto& column : columns) widths[column] = column.size();
    for (const auto& row : rows) {
        std::vector<std::string> cells;
        for (const auto& column : columns) {
            const std::string cell = row.contains(column) ? scalar(row.at(column)) : "";
            widths[column] = std::max(widths[column], cell.size());
            cells.push_back(cell);
        }
        values.push_back(std::move(cells));
    }
    auto line = [&](const std::vector<std::string>* cells) {
        std::ostringstream out;
        out << indent;
        for (std::size_t i = 0; i < columns.size(); ++i) {
            if (i > 0) out << "  ";
            const std::string text = cells == nullptr ? columns[i] : (*cells)[i];
            out << text;
            if (text.size() < widths[columns[i]]) {
                out << std::string(widths[columns[i]] - text.size(), ' ');
            }
        }
        std::string rendered = out.str();
        while (!rendered.empty() && rendered.back() == ' ') rendered.pop_back();
        return rendered;
    };
    std::vector<std::string> out{line(nullptr)};
    for (const auto& cells : values) out.push_back(line(&cells));
    return out;
}

const std::vector<std::string> kScopeColumns = {
    "full_name", "covered", "coverable", "missing", "coverage_pct"};
const std::vector<std::pair<std::string, std::string>> kScopeMetrics = {
    {"line", "line_pct"},
    {"toggle", "toggle_pct"},
    {"branch", "branch_pct"},
    {"condition", "condition_pct"},
    {"fsm", "fsm_pct"},
    {"assert", "assert_pct"},
    {"functional", "functional_pct"},
};

void append_kv_section(std::vector<std::string>& lines,
                       const std::string& title,
                       const nlohmann::json& obj,
                       const std::set<std::string>& skip = {}) {
    if (!obj.is_object() || obj.empty()) return;
    std::vector<std::string> body;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (skip.count(it.key()) || it.value().is_null()) continue;
        if (it.value().is_object() && it.value().empty()) continue;
        body.push_back("  " + it.key() + ": " + scalar(it.value()));
    }
    if (body.empty()) return;
    lines.push_back("");
    lines.push_back(title + ":");
    for (auto& line : body) lines.push_back(std::move(line));
}

std::string render_human_xout(const nlohmann::json& rsp,
                              const std::string& action,
                              bool /*include_envelope*/) {
    std::vector<std::string> lines;
    const bool ok = rsp.value("ok", false);
    auto safe_token = [](const std::string& value, const std::string& fallback) {
        if (value.empty()) return fallback;
        for (char ch : value) {
            if (ch == '\n' || ch == '\r' || ch == ' ' || ch == '\t' ||
                ch == '\0') return fallback;
        }
        return value;
    };
    const std::string header_action = ok ? safe_token(action, "unknown") : std::string("error");
    lines.push_back("@xcov." + header_action + ".v1");
    lines.push_back("");
    if (!ok) {
        lines.push_back("error:");
        const std::string raw_action = safe_token(action, "");
        if (!raw_action.empty() && raw_action != "error") {
            lines.push_back("  action: " + raw_action);
        }
        if (rsp.contains("error") && rsp.at("error").is_object()) {
            for (auto it = rsp.at("error").begin(); it != rsp.at("error").end(); ++it) {
                lines.push_back("  " + it.key() + ": " + scalar(it.value()));
            }
        }
    } else {
        lines.push_back("summary:");
        if (rsp.contains("summary") && rsp.at("summary").is_object()) {
            for (auto it = rsp.at("summary").begin(); it != rsp.at("summary").end(); ++it) {
                lines.push_back("  " + it.key() + ": " + scalar(it.value()));
            }
        }
        const nlohmann::json& data =
            rsp.contains("data") ? rsp.at("data") : nlohmann::json::object();
        if (data.is_object() && data.contains("session") && data.at("session").is_object()) {
            append_kv_section(lines, "session", data.at("session"), {"observability"});
        } else if (data.is_object() && data.contains("session_id")) {
            nlohmann::json closed = nlohmann::json::object();
            closed["session_id"] = data.at("session_id");
            if (data.contains("state")) closed["state"] = data.at("state");
            append_kv_section(lines, "session", closed);
        }
        if (data.is_object() && data.contains("resource_snapshot") &&
            data.at("resource_snapshot").is_object()) {
            append_kv_section(lines, "resource_snapshot", data.at("resource_snapshot"), {"vdb"});
        }
        if (data.is_object() && data.contains("cached_indexes") &&
            data.at("cached_indexes").is_object()) {
            append_kv_section(lines, "cached_indexes", data.at("cached_indexes"));
        }
        if (data.is_object() && data.contains("structured") &&
            data.at("structured").is_object()) {
            append_kv_section(lines, "structured", data.at("structured"));
        }
        if (data.is_object() && data.contains("schema") && data.at("schema").is_object()) {
            lines.push_back("");
            lines.push_back("schema:");
            lines.push_back("  json: " + data.at("schema").dump());
        }
        if (data.is_object() && data.contains("filters") && data.at("filters").is_object()) {
            lines.push_back("");
            lines.push_back("filters:");
            for (auto it = data.at("filters").begin(); it != data.at("filters").end(); ++it) {
                lines.push_back("  " + it.key() + ": " + scalar(it.value()));
            }
        }
        if (data.is_object() && data.contains("sections") && data.at("sections").is_object()) {
            lines.push_back("");
            lines.push_back("sections:");
            for (auto it = data.at("sections").begin(); it != data.at("sections").end(); ++it) {
                lines.push_back("  " + it.key() + ":");
                if (it.value().is_array()) {
                    bool all_objects = true;
                    for (const auto& item : it.value()) {
                        if (!item.is_object()) { all_objects = false; break; }
                    }
                    if (all_objects) {
                        for (const auto& line : render_table(it.value(), "    ")) {
                            lines.push_back(line);
                        }
                    } else {
                        for (const auto& item : it.value()) {
                            lines.push_back("    - " + scalar(item));
                        }
                    }
                } else {
                    lines.push_back("    " + scalar(it.value()));
                }
            }
        }
        if (data.is_object() && data.contains("items") && data.at("items").is_array() &&
            !data.at("items").empty()) {
            const nlohmann::json& items = data.at("items");
            lines.push_back("");
            lines.push_back("items:");
            bool all_objects = true;
            for (const auto& item : items) {
                if (!item.is_object()) { all_objects = false; break; }
            }
            if (all_objects) {
                if (action == "export.code_coverage") {
                    for (const auto& row : items) {
                        lines.push_back("- scope: " + scalar(row.value("scope", nlohmann::json())));
                        lines.push_back("  directory: " + scalar(row.value("directory", nlohmann::json())));
                        if (row.contains("metrics") && row.at("metrics").is_array()) {
                            std::string mtext = "[";
                            bool first_m = true;
                            for (const auto& m : row.at("metrics")) {
                                if (!first_m) mtext += ",";
                                first_m = false;
                                if (m.is_object()) {
                                    mtext += scalar(m.value("metric", nlohmann::json()));
                                } else {
                                    mtext += scalar(m);
                                }
                            }
                            mtext += "]";
                            lines.push_back("  metrics: " + mtext);
                        }
                    }
                } else if (action == "scope.summary") {
                    nlohmann::json projected = nlohmann::json::array();
                    for (const auto& row : items) {
                        nlohmann::json projected_row = nlohmann::json::object();
                        for (const auto& column : kScopeColumns) {
                            if (row.contains(column)) projected_row[column] = row.at(column);
                        }
                        projected.push_back(projected_row);
                    }
                    for (const auto& line : render_table(projected, "  ")) {
                        lines.push_back(line);
                    }
                    nlohmann::json coverage = nlohmann::json::array();
                    for (const auto& row : items) {
                        for (const auto& metric : kScopeMetrics) {
                            if (row.contains(metric.second) &&
                                !row.at(metric.second).is_null()) {
                                nlohmann::json entry = {
                                    {"metric", metric.first},
                                    {"coverage_pct", row.at(metric.second)},
                                };
                                if (items.size() > 1) {
                                    entry["full_name"] = row.value("full_name", "");
                                }
                                coverage.push_back(entry);
                            }
                        }
                    }
                    if (!coverage.empty()) {
                        lines.push_back("");
                        lines.push_back("coverage:");
                        for (const auto& line : render_table(coverage, "  ")) {
                            lines.push_back(line);
                        }
                    }
                } else {
                    for (const auto& line : render_table(items, "  ")) {
                        lines.push_back(line);
                    }
                }
            } else {
                for (const auto& item : items) {
                    lines.push_back("  - " + scalar(item));
                }
            }
        }
    }
    if (rsp.contains("warnings") && rsp.at("warnings").is_array() &&
        !rsp.at("warnings").empty()) {
        lines.push_back("");
        lines.push_back("warnings:");
        for (const auto& item : rsp.at("warnings")) {
            lines.push_back("  - " + scalar(item));
        }
    }
    while (!lines.empty() && lines.back().empty()) lines.pop_back();
    std::ostringstream out;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out << "\n";
        out << lines[i];
    }
    out << "\n";
    return out.str();
}

std::string validated_response_action(const nlohmann::json& rsp) {
    if (!rsp.is_object()) {
        throw Error("RESPONSE_SCHEMA_INVALID", "response must be an object",
                    {{"path", "$"}});
    }
    const std::string action = rsp.value("action", std::string());
    if (action.empty()) {
        throw Error("RESPONSE_SCHEMA_INVALID",
                    "response action must be a non-empty string",
                    {{"path", "$.action"}});
    }
    // dispatch() already validated the response against its schema. Re-running
    // the validator here cost ~2.5 ms per 100-row payload (half of the response
    // budget), so keep the render path validation-free.
    return action;
}

} // namespace

nlohmann::json parse_request(const std::string& text) {
    nlohmann::json req;
    try {
        req = nlohmann::json::parse(text);
    } catch (const std::exception& exc) {
        std::string message = exc.what();
        const size_t pos = message.find("parse error at ");
        if (pos != std::string::npos) message = message.substr(pos);
        const size_t last_read = message.find("last read:");
        if (last_read != std::string::npos) {
            message = message.substr(0, last_read);
            while (!message.empty() &&
                   (message.back() == ' ' || message.back() == ';'))
                message.pop_back();
        }
        long long line = 0;
        long long column = 0;
        const size_t line_pos = message.find("line ");
        if (line_pos != std::string::npos) {
            line = std::strtoll(message.c_str() + line_pos + 5, nullptr, 10);
        }
        const size_t column_pos = message.find("column ");
        if (column_pos != std::string::npos) {
            column = std::strtoll(message.c_str() + column_pos + 7, nullptr, 10);
        }
        std::string cause = message;
        const size_t colon = cause.find(": ");
        if (colon != std::string::npos) cause = cause.substr(colon + 2);
        nlohmann::json detail = {
            {"path", "$"},
            {"error_layer", "schema"},
            {"expected", "valid JSON request object"},
            {"cause", cause}};
        if (line > 0) detail["line"] = line;
        if (column > 0) detail["column"] = column;
        throw Error("INVALID_JSON", "invalid JSON request", detail);
    }
    if (!req.is_object()) {
        throw Error("SCHEMA_INVALID", "request must be a JSON object",
                    {{"path", "$"},
                     {"error_layer", "schema"},
                     {"expected", "object"},
                     {"received_type", req.is_array() ? "array" : req.type_name()}});
    }
    if (!req.contains("api_version") || !req["api_version"].is_string() ||
        req["api_version"].get<std::string>() != kApiVersion) {
        const bool missing = !req.contains("api_version");
        throw Error("API_VERSION_UNSUPPORTED", "api_version must be xcov.v1",
                    {{"path", "$.api_version"},
                     {"error_layer", "schema"},
                     {"expected", kApiVersion},
                     {"received_type", missing ? "missing" : req["api_version"].type_name()}});
    }
    validate_action_token(req.contains("action") ? req.at("action") : nlohmann::json());
    return req;
}

std::string validate_action_token(const nlohmann::json& action) {
    if (!action.is_string()) {
        throw Error("SCHEMA_INVALID",
                    "action must be a non-empty header-safe token using [A-Za-z0-9_.-]",
                    {{"path", "$.action"},
                     {"error_layer", "schema"},
                     {"expected", "non-empty action string"},
                     {"received_type", action.is_null() ? "missing" : action.type_name()}});
    }
    const std::string text = action.get<std::string>();
    if (text.empty() ||
        text.find_first_not_of(kActionTokenChars) != std::string::npos) {
        throw Error("SCHEMA_INVALID",
                    "action must be a non-empty header-safe token using [A-Za-z0-9_.-]",
                    {{"path", "$.action"}});
    }
    return text;
}

nlohmann::json normalize_request(const nlohmann::json& req) {
    nlohmann::json normalized = req;
    if (!normalized.contains("request_id")) normalized["request_id"] = "req-unknown";
    if (!normalized.contains("target")) normalized["target"] = nlohmann::json::object();
    if (!normalized.contains("args")) normalized["args"] = nlohmann::json::object();
    return normalized;
}

nlohmann::json completeness_summary(
    std::size_t total_count,
    std::size_t returned_count,
    bool response_truncated,
    bool scan_complete,
    bool analysis_complete,
    const std::vector<std::string>& truncation_scopes,
    bool include_counts) {
    nlohmann::json summary = nlohmann::json::object();
    if (include_counts) {
        summary["total_count"] = total_count;
        summary["returned_count"] = returned_count;
    }
    if (response_truncated) summary["response_truncated"] = true;
    if (!scan_complete) summary["scan_complete"] = false;
    if (!analysis_complete) summary["analysis_complete"] = false;
    if (!truncation_scopes.empty()) summary["truncation_scopes"] = truncation_scopes;
    return summary;
}

nlohmann::json ok_response(const nlohmann::json& req,
                           const nlohmann::json& summary,
                           const nlohmann::json& data,
                           const std::vector<std::string>& warnings) {
    nlohmann::json rsp = nlohmann::json::object();
    rsp["ok"] = true;
    rsp["api_version"] = kApiVersion;
    rsp["request_id"] = req.value("request_id", std::string("req-unknown"));
    rsp["action"] = req.value("action", std::string());
    rsp["summary"] = summary;
    rsp["data"] = data;
    if (!warnings.empty()) {
        rsp["warnings"] = warnings;
    }
    return rsp;
}

std::string json_dumps(const nlohmann::json& value) {
    return value.dump(-1, ' ', false, nlohmann::json::error_handler_t::strict);
}

std::string render_xout(const nlohmann::json& rsp) {
    const std::string action = validated_response_action(rsp);
    return render_human_xout(rsp, action, true);
}

std::string render_transport_xout(const nlohmann::json& rsp) {
    const std::string action = validated_response_action(rsp);
    return render_human_xout(rsp, action, false);
}

} // namespace xcov
