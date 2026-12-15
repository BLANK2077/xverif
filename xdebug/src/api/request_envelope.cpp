#include "api/request_envelope.h"

namespace xdebug {

RequestEnvelope RequestEnvelope::from_json(const Json& request) {
    RequestEnvelope envelope;
    envelope.raw = request;
    auto string_field = [&](const char* key) -> std::string {
        if (request.is_object() && request.contains(key) &&
            request[key].is_string()) {
            return request[key].get<std::string>();
        }
        return std::string();
    };
    auto object_field = [&](const char* key) -> Json {
        if (request.is_object() && request.contains(key) &&
            request[key].is_object()) {
            return request[key];
        }
        return Json::object();
    };
    envelope.api_version = string_field("api_version");
    envelope.request_id = string_field("request_id");
    envelope.action = string_field("action");
    envelope.target = object_field("target");
    envelope.args = object_field("args");
    envelope.limits = object_field("limits");
    return envelope;
}

} // namespace xdebug
