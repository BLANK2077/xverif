#include "api/request_parser.h"
#include "api/response.h"
#include "core/diagnostic_error.h"

#include <algorithm>
#include <set>
#include <vector>

namespace xdebug {

bool parse_request_text(const std::string& text, Json& request, std::string& error) {
    try {
        request = Json::parse(text);
    } catch (const std::exception& e) {
        error = clean_json_parse_message(e.what());
        return false;
    }
    if (!request.is_object()) {
        error = "request must be a JSON object";
        return false;
    }
    return true;
}

bool validate_request(const Json& request, std::string& action, std::string& error) {
    Json envelope_error = public_envelope_error(request);
    if (!envelope_error.is_null()) {
        error = envelope_error.value("message", std::string("invalid request"));
        action = request_action_name(request);
        return false;
    }
    action = request_action_name(request);
    return true;
}

std::string request_action_name(const Json& request) {
    if (request.is_object() && request.contains("action") &&
        request["action"].is_string()) {
        return request["action"].get<std::string>();
    }
    return std::string();
}

std::string clean_json_parse_message(const std::string& raw) {
    // nlohmann emits "[json.exception.parse_error.101] parse error at line ...";
    // keep only the human-readable portion after the library tag.
    const std::string marker = "parse error at ";
    const size_t pos = raw.find(marker);
    std::string text = pos == std::string::npos ? raw : raw.substr(pos);
    const size_t last_read = text.find("last read:");
    if (last_read != std::string::npos) {
        text = text.substr(0, last_read);
        while (!text.empty() && (text.back() == ' ' || text.back() == ';'))
            text.pop_back();
    }
    if (text.empty()) text = "invalid JSON";
    return text;
}

namespace {

std::string type_name(const Json& value) {
    if (value.is_null()) return "null";
    if (value.is_boolean()) return "boolean";
    if (value.is_number_integer() || value.is_number_unsigned()) return "integer";
    if (value.is_number()) return "number";
    if (value.is_string()) return "string";
    if (value.is_array()) return "array";
    if (value.is_object()) return "object";
    return "unknown";
}

int edit_distance(const std::string& a, const std::string& b) {
    std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
    for (size_t j = 0; j <= b.size(); ++j) prev[j] = static_cast<int>(j);
    for (size_t i = 1; i <= a.size(); ++i) {
        cur[0] = static_cast<int>(i);
        for (size_t j = 1; j <= b.size(); ++j) {
            int cost = a[i - 1] == b[j - 1] ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        prev = cur;
    }
    return prev[b.size()];
}

std::string closest_field(const std::string& value,
                          const std::vector<std::string>& candidates) {
    std::string best;
    int best_distance = 3;
    for (const std::string& candidate : candidates) {
        if (candidate == value) continue;
        int distance = edit_distance(value, candidate);
        if (distance < best_distance) {
            best_distance = distance;
            best = candidate;
        }
    }
    return best;
}

}  // namespace

Json public_envelope_error(const Json& request) {
    using xdebug_core::DiagnosticErrorBuilder;
    if (!request.is_object()) {
        return DiagnosticErrorBuilder::schema(
                   "INVALID_REQUEST", "public request must be a JSON object")
            .invalid_arg("$")
            .expected("object")
            .received_type(type_name(request))
            .to_json();
    }
    static const std::vector<std::string> allowed = {
        "api_version", "request_id", "action", "target", "args", "limits"};
    static const std::set<std::string> allowed_set(allowed.begin(), allowed.end());
    if (request.contains("output")) {
        return DiagnosticErrorBuilder::schema(
                   "INVALID_REQUEST",
                   "top-level output is not supported; use CLI --json for JSON responses, "
                   "MCP tool output_format for MCP responses, and args.output.file_format "
                   "for action export files")
            .invalid_arg("output")
            .expected("omit top-level output; use args.output for action export controls")
            .received(request["output"])
            .received_type(type_name(request["output"]))
            .to_json();
    }
    for (auto it = request.begin(); it != request.end(); ++it) {
        if (allowed_set.count(it.key()) != 0) continue;
        DiagnosticErrorBuilder builder = DiagnosticErrorBuilder::schema(
            "INVALID_REQUEST",
            "public request contains unknown field: " + it.key());
        builder.invalid_arg(it.key())
            .expected("one of api_version, request_id, action, target, args, limits")
            .received(it.value())
            .received_type(type_name(it.value()));
        const std::string suggestion = closest_field(it.key(), allowed);
        if (!suggestion.empty()) {
            Json error = builder.to_json();
            error["did_you_mean"] = suggestion;
            error["message"] = "public request contains unknown field: " + it.key() +
                               "; did you mean " + suggestion + "?";
            return error;
        }
        return builder.to_json();
    }
    if (!request.contains("api_version") ||
        !request["api_version"].is_string()) {
        DiagnosticErrorBuilder builder = DiagnosticErrorBuilder::schema(
            "INVALID_REQUEST", "api_version is required");
        builder.invalid_arg("api_version").expected(kApiVersion);
        if (request.contains("api_version")) {
            builder.received(request["api_version"])
                .received_type(type_name(request["api_version"]));
        } else {
            builder.received_type("missing");
        }
        return builder.to_json();
    }
    if (request["api_version"].get<std::string>() != kApiVersion) {
        return DiagnosticErrorBuilder::schema(
                   "UNSUPPORTED_API_VERSION",
                   "expected " + std::string(kApiVersion))
            .invalid_arg("api_version")
            .expected(kApiVersion)
            .received(request["api_version"])
            .received_type("string")
            .to_json();
    }
    if (!request.contains("action") || !request["action"].is_string() ||
        request["action"].get<std::string>().empty()) {
        DiagnosticErrorBuilder builder = DiagnosticErrorBuilder::schema(
            "INVALID_REQUEST", "action must be a non-empty string");
        builder.invalid_arg("action").expected("non-empty action string");
        if (request.contains("action")) {
            builder.received(request["action"])
                .received_type(type_name(request["action"]));
        } else {
            builder.received_type("missing");
        }
        return builder.to_json();
    }
    if (request.contains("request_id") &&
        (!request["request_id"].is_string() ||
         request["request_id"].get<std::string>().empty())) {
        return DiagnosticErrorBuilder::schema(
                   "INVALID_REQUEST",
                   "request_id must be a non-empty string")
            .invalid_arg("request_id")
            .expected("non-empty string")
            .received(request["request_id"])
            .received_type(type_name(request["request_id"]))
            .to_json();
    }
    for (const char* field : {"target", "args", "limits"}) {
        if (!request.contains(field) || request[field].is_object()) continue;
        return DiagnosticErrorBuilder::schema(
                   "INVALID_REQUEST", std::string(field) + " must be an object")
            .invalid_arg(field)
            .expected("object")
            .received(request[field])
            .received_type(type_name(request[field]))
            .to_json();
    }
    return Json();
}

} // namespace xdebug
