#include "api/request_validator.h"
#include "core/diagnostic_error.h"
#include "core/schema/runtime_schema_validator.h"
#include "api/response.h"

namespace xdebug {

using xdebug_core::DiagnosticErrorBuilder;

namespace {

bool has_string_field(const Json& object, const std::string& field) {
    return object.is_object() && object.contains(field) && object[field].is_string() &&
           !object[field].get<std::string>().empty();
}

std::string json_type_name(const Json& value) {
    if (value.is_null()) return "null";
    if (value.is_boolean()) return "boolean";
    if (value.is_number_integer() || value.is_number_unsigned()) return "integer";
    if (value.is_number()) return "number";
    if (value.is_string()) return "string";
    if (value.is_array()) return "array";
    if (value.is_object()) return "object";
    return "unknown";
}

bool is_missing_session_selector(const RequestEnvelope& request) {
    if (request.action != "session.close") return false;
    if (has_string_field(request.target, "session_id")) return false;
    return true;
}

Json session_target_example(const std::string& action) {
    Json valid = xdebug_core::valid_request_example(action);
    if (valid.is_object() && !valid.empty()) {
        valid["target"] = {{"session_id", "case_a"}};
        return valid;
    }
    return {
        {"api_version", "xdebug.v1"},
        {"action", action},
        {"target", {{"session_id", "case_a"}}},
        {"args", Json::object()}
    };
}

bool normalize_session_selector_error(const RequestEnvelope& request, ValidationResult& result) {
    if (!is_missing_session_selector(request)) return false;
    const std::string expected = "target.session_id";
    result.message = expected + " is required";
    Json& error = result.error;
    if (!error.is_object()) error = Json::object();
    error["code"] = "INVALID_REQUEST";
    error["message"] = result.message;
    error["recoverable"] = true;
    error["error_layer"] = "schema";
    error["invalid_arg"] = expected;
    error["expected"] = "non-empty string session id";
    error["received_type"] = "missing";
    error["correct_example"] = session_target_example(request.action);
    return true;
}

bool reject_invalid_session_selector(const RequestEnvelope& request, ValidationResult& result) {
    if (!request.target.is_object() || !request.target.contains("session_id")) return false;
    if (request.target["session_id"].is_string() &&
        !request.target["session_id"].get<std::string>().empty()) {
        return false;
    }
    result.ok = false;
    result.code = "INVALID_REQUEST";
    result.message = "invalid parameter target.session_id: expected non-empty string session id";
    Json& error = result.error;
    if (!error.is_object()) error = Json::object();
    error["code"] = "INVALID_REQUEST";
    error["message"] = result.message;
    error["recoverable"] = true;
    error["error_layer"] = "schema";
    error["invalid_arg"] = "target.session_id";
    error["expected"] = "non-empty string session id";
    error["received"] = request.target["session_id"];
    error["received_type"] = json_type_name(request.target["session_id"]);
    error["correct_example"] = session_target_example(request.action);
    return true;
}

} // namespace

ValidationResult RequestValidator::validate(const RequestEnvelope& request, const ActionSpec& spec) const {
    ValidationResult result;
    if (request.api_version != kApiVersion) {
        result.ok = false;
        result.code = "UNSUPPORTED_API_VERSION";
        result.message = "expected xdebug.v1";
        result.error = DiagnosticErrorBuilder::schema(result.code, result.message)
            .invalid_arg("api_version")
            .expected("xdebug.v1")
            .received(request.api_version)
            .received_type(json_type_name(request.raw.contains("api_version")
                                              ? request.raw["api_version"]
                                              : Json(nullptr)))
            .to_json();
        return result;
    }
    if (request.action != spec.name) {
        result.ok = false;
        result.code = "UNKNOWN_ACTION";
        result.message = "request action does not match ActionSpec";
        result.error = DiagnosticErrorBuilder::schema(result.code, result.message)
            .invalid_arg("action")
            .expected(spec.name)
            .received(request.action)
            .received_type("string")
            .to_json();
        return result;
    }

    xdebug_core::RuntimeSchemaValidator validator;
    xdebug_core::RuntimeSchemaValidationResult schema_result =
        validator.validate_request(spec.name, request.raw, spec.request_schema);
    if (!schema_result.ok) {
        result.ok = false;
        result.code = schema_result.code.empty() ? "INVALID_REQUEST" : schema_result.code;
        result.message = schema_result.message;
        result.error = schema_result.error;
        if (normalize_session_selector_error(request, result)) return result;
        if (reject_invalid_session_selector(request, result)) return result;
        return result;
    }
    return result;
}

} // namespace xdebug
