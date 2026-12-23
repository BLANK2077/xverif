#include "core/errors.h"

#include <utility>

namespace xcov {

Error::Error(std::string code, std::string message, nlohmann::json detail)
    : code_(std::move(code)),
      message_(std::move(message)),
      detail_(std::move(detail)) {}

nlohmann::json Error::to_json() const {
    nlohmann::json err = nlohmann::json::object();
    err["code"] = code_;
    err["message"] = message_;
    std::string layer = "handler";
    if (code_ == "SCHEMA_INVALID" || code_ == "API_VERSION_UNSUPPORTED" ||
        code_ == "INVALID_JSON") {
        layer = "schema";
    }
    bool recoverable = true;
    if (detail_.is_object()) {
        if (detail_.contains("error_layer") && detail_["error_layer"].is_string() &&
            !detail_["error_layer"].get<std::string>().empty()) {
            layer = detail_["error_layer"].get<std::string>();
        }
        if (detail_.contains("recoverable") && detail_["recoverable"].is_boolean()) {
            recoverable = detail_["recoverable"].get<bool>();
        }
    }
    err["recoverable"] = recoverable;
    err["error_layer"] = layer;
    const char* structured[] = {
        "invalid_arg", "expected", "received", "received_type",
        "available_values", "did_you_mean", "required_any_of",
        "mutually_exclusive", "requires", "correct_example",
        "missing_name", "missing_resource", "next_actions",
        "cause_code", "schema_path"};
    if (detail_.is_object()) {
        for (const char* key : structured) {
            if (detail_.contains(key) && !detail_[key].is_null()) {
                err[key] = detail_[key];
            }
        }
        if (!err.contains("invalid_arg") && detail_.contains("path") &&
            detail_["path"].is_string()) {
            const std::string path = detail_["path"].get<std::string>();
            if (path.size() > 2 && path.compare(0, 2, "$.") == 0) {
                err["invalid_arg"] = path.substr(2);
            } else if (!path.empty() && path != "$") {
                err["invalid_arg"] = path;
            }
        }
        for (auto it = detail_.begin(); it != detail_.end(); ++it) {
            err["detail." + it.key()] = it.value();
        }
    }
    return err;
}

nlohmann::json error_response(const std::string& action,
                              const std::string& request_id,
                              const Error& error) {
    nlohmann::json rsp = nlohmann::json::object();
    rsp["ok"] = false;
    rsp["api_version"] = "xcov.v1";
    rsp["request_id"] = request_id;
    rsp["action"] = action.empty() ? "error" : action;
    rsp["summary"] = {
        {"total_count", 0},
        {"returned_count", 0},
        {"response_truncated", false},
        {"scan_complete", false},
        {"analysis_complete", false},
        {"truncation_scopes", nlohmann::json::array()},
    };
    rsp["data"] = nlohmann::json::object();
    rsp["error"] = error.to_json();
    rsp["warnings"] = nlohmann::json::array();
    return rsp;
}

} // namespace xcov
