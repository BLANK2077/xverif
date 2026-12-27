#include "api/response.h"
#include "build_info.h"
#include "core/diagnostic_error.h"

namespace xdebug {

Json tool_metadata() {
    return {{"name", "xdebug"}, {"version", kToolVersion},
            {"build_id", XDEBUG_BUILD_ID},
            {"git_revision", XDEBUG_GIT_REVISION},
            {"schema_revision", XDEBUG_SCHEMA_REVISION}};
}

Json make_response(const Json& request, const std::string& action, bool ok) {
    Json response;
    response["api_version"] = kApiVersion;
    if (request.is_object() &&
        request.contains("request_id") &&
        request["request_id"].is_string() &&
        !request["request_id"].get<std::string>().empty()) {
        response["request_id"] = request["request_id"];
    }
    response["ok"] = ok;
    response["action"] = action;
    if (ok) {
        response["summary"] = Json::object();
        response["data"] = Json::object();
    }
    return response;
}

Json make_error(const Json& request,
                const std::string& action,
                const std::string& code,
                const std::string& message,
                bool recoverable,
                const std::string& error_layer) {
    Json response = make_response(
        request,
        action.empty() ? std::string("error") : action,
        false);
    response["error"] = xdebug_core::normalize_diagnostic_error(
        {
            {"code", code},
            {"message", message},
            {"recoverable", recoverable},
            {"error_layer", error_layer}
        },
        error_layer);
    return response;
}

Json make_error(const Json& request,
                const std::string& action,
                const Json& error) {
    Json response = make_response(
        request,
        action.empty() ? std::string("error") : action,
        false);
    Json normalized = xdebug_core::normalize_diagnostic_error(error, "handler");
    if (!normalized.contains("code")) normalized["code"] = "ACTION_FAILED";
    if (!normalized.contains("message")) normalized["message"] = "action failed";
    response["error"] = normalized;
    return response;
}

Json normalize_engine_response(const Json& engine_response) {
    Json response = engine_response;
    response["api_version"] = kApiVersion;
    response.erase("tool");
    if (response.contains("request_id") &&
        response["request_id"].is_string() &&
        response["request_id"].get<std::string>().empty()) {
        response.erase("request_id");
    }
    if (response.contains("warnings") &&
        response["warnings"].is_array() &&
        response["warnings"].empty()) {
        response.erase("warnings");
    }
    if (response.value("ok", false)) {
        if (response.contains("session") && response["session"].is_null()) {
            response.erase("session");
        }
        if (response.contains("error") && response["error"].is_null()) {
            response.erase("error");
        }
    } else {
        response.erase("session");
        response.erase("summary");
        response.erase("data");
        if (response.contains("error") && response["error"].is_object()) {
            response["error"] = xdebug_core::normalize_diagnostic_error(
                response["error"], "handler");
        }
    }
    if (response.contains("suggested_next_actions") &&
        response["suggested_next_actions"].is_array()) {
        for (auto& next : response["suggested_next_actions"]) {
            if (next.is_object() && next.contains("tool")) next["tool"] = "xdebug";
        }
    }
    return response;
}

} // namespace xdebug
