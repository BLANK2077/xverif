#include "api/xout_renderer.h"

#include "api/text_response_builder.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

namespace xdebug {

namespace {

bool has_scalar(const Json& object, const std::string& key) {
    return object.is_object() && object.contains(key) &&
           xdebug::is_xout_scalar_json(object[key]);
}

bool is_omitted_scalar_key(const std::string& key, const Json& value) {
    return key == "known" && value.is_boolean() && value.get<bool>();
}

bool should_emit_scalar_key(const std::string& key, const Json& value) {
    if (is_omitted_scalar_key(key, value)) return false;
    return xdebug::is_xout_scalar_json(value);
}

std::string scalar_text(const Json& object, const std::string& key) {
    if (!has_scalar(object, key)) return std::string();
    return json_to_xout_value(object[key]);
}

void emit_summary(TextResponseBuilder& out, const Json& response) {
    emit_xout_first_section(out, response);
}

void emit_warnings(TextResponseBuilder& out, const Json& response) {
    if (!response.contains("warnings") || !response["warnings"].is_array()) return;
    std::vector<std::vector<std::string>> rows;
    for (const auto& warning : response["warnings"]) {
        if (warning.is_string()) {
            rows.push_back({"warning", warning.get<std::string>()});
        } else if (warning.is_object()) {
            rows.push_back({
                scalar_text(warning, "code").empty() ? "warning" : scalar_text(warning, "code"),
                scalar_text(warning, "message").empty() ? warning.dump() : scalar_text(warning, "message")
            });
        }
    }
    if (!rows.empty()) {
        out.emit_section("warnings");
        out.emit_table({"code", "message"}, rows);
    }
}

void emit_suggestions(TextResponseBuilder& out, const Json& response) {
    if (!response.contains("suggested_next_actions") ||
        !response["suggested_next_actions"].is_array()) return;
    out.emit_section("next");
    for (const auto& item : response["suggested_next_actions"]) {
        if (item.is_string()) {
            out.emit_row({item.get<std::string>()});
        } else if (item.is_object()) {
            std::string action = scalar_text(item, "action");
            std::string reason = scalar_text(item, "reason");
            if (action.empty()) action = item.dump();
            out.emit_row({action, reason});
        }
    }
}

void emit_advisories_section(TextResponseBuilder& out,
                             const std::string& title,
                             const Json& advisories) {
    if (!advisories.is_array() || advisories.empty()) return;
    out.emit_section(title);
    bool all_objects = true;
    for (const auto& item : advisories) {
        if (!item.is_object()) {
            all_objects = false;
            break;
        }
    }
    if (all_objects) {
        out.emit_json_table(advisories, static_cast<int>(advisories.size()));
        return;
    }
    for (const auto& item : advisories) {
        if (item.is_string()) {
            out.emit_row({item.get<std::string>()});
        } else {
            out.emit_row({json_to_xout_value(item)});
        }
    }
}

void emit_advisories(TextResponseBuilder& out, const Json& response) {
    if (!response.contains("advisories")) return;
    emit_advisories_section(out, "advisories", response["advisories"]);
}

void emit_common_blocks(TextResponseBuilder& out, const Json& response) {
    const Json data = response.value("data", Json::object());
    if (!data.is_object() || !data.contains("common_blocks") ||
        !data["common_blocks"].is_array() || data["common_blocks"].empty()) {
        return;
    }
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
}

void render_data_value(TextResponseBuilder& out, const std::string& key,
                       const Json& value) {
    if (should_emit_scalar_key(key, value)) {
        out.emit_kv(key, value);
    } else if (value.is_array() && value.empty()) {
        out.emit_kv(key, "[empty]");
    } else if (value.is_array() && !value.empty() &&
               xdebug::is_xout_scalar_json(value[0])) {
        out.emit_section(key);
        for (const auto& item : value)
            out.emit_row({json_to_xout_value(item)});
    } else if (value.is_array() && !value.empty() && value[0].is_object()) {
        out.emit_section(key);
        out.emit_json_table(value, static_cast<int>(value.size()));
    } else if (value.is_object()) {
        bool all_scalar_values = !value.empty();
        bool has_non_identifier_key = false;
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!is_xout_scalar_json(it.value())) {
                all_scalar_values = false;
                break;
            }
            if (sanitize_xout_key(it.key()) != it.key()) {
                has_non_identifier_key = true;
            }
        }
        if (all_scalar_values && has_non_identifier_key) {
            const bool is_groups =
                key == "groups" ||
                (key.size() > 7 && key.compare(key.size() - 7, 7, ".groups") == 0);
            out.emit_section(key);
            std::vector<std::vector<std::string>> rows;
            rows.reserve(value.size());
            for (auto it = value.begin(); it != value.end(); ++it) {
                rows.push_back({sanitize_xout_value(it.key()),
                                json_to_xout_value(it.value())});
            }
            out.emit_table(
                is_groups ? std::vector<std::string>{"group", "count"}
                          : std::vector<std::string>{"key", "value"},
                rows);
            return;
        }
        bool has_direct_fields = false;
        for (auto it = value.begin(); it != value.end(); ++it) {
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
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (is_omitted_scalar_key(it.key(), it.value()) ||
                should_emit_scalar_key(it.key(), it.value()) ||
                (it.value().is_array() && it.value().empty())) continue;
            render_data_value(out, key + "." + it.key(), it.value());
        }
    }
}

void render_generic(TextResponseBuilder& out, const Json& response) {
    emit_summary(out, response);
    static const Json kEmptyObj = Json::object();
    const Json& data = (response.contains("data") && response["data"].is_object())
        ? response["data"] : kEmptyObj;
    const bool is_batch_results =
        data.is_object() && data.contains("results") && data["results"].is_array() &&
        !data["results"].empty() && data["results"][0].is_object() &&
        data["results"][0].contains("action");
    bool has_result_error = false;
    if (is_batch_results) {
        for (const auto& item : data["results"]) {
            if (item.is_object() && item.contains("ok") &&
                item["ok"].is_boolean() && !item["ok"].get<bool>()) {
                has_result_error = true;
                break;
            }
        }
    }
    if (is_batch_results) {
        const Json& results = data["results"];
        out.emit_section("results");
        std::vector<std::vector<std::string>> rows;
        for (std::size_t index = 0; index < results.size(); ++index) {
            const Json& item = results[index];
            if (has_result_error) {
                const Json error = item.is_object()
                    ? item.value("error", Json()) : Json();
                rows.push_back({
                    std::to_string(index),
                    item.is_object() && item.value("ok", false) ? "true" : "false",
                    scalar_text(item, "action"),
                    error.is_object() ? scalar_text(error, "code") : std::string(),
                    error.is_object() ? scalar_text(error, "invalid_arg") : std::string(),
                    error.is_object() ? scalar_text(error, "expected") : std::string(),
                });
            } else {
                rows.push_back({
                    std::to_string(index),
                    item.is_object() && item.value("ok", false) ? "true" : "false",
                    scalar_text(item, "action"),
                });
            }
        }
        if (has_result_error) {
            out.emit_table({"index", "ok", "action", "error_code", "invalid_arg", "expected"}, rows);
        } else {
            out.emit_table({"index", "ok", "action"}, rows);
        }
        for (std::size_t index = 0; index < results.size(); ++index) {
            const Json& item = results[index];
            if (!item.is_object()) continue;
            const std::string prefix = "result[" + std::to_string(index) + "]";
            if (item.value("ok", false)) {
                out.emit_section(prefix);
                if (item.contains("action")) out.emit_kv("action", item["action"]);
                const Json& child_summary =
                    (item.contains("summary") && item["summary"].is_object())
                        ? item["summary"] : kEmptyObj;
                if (!child_summary.empty()) {
                    emit_xout_summary_fields(out, child_summary);
                }
                const Json& child_data =
                    (item.contains("data") && item["data"].is_object())
                        ? item["data"] : kEmptyObj;
                if (!child_data.empty()) {
                    for (auto it = child_data.begin(); it != child_data.end(); ++it) {
                        if (it.key() == "common_blocks" || it.key() == "summary" ||
                            is_omitted_scalar_key(it.key(), it.value())) continue;
                        if (should_emit_scalar_key(it.key(), it.value())) {
                            out.emit_kv(it.key(), it.value());
                        }
                    }
                    for (auto it = child_data.begin(); it != child_data.end(); ++it) {
                        if (it.key() == "common_blocks" || it.key() == "summary" ||
                            is_omitted_scalar_key(it.key(), it.value()) ||
                            should_emit_scalar_key(it.key(), it.value())) continue;
                        render_data_value(
                            out, prefix + "." + it.key(),
                            it.value());
                    }
                    if (child_data.contains("common_blocks") &&
                        child_data["common_blocks"].is_array() &&
                        !child_data["common_blocks"].empty()) {
                        out.emit_section(prefix + ".common_blocks");
                        for (const auto& cb : child_data["common_blocks"]) {
                            if (!cb.is_object()) continue;
                            std::string msg = scalar_text(cb, "message");
                            std::string file = scalar_text(cb, "file");
                            std::string card = scalar_text(cb, "card");
                            if (!msg.empty()) out.emit_row({msg});
                            if (!file.empty()) out.emit_kv("file", file);
                            if (!card.empty()) out.emit_kv("card", card);
                        }
                    }
                }
                if (item.contains("findings") && item["findings"].is_array() &&
                    !item["findings"].empty()) {
                    render_data_value(out, prefix + ".findings", item["findings"]);
                }
                if (item.contains("warnings") && item["warnings"].is_array() &&
                    !item["warnings"].empty()) {
                    std::vector<std::vector<std::string>> wrows;
                    for (const auto& warning : item["warnings"]) {
                        if (warning.is_string()) {
                            wrows.push_back({"warning", warning.get<std::string>()});
                        } else if (warning.is_object()) {
                            wrows.push_back({
                                scalar_text(warning, "code").empty() ? "warning" : scalar_text(warning, "code"),
                                scalar_text(warning, "message").empty() ? warning.dump() : scalar_text(warning, "message")
                            });
                        }
                    }
                    if (!wrows.empty()) {
                        out.emit_section(prefix + ".warnings");
                        out.emit_table({"code", "message"}, wrows);
                    }
                }
                if (item.contains("advisories") && item["advisories"].is_array() &&
                    !item["advisories"].empty()) {
                    emit_advisories_section(
                        out, prefix + ".advisories", item["advisories"]);
                }
                if (item.contains("suggested_next_actions") &&
                    item["suggested_next_actions"].is_array() &&
                    !item["suggested_next_actions"].empty()) {
                    out.emit_section(prefix + ".next");
                    for (const auto& next : item["suggested_next_actions"]) {
                        if (next.is_string()) out.emit_row({next.get<std::string>()});
                        else if (next.is_object()) {
                            std::string act = scalar_text(next, "action");
                            std::string reason = scalar_text(next, "reason");
                            out.emit_row({act.empty() ? next.dump() : act, reason});
                        }
                    }
                }
                continue;
            }
            Json error = item.value("error", Json());
            if (!error.is_object()) continue;
            const std::string err_prefix = "error[" + std::to_string(index) + "]";
            out.emit_section(err_prefix);
            out.emit_error(error);
            if (error.contains("validation_issues") &&
                error["validation_issues"].is_array() &&
                !error["validation_issues"].empty()) {
                const Json& issues = error["validation_issues"];
                const std::size_t rendered = std::min<size_t>(5, issues.size());
                out.emit_section(err_prefix + ".validation_issues");
                const unsigned long long total_issues =
                    error.contains("issue_count") && error["issue_count"].is_number_unsigned()
                        ? error["issue_count"].get<unsigned long long>()
                        : static_cast<unsigned long long>(issues.size());
                out.emit_kv("issue_count", Json(total_issues));
                const bool truncated =
                    error.contains("issues_truncated") &&
                            error["issues_truncated"].is_boolean()
                        ? error["issues_truncated"].get<bool>()
                        : rendered < issues.size();
                out.emit_kv("issues_truncated", truncated);
                std::vector<std::vector<std::string>> issue_rows;
                for (std::size_t i = 0; i < rendered; ++i) {
                    issue_rows.push_back({scalar_text(issues[i], "path"),
                                          scalar_text(issues[i], "message")});
                }
                out.emit_table({"path", "message"}, issue_rows);
            }
            if (error.contains("candidates") && error["candidates"].is_array() &&
                !error["candidates"].empty()) {
                out.emit_section(err_prefix + ".candidates");
                for (const auto& cand : error["candidates"])
                    out.emit_row({json_to_xout_value(cand)});
            }
            if (error.contains("suggested_actions") &&
                error["suggested_actions"].is_array() &&
                !error["suggested_actions"].empty()) {
                out.emit_section(err_prefix + ".next");
                for (const auto& sug : error["suggested_actions"])
                    out.emit_row({json_to_xout_value(sug)});
            }
        }
        return;
    }
    if (data.is_object() && !data.empty()) {
        bool emitted_top_scalar = false;
        for (auto it = data.begin(); it != data.end(); ++it) {
            if (it.key() == "common_blocks" ||
                is_omitted_scalar_key(it.key(), it.value())) continue;
            if (should_emit_scalar_key(it.key(), it.value()) ||
                (it.value().is_array() && it.value().empty())) {
                if (!emitted_top_scalar) out.emit_section("data");
                render_data_value(out, it.key(), it.value());
                emitted_top_scalar = true;
            }
        }
        for (auto it = data.begin(); it != data.end(); ++it) {
            if (it.key() == "common_blocks" ||
                is_omitted_scalar_key(it.key(), it.value())) continue;
            if (should_emit_scalar_key(it.key(), it.value()) ||
                (it.value().is_array() && it.value().empty())) continue;
            render_data_value(out, it.key(), it.value());
        }
    }
    if (response.contains("findings") && response["findings"].is_array() &&
        !response["findings"].empty()) {
        render_data_value(out, "findings", response["findings"]);
    }
}

} // namespace

std::string render_xout_response(const Json& response,
                                 const std::string& handler_xout) {
    if (response.value("ok", false) && !handler_xout.empty()) {
        std::string text = handler_xout;
        while (!text.empty() && text.back() == '\n') text.pop_back();
        text.push_back('\n');
        return text;
    }
    if (response.value("ok", false) && response.contains("text") &&
        response["text"].is_string()) {
        std::string text = response["text"].get<std::string>();
        while (!text.empty() && text.back() == '\n') text.pop_back();
        text.push_back('\n');
        return text;
    }

    const bool ok = response.value("ok", false);
    const std::string action =
        ok ? response.value("action", std::string("unknown")) : std::string("error");
    TextResponseBuilder out("xdebug");
    out.emit_header(action);

    if (!ok) {
        if (response.contains("action")) out.emit_kv("action", response["action"]);
        if (response.contains("error")) out.emit_error(response["error"]);
        if (response.contains("summary") && response["summary"].is_object() &&
            !response["summary"].empty()) {
            Json details = Json::object();
            const Json error = response.value("error", Json::object());
            const Json data = response.value("data", Json::object());
            for (auto it = response["summary"].begin(); it != response["summary"].end(); ++it) {
                if (it.key() == "status" || it.key() == "error_code") continue;
                if (error.is_object() && error.contains(it.key()) && error[it.key()] == it.value()) continue;
                if (data.is_object() && data.contains(it.key()) && data[it.key()] == it.value()) continue;
                details[it.key()] = it.value();
            }
            if (!details.empty()) {
                out.emit_section("failure_summary");
                for (auto it = details.begin(); it != details.end(); ++it) {
                    render_data_value(out, it.key(), it.value());
                }
            }
        }
        if (response.contains("error") && response["error"].is_object()) {
            const Json& error = response["error"];
            if (error.contains("validation_issues") &&
                error["validation_issues"].is_array()) {
                const Json& issues = error["validation_issues"];
                const size_t rendered = std::min<size_t>(5, issues.size());
                out.emit_section("validation_issues");
                const unsigned long long total_issues =
                    error.contains("issue_count") && error["issue_count"].is_number_unsigned()
                        ? error["issue_count"].get<unsigned long long>()
                        : static_cast<unsigned long long>(issues.size());
                out.emit_kv("issue_count", Json(total_issues));
                const bool truncated =
                    error.contains("issues_truncated") &&
                            error["issues_truncated"].is_boolean()
                        ? error["issues_truncated"].get<bool>()
                        : rendered < issues.size();
                out.emit_kv("issues_truncated", truncated);
                std::vector<std::vector<std::string>> rows;
                rows.reserve(rendered);
                for (size_t i = 0; i < rendered; ++i) {
                    rows.push_back({scalar_text(issues[i], "path"),
                                    scalar_text(issues[i], "message")});
                }
                out.emit_table({"path", "message"}, rows);
            }
            if (error.contains("candidates") && error["candidates"].is_array()) {
                out.emit_section("candidates");
                for (const auto& item : error["candidates"])
                    out.emit_row({json_to_xout_value(item)});
            }
            if (error.contains("suggested_actions") && error["suggested_actions"].is_array()) {
                out.emit_section("next");
                for (const auto& item : error["suggested_actions"])
                    out.emit_row({json_to_xout_value(item)});
            }
        }
        return out.str();
    }

    render_generic(out, response);
    emit_warnings(out, response);
    emit_advisories(out, response);
    emit_suggestions(out, response);
    emit_common_blocks(out, response);
    return out.str();
}

std::string render_xout_response(const Json& response) {
    return render_xout_response(response, std::string());
}

std::string render_xout_transport_payload(const Json& response,
                                          const std::string& handler_xout) {
    return render_xout_response(response, handler_xout);
}

std::string render_xout_transport_payload(const Json& response) {
    return render_xout_response(response);
}

} // namespace xdebug
