#pragma once

#include "json.hpp"

namespace xdebug_core {

inline nlohmann::json ordered_to_plain_json(const nlohmann::ordered_json& value) {
    switch (value.type()) {
    case nlohmann::ordered_json::value_t::null:
        return nlohmann::json(nullptr);
    case nlohmann::ordered_json::value_t::boolean:
        return nlohmann::json(value.get<bool>());
    case nlohmann::ordered_json::value_t::number_integer:
        return nlohmann::json(value.get<nlohmann::ordered_json::number_integer_t>());
    case nlohmann::ordered_json::value_t::number_unsigned:
        return nlohmann::json(value.get<nlohmann::ordered_json::number_unsigned_t>());
    case nlohmann::ordered_json::value_t::number_float:
        return nlohmann::json(value.get<nlohmann::ordered_json::number_float_t>());
    case nlohmann::ordered_json::value_t::string:
        return nlohmann::json(value.get_ref<const std::string&>());
    case nlohmann::ordered_json::value_t::array: {
        nlohmann::json out = nlohmann::json::array();
        out.get_ref<nlohmann::json::array_t&>().reserve(value.size());
        for (const auto& item : value) {
            out.push_back(ordered_to_plain_json(item));
        }
        return out;
    }
    case nlohmann::ordered_json::value_t::object: {
        nlohmann::json out = nlohmann::json::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            out.emplace(it.key(), ordered_to_plain_json(it.value()));
        }
        return out;
    }
    default:
        return nlohmann::json::parse(value.dump());
    }
}

inline nlohmann::ordered_json plain_to_ordered_json(const nlohmann::json& value) {
    switch (value.type()) {
    case nlohmann::json::value_t::null:
        return nlohmann::ordered_json(nullptr);
    case nlohmann::json::value_t::boolean:
        return nlohmann::ordered_json(value.get<bool>());
    case nlohmann::json::value_t::number_integer:
        return nlohmann::ordered_json(value.get<nlohmann::json::number_integer_t>());
    case nlohmann::json::value_t::number_unsigned:
        return nlohmann::ordered_json(value.get<nlohmann::json::number_unsigned_t>());
    case nlohmann::json::value_t::number_float:
        return nlohmann::ordered_json(value.get<nlohmann::json::number_float_t>());
    case nlohmann::json::value_t::string:
        return nlohmann::ordered_json(value.get_ref<const std::string&>());
    case nlohmann::json::value_t::array: {
        nlohmann::ordered_json out = nlohmann::ordered_json::array();
        out.get_ref<nlohmann::ordered_json::array_t&>().reserve(value.size());
        for (const auto& item : value) {
            out.push_back(plain_to_ordered_json(item));
        }
        return out;
    }
    case nlohmann::json::value_t::object: {
        nlohmann::ordered_json out = nlohmann::ordered_json::object();
        for (auto it = value.begin(); it != value.end(); ++it) {
            out.emplace(it.key(), plain_to_ordered_json(it.value()));
        }
        return out;
    }
    default:
        return nlohmann::ordered_json::parse(value.dump());
    }
}

}  // namespace xdebug_core
