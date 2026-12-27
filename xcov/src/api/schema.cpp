#include "api/schema.h"

#include "core/errors.h"
#include "core/fs.h"

#include <cmath>
#include <cctype>
#include <algorithm>
#include <memory>
#include <mutex>
#include <regex>
#include <sstream>
#include <unordered_map>

namespace xcov {

namespace {

bool is_integer_like(const nlohmann::json& value) {
    return value.is_number_integer() || value.is_number_unsigned();
}

bool is_type(const nlohmann::json& value, const std::string& type) {
    if (type == "object") return value.is_object();
    if (type == "array") return value.is_array();
    if (type == "string") return value.is_string();
    if (type == "boolean") return value.is_boolean();
    if (type == "integer") return is_integer_like(value);
    if (type == "number") return value.is_number();
    if (type == "null") return value.is_null();
    return false;
}

bool same_typed_equal(const nlohmann::json& a, const nlohmann::json& b) {
    if (is_integer_like(a) && is_integer_like(b)) {
        return a.get<long long>() == b.get<long long>();
    }
    if (a.type() != b.type()) {
        return false;
    }
    return a == b;
}

std::string render_value(const nlohmann::json& value) {
    return value.dump();
}

std::string type_name(const nlohmann::json& value) {
    if (value.is_null()) return "null";
    if (value.is_boolean()) return "boolean";
    if (value.is_number_integer() || value.is_number_unsigned()) return "integer";
    if (value.is_number()) return "number";
    if (value.is_string()) return "string";
    if (value.is_array()) return "array";
    if (value.is_object()) return "object";
    return "unknown";
}

std::string child_path(const std::string& path, const std::string& key) {
    bool identifier = !key.empty();
    for (size_t i = 0; i < key.size(); ++i) {
        const unsigned char ch = static_cast<unsigned char>(key[i]);
        if (!(std::isalnum(ch) || key[i] == '_')) {
            identifier = false;
            break;
        }
    }
    if (identifier) return path + "." + key;
    return path + "[" + nlohmann::json(key).dump() + "]";
}

std::string describe_schema(const nlohmann::json& schema) {
    if (!schema.is_object()) return "valid value";
    if (schema.contains("const")) return "equal to " + schema.at("const").dump();
    if (schema.contains("enum")) return "one of " + schema.at("enum").dump();
    std::string base = "valid value";
    if (schema.contains("type")) {
        const auto& expected = schema.at("type");
        if (expected.is_string()) base = expected.get<std::string>();
        else if (expected.is_array()) {
            for (size_t i = 0; i < expected.size(); ++i) {
                if (i) base += " or ";
                base += expected[i].get<std::string>();
            }
        }
    }
    std::vector<std::string> constraints;
    if (schema.contains("minimum")) constraints.push_back(">= " + schema.at("minimum").dump());
    if (schema.contains("maximum")) constraints.push_back("<= " + schema.at("maximum").dump());
    if (schema.contains("minLength")) constraints.push_back("length >= " + schema.at("minLength").dump());
    if (schema.contains("maxLength")) constraints.push_back("length <= " + schema.at("maxLength").dump());
    if (schema.contains("minItems")) constraints.push_back("at least " + schema.at("minItems").dump() + " items");
    if (!constraints.empty()) {
        base += " ";
        for (size_t i = 0; i < constraints.size(); ++i) {
            if (i) base += " ";
            base += constraints[i];
        }
    }
    return base;
}

nlohmann::json with_received(nlohmann::json detail, const nlohmann::json& value) {
    if (value.is_null() || value.is_primitive()) detail["received"] = value;
    return detail;
}

const std::regex& cached_regex(const std::string& pattern) {
    static constexpr std::size_t kMaxRegexCache = 512;
    static std::mutex mu;
    static std::unordered_map<std::string, std::shared_ptr<std::regex>> cache;
    std::lock_guard<std::mutex> lock(mu);
    auto it = cache.find(pattern);
    if (it != cache.end()) return *it->second;
    auto compiled = std::make_shared<std::regex>(pattern);
    if (cache.size() >= kMaxRegexCache) cache.clear();
    auto inserted = cache.emplace(pattern, std::move(compiled));
    return *inserted.first->second;
}

} // namespace

void validate_node_as(const nlohmann::json& value,
                      const nlohmann::json& schema,
                      const std::string& path,
                      const std::string& code) {
    if (schema.is_object() && schema.value("x-json-value", false)) return;
    auto fail = [&](const std::string& message,
                    nlohmann::json extra = nlohmann::json::object()) {
        nlohmann::json detail = {{"path", path}};
        if (extra.is_object()) {
            for (auto it = extra.begin(); it != extra.end(); ++it)
                detail[it.key()] = it.value();
        }
        throw Error(code, message, detail);
    };
    if (!schema.is_object() || schema.empty()) {
        fail("validator received an empty schema");
    }
    if (schema.value("x-schema-node", false) == true) {
        // Dynamic schema documents are produced by this binary and validated by
        // the Python reference; accept the declared node shape here.
        if (!value.is_object() || value.empty()) {
            fail("must be a non-empty schema object");
        }
        return;
    }
    if (schema.contains("oneOf")) {
        int matches = 0;
        std::unique_ptr<Error> best;
        for (const auto& candidate : schema.at("oneOf")) {
            try {
                validate_node_as(value, candidate, path, code);
                ++matches;
            } catch (const Error& exc) {
                if (!best || exc.message().size() < best->message().size())
                    best.reset(new Error(exc.code(), exc.message(), exc.detail()));
            }
        }
        if (matches != 1) {
            if (matches > 1) {
                fail("value matches more than one mutually exclusive alternative",
                     {{"expected", "exactly one alternative"}});
            }
            if (best) throw *best;
            fail("value does not match an allowed form",
                 {{"expected", "one of the allowed forms"}});
        }
        return;
    }
    if (schema.contains("anyOf")) {
        for (const auto& candidate : schema.at("anyOf")) {
            try {
                validate_node_as(value, candidate, path, code);
                return;
            } catch (const Error&) {
            }
        }
        bool nullable = false;
        std::vector<std::string> descriptions;
        for (const auto& variant : schema.at("anyOf")) {
            if (variant.is_object() && variant.value("type", std::string()) == "null") {
                nullable = true;
                continue;
            }
            if (variant.is_object()) descriptions.push_back(describe_schema(variant));
        }
        std::string message;
        if (nullable && !descriptions.empty()) {
            message = "must be null or ";
            for (size_t i = 0; i < descriptions.size(); ++i) {
                if (i) message += " or ";
                message += descriptions[i];
            }
        } else {
            message = "must match one of: ";
            for (size_t i = 0; i < descriptions.size(); ++i) {
                if (i) message += "; ";
                message += descriptions[i];
            }
        }
        fail(message, {{"expected", message}});
    }
    if (schema.contains("type")) {
        bool ok = false;
        const nlohmann::json& expected = schema.at("type");
        if (expected.is_string()) {
            ok = is_type(value, expected.get<std::string>());
        } else {
            for (const auto& item : expected) {
                if (is_type(value, item.get<std::string>())) {
                    ok = true;
                    break;
                }
            }
        }
        if (!ok) {
            std::string type_text;
            if (expected.is_string()) type_text = expected.get<std::string>();
            else {
                for (size_t i = 0; i < expected.size(); ++i) {
                    if (i) type_text += " or ";
                    type_text += expected[i].get<std::string>();
                }
            }
            fail("expected type " + type_text,
                 with_received({{"expected", "type " + type_text},
                                {"received_type", type_name(value)}}, value));
        }
    }
    if (schema.contains("const")) {
        if (!same_typed_equal(value, schema.at("const"))) {
            fail("must be " + render_value(schema.at("const")),
                 with_received({{"expected", "equal to " + render_value(schema.at("const"))},
                                {"received_type", type_name(value)}}, value));
        }
    }
    if (schema.contains("enum")) {
        bool found = false;
        for (const auto& candidate : schema.at("enum")) {
            if (same_typed_equal(value, candidate)) {
                found = true;
                break;
            }
        }
        if (!found) {
            fail("must be one of " + render_value(schema.at("enum")),
                 with_received({{"expected", "one of " + render_value(schema.at("enum"))},
                                {"available_values", schema.at("enum")},
                                {"received_type", type_name(value)}}, value));
        }
    }
    if (value.is_number_float() && !std::isfinite(value.get<double>())) {
        fail("must be a finite JSON number");
    }
    const bool object_like = value.is_object() &&
        (schema.value("type", std::string()) == "object" ||
         schema.contains("properties") || schema.contains("additionalProperties"));
    if (object_like) {
        const nlohmann::json* properties_ptr = nullptr;
        auto properties_it = schema.find("properties");
        if (properties_it != schema.end() && properties_it->is_object()) {
            properties_ptr = &(*properties_it);
        }
        const bool additional_allowed =
            !schema.contains("additionalProperties") ||
            schema.at("additionalProperties").is_object() ||
            schema.at("additionalProperties").get<bool>();
        if (schema.contains("required") || !additional_allowed) {
            std::vector<std::string> missing;
            if (schema.contains("required")) {
                for (const auto& key : schema.at("required")) {
                    const std::string name = key.get<std::string>();
                    if (!value.contains(name)) missing.push_back(name);
                }
            }
            std::vector<std::string> unknown;
            if (!additional_allowed) {
                for (auto it = value.begin(); it != value.end(); ++it) {
                    if (properties_ptr == nullptr ||
                        !properties_ptr->contains(it.key())) {
                        unknown.push_back(it.key());
                    }
                }
            }
            if (!unknown.empty()) {
                const std::string key = unknown.front();
                std::string suggestion;
                int best_distance = 4;
                if (properties_ptr != nullptr) {
                    for (auto it = properties_ptr->begin();
                         it != properties_ptr->end(); ++it) {
                        if (it.key() == key) continue;
                        std::vector<int> prev(it.key().size() + 1), cur(it.key().size() + 1);
                        for (size_t j = 0; j <= it.key().size(); ++j) prev[j] = static_cast<int>(j);
                        for (size_t i = 1; i <= key.size(); ++i) {
                            cur[0] = static_cast<int>(i);
                            for (size_t j = 1; j <= it.key().size(); ++j) {
                                int cost = key[i - 1] == it.key()[j - 1] ? 0 : 1;
                                cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
                            }
                            prev = cur;
                        }
                        int distance = prev.back();
                        if (distance < best_distance) {
                            best_distance = distance;
                            suggestion = it.key();
                        }
                    }
                }
                std::string message = "unknown property " + nlohmann::json(key).dump();
                nlohmann::json extra = {{"expected", "no additional properties allowed"},
                                        {"received_type", type_name(value[key])}};
                const auto& child_value = value[key];
                if (child_value.is_null() || child_value.is_primitive()) {
                    extra["received"] = child_value;
                }
                if (!suggestion.empty()) {
                    message += "; did you mean " + nlohmann::json(suggestion).dump() + "?";
                    extra["did_you_mean"] = suggestion;
                }
                if (!missing.empty()) {
                    message += "; missing required property " +
                               nlohmann::json(missing.front()).dump();
                    extra["missing"] = missing;
                }
                nlohmann::json detail = {{"path", child_path(path, key)}};
                for (auto it = extra.begin(); it != extra.end(); ++it)
                    detail[it.key()] = it.value();
                throw Error(code, message, detail);
            }
            if (!missing.empty()) {
                const std::string name = missing.front();
                throw Error(code,
                            "missing required property " + nlohmann::json(name).dump(),
                            {{"path", child_path(path, name)},
                             {"expected", "property " + name + " is required"},
                             {"received_type", "missing"}});
            }
        }
        for (auto it = value.begin(); it != value.end(); ++it) {
            const std::string child = child_path(path, it.key());
            if (properties_ptr != nullptr && properties_ptr->contains(it.key())) {
                validate_node_as(it.value(), properties_ptr->at(it.key()), child,
                                 code);
                continue;
            }
            if (!additional_allowed) {
                fail("unknown property " + nlohmann::json(it.key()).dump(),
                     {{"expected", "no additional properties allowed"}});
            }
        }
    }
    if (value.is_array() && schema.contains("items")) {
        std::size_t index = 0;
        for (const auto& item : value) {
            validate_node_as(item, schema.at("items"),
                             path + "[" + std::to_string(index) + "]", code);
            ++index;
        }
        if (schema.contains("minItems") &&
            value.size() < schema.at("minItems").get<std::size_t>()) {
            fail("requires at least " +
                 std::to_string(schema.at("minItems").get<std::size_t>()) + " items");
        }
        if (schema.contains("maxItems") &&
            value.size() > schema.at("maxItems").get<std::size_t>()) {
            fail("requires at most " +
                 std::to_string(schema.at("maxItems").get<std::size_t>()) + " items");
        }
    }
    if (value.is_string()) {
        const std::string text = value.get<std::string>();
        if (schema.contains("minLength") &&
            text.size() < schema.at("minLength").get<std::size_t>()) {
            fail("requires length >= " +
                 std::to_string(schema.at("minLength").get<std::size_t>()));
        }
        if (schema.contains("maxLength") &&
            text.size() > schema.at("maxLength").get<std::size_t>()) {
            fail("requires length <= " +
                 std::to_string(schema.at("maxLength").get<std::size_t>()));
        }
        if (schema.contains("pattern")) {
            const std::string pattern = schema.at("pattern").get<std::string>();
            try {
                const std::regex& expression = cached_regex(pattern);
                if (!std::regex_search(text, expression)) {
                    fail("must match pattern '" + pattern + "'");
                }
            } catch (const std::regex_error&) {
                fail("pattern is invalid: " + pattern);
            }
        }
    }
    if (value.is_number() && !value.is_boolean()) {
        if (schema.contains("minimum") &&
            value.get<double>() < schema.at("minimum").get<double>()) {
            fail("must be >= " + render_value(schema.at("minimum")));
        }
        if (schema.contains("maximum") &&
            value.get<double>() > schema.at("maximum").get<double>()) {
            fail("must be <= " + render_value(schema.at("maximum")));
        }
    }
}

void validate_node(const nlohmann::json& value,
                   const nlohmann::json& schema,
                   const std::string& path) {
    validate_node_as(value, schema, path, "SCHEMA_INVALID");
}

bool SchemaCatalog::is_schema_node(const nlohmann::json& value) {
    return value.is_object() && value.value("x-schema-node", false) == true;
}

SchemaCatalog::SchemaCatalog() {
    const std::string manifest_text = read_file(schema_path("manifest.json"));
    nlohmann::json manifest;
    try {
        manifest = nlohmann::json::parse(manifest_text);
    } catch (const std::exception& exc) {
        throw Error("SCHEMA_DATA_INVALID", "schema manifest is not valid JSON",
                    {{"error", exc.what()}});
    }
    if (!manifest.contains("actions") || !manifest.at("actions").is_object()) {
        throw Error("SCHEMA_DATA_INVALID", "schema manifest lacks actions");
    }
    for (auto it = manifest.at("actions").begin();
         it != manifest.at("actions").end(); ++it) {
        const std::string action = it.key();
        const std::string request_file =
            "actions/" + action + ".request.schema.json";
        const std::string response_file =
            "actions/" + action + ".response.schema.json";
        try {
            const nlohmann::json request =
                nlohmann::json::parse(read_file(schema_path(request_file)));
            const nlohmann::json response =
                nlohmann::json::parse(read_file(schema_path(response_file)));
            schemas_[action] = {request, response};
        } catch (const Error&) {
            throw;
        } catch (const std::exception& exc) {
            throw Error("SCHEMA_DATA_INVALID", "schema file is not valid JSON",
                        {{"action", action}, {"error", exc.what()}});
        }
    }
    try {
        run_manifest_ = nlohmann::json::parse(
            read_file(schema_path("internal/run_manifest.input.schema.json")));
        stdio_quit_ = nlohmann::json::parse(
            read_file(schema_path("internal/stdio_quit.request.schema.json")));
        error_response_ = nlohmann::json::parse(
            read_file(schema_path("internal/error.response.schema.json")));
    } catch (const Error&) {
        throw;
    } catch (const std::exception& exc) {
        throw Error("SCHEMA_DATA_INVALID", "internal schema is not valid JSON",
                    {{"error", exc.what()}});
    }
}

const SchemaCatalog& SchemaCatalog::instance() {
    static const SchemaCatalog catalog;
    return catalog;
}

bool SchemaCatalog::has_action(const std::string& action) const {
    return schemas_.find(action) != schemas_.end();
}

std::vector<std::string> SchemaCatalog::action_names() const {
    std::vector<std::string> names;
    names.reserve(schemas_.size());
    for (const auto& item : schemas_) {
        names.push_back(item.first);
    }
    return names;
}

const nlohmann::json& SchemaCatalog::request_schema(const std::string& action) const {
    auto it = schemas_.find(action);
    if (it == schemas_.end()) {
        throw Error("UNKNOWN_ACTION", "unknown action",
                    {{"action", action},
                     {"invalid_arg", "action"},
                     {"received", action},
                     {"expected", "canonical xcov action name"},
                     {"next_actions",
                      nlohmann::json::array(
                          {"Call actions to list all supported action names."})},
                     {"correct_example",
                      {{"api_version", "xcov.v1"}, {"action", "actions"}}}});
    }
    return it->second.first;
}

const nlohmann::json& SchemaCatalog::response_schema(const std::string& action) const {
    auto it = schemas_.find(action);
    if (it == schemas_.end()) {
        throw Error("UNKNOWN_ACTION", "unknown action",
                    {{"action", action},
                     {"invalid_arg", "action"},
                     {"received", action},
                     {"expected", "canonical xcov action name"},
                     {"next_actions",
                      nlohmann::json::array(
                          {"Call actions to list all supported action names."})},
                     {"correct_example",
                      {{"api_version", "xcov.v1"}, {"action", "actions"}}}});
    }
    return it->second.second;
}

void SchemaCatalog::validate_request(const nlohmann::json& req) const {
    if (!req.is_object()) {
        throw Error("SCHEMA_INVALID", "request must be a JSON object",
                    {{"path", "$"}});
    }
    const std::string action = req.value("action", std::string());
    if (action.empty()) {
        throw Error("SCHEMA_INVALID", "action is required",
                    {{"path", "$.action"}});
    }
    if (!has_action(action)) {
        throw Error("UNKNOWN_ACTION", "unknown action",
                    {{"action", action},
                     {"invalid_arg", "action"},
                     {"received", action},
                     {"expected", "canonical xcov action name"},
                     {"next_actions",
                      nlohmann::json::array(
                          {"Call actions to list all supported action names."})},
                     {"correct_example",
                      {{"api_version", "xcov.v1"}, {"action", "actions"}}}});
    }
    validate_node(req, request_schema(action), "$");
}

void SchemaCatalog::validate_stdio_request(const nlohmann::json& req) const {
    if (!req.is_object()) {
        throw Error("SCHEMA_INVALID", "request must be a JSON object",
                    {{"path", "$"}});
    }
    const std::string action =
        (req.contains("action") && req.at("action").is_string())
            ? req.at("action").get<std::string>()
            : std::string();
    if (action == "stdio.quit") {
        validate_node(req, stdio_quit_, "$");
        return;
    }
    if (!has_action(action)) {
        if (!req.contains("request_id") || !req.at("request_id").is_string() ||
            req.at("request_id").get<std::string>().empty()) {
            throw Error("SCHEMA_INVALID", "stdio request_id is required",
                        {{"path", "$.request_id"}});
        }
        return;
    }
    nlohmann::json schema = request_schema(action);
    if (!schema.contains("required")) {
        schema["required"] = nlohmann::json::array();
    }
    bool has_request_id = false;
    for (const auto& item : schema.at("required")) {
        if (item.get<std::string>() == "request_id") {
            has_request_id = true;
            break;
        }
    }
    if (!has_request_id) {
        schema["required"].push_back("request_id");
    }
    validate_node(req, schema, "$");
}

void SchemaCatalog::validate_response(const std::string& action,
                                      const nlohmann::json& rsp) const {
    const bool is_error = rsp.is_object() && rsp.contains("ok") &&
                          rsp.at("ok").is_boolean() &&
                          !rsp.at("ok").get<bool>();
    if (is_error || !has_action(action)) {
        validate_node_as(rsp, error_response_, "$", "RESPONSE_SCHEMA_INVALID");
        if (is_error && has_action(action) &&
            rsp.value("action", std::string()) != action) {
            throw Error("RESPONSE_SCHEMA_INVALID",
                        "must be \"" + action + "\"",
                        {{"path", "$.action"}});
        }
        return;
    }
    validate_node_as(rsp, response_schema(action), "$", "RESPONSE_SCHEMA_INVALID");
}

void SchemaCatalog::validate_run_manifest(const nlohmann::json& doc) const {
    validate_node(doc, run_manifest_, "$");
}

} // namespace xcov
