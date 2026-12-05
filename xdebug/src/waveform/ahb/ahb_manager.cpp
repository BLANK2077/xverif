#include "ahb_manager.h"

#include "../common/protocol_config_store.h"
#include "../common/xdebug_waveform_paths.h"

#include <set>
#include <string>
#include <vector>

namespace xdebug_waveform {
namespace {

// Optional AHB5 / AHB-Lite attributes. They are persisted only when the loaded
// interface names them, so an AHB-Lite configuration never grows empty keys.
const std::vector<std::string>& ahb_optional_signal_fields() {
    static const std::vector<std::string> fields = {"hburst", "hsize", "hprot",
                                                   "hnonsec"};
    return fields;
}

StoreJson ahb_to_json(const AhbConfig& config) {
    StoreJson value = {
        {"name", config.name},
        {"haddr", config.haddr},
        {"htrans", config.htrans},
        {"hwrite", config.hwrite},
        {"hready", config.hready},
        {"hresp", config.hresp},
        {"hwdata", config.hwdata},
        {"hrdata", config.hrdata},
        {"clock", config.clock_sample.clock},
        {"reset", reset_config_json(config.reset)},
        {"edge", clock_edge_kind_text(config.clock_sample.edge)}
    };
    const std::string* optional_values[] = {&config.hburst, &config.hsize,
                                            &config.hprot, &config.hnonsec};
    const auto& names = ahb_optional_signal_fields();
    for (std::size_t i = 0; i < names.size(); ++i) {
        if (!optional_values[i]->empty())
            value[names[i]] = *optional_values[i];
    }
    if (config.clock_sample.edge != ClockEdgeKind::Negedge) {
        value["sample_point"] =
            clock_sample_point_text(config.clock_sample.sample_point);
    }
    return value;
}

bool json_to_ahb(const StoreJson& value, AhbConfig& config,
                 std::string& error) {
    if (!value.is_object()) {
        error = "AHB config must be an object";
        return false;
    }

    std::set<std::string> allowed = {
        "name", "clock", "reset", "edge",
        "haddr", "htrans", "hwrite", "hready", "hresp", "hwdata", "hrdata",
        "sample_point"
    };
    for (const auto& field : ahb_optional_signal_fields())
        allowed.insert(field);

    for (auto it = value.begin(); it != value.end(); ++it) {
        if (!allowed.count(it.key())) {
            error = "AHB config contains unknown field: " + it.key();
            return false;
        }
    }

    for (const char* field : {"name", "clock", "reset", "edge", "haddr",
                              "htrans", "hwrite", "hready", "hresp",
                              "hwdata", "hrdata"}) {
        if (!value.contains(field)) {
            error = std::string("AHB config is missing field: ") + field;
            return false;
        }
    }

    for (const char* field : {"name", "clock", "edge", "haddr", "htrans",
                              "hwrite", "hready", "hresp", "hwdata",
                              "hrdata"}) {
        if (!value[field].is_string() ||
            value[field].get<std::string>().empty()) {
            error =
                std::string("AHB config field must be a non-empty string: ") +
                field;
            return false;
        }
    }
    for (const auto& field : ahb_optional_signal_fields()) {
        if (value.contains(field) &&
            (!value[field].is_string() ||
             value[field].get<std::string>().empty())) {
            error =
                "AHB optional config field must be a non-empty string: " +
                field;
            return false;
        }
    }

    const bool has_sample_point = value.contains("sample_point");

    config.name = value["name"].get<std::string>();
    config.haddr = value["haddr"].get<std::string>();
    config.htrans = value["htrans"].get<std::string>();
    config.hwrite = value["hwrite"].get<std::string>();
    config.hready = value["hready"].get<std::string>();
    config.hresp = value["hresp"].get<std::string>();
    config.hwdata = value["hwdata"].get<std::string>();
    config.hrdata = value["hrdata"].get<std::string>();
    std::string* optional_targets[] = {&config.hburst, &config.hsize,
                                       &config.hprot, &config.hnonsec};
    const auto& names = ahb_optional_signal_fields();
    for (std::size_t i = 0; i < names.size(); ++i) {
        *optional_targets[i] = value.contains(names[i])
                                   ? value[names[i]].get<std::string>()
                                   : std::string();
    }
    config.clock_sample.clock = value["clock"].get<std::string>();

    std::string parse_error;
    if (!parse_reset_config(value["reset"], config.reset, parse_error)) {
        error = "AHB reset is invalid: " + parse_error;
        return false;
    }
    if (!parse_clock_edge_kind(value["edge"].get<std::string>(),
                                config.clock_sample.edge, parse_error)) {
        error = "AHB edge is invalid: " + parse_error;
        return false;
    }
    if (config.clock_sample.edge == ClockEdgeKind::Negedge) {
        if (has_sample_point) {
            error = "AHB negedge config must not contain sample_point";
            return false;
        }
        config.clock_sample.has_sample_point = false;
    } else {
        if (!has_sample_point || !value["sample_point"].is_string()) {
            error = "AHB non-negedge config requires sample_point";
            return false;
        }
        config.clock_sample.has_sample_point = true;
        if (!parse_clock_sample_point_kind(
                value["sample_point"].get<std::string>(),
                config.clock_sample.sample_point, parse_error)) {
            error = "AHB sample_point is invalid: " + parse_error;
            return false;
        }
    }
    error.clear();
    return true;
}

struct AhbConfigPolicy {
    static const char* label() { return "AHB"; }

    static std::string store_path(const std::string& session_id) {
        return xdebug_waveform_ahb_path(session_id);
    }

    static StoreJson to_json(const AhbConfig& config) {
        return ahb_to_json(config);
    }

    static bool from_json(const StoreJson& value, AhbConfig& config,
                          std::string& error) {
        return json_to_ahb(value, config, error);
    }
};

using AhbConfigStore = ProtocolConfigStore<AhbConfig, AhbConfigPolicy>;

}  // namespace

StoreResult AhbManager::load_session(const std::string& session_id,
                                     std::vector<AhbConfig>& configs) {
    return AhbConfigStore().load(session_id, configs);
}

StoreResult AhbManager::create_ahb(const std::string& session_id,
                                   const AhbConfig& config) {
    return AhbConfigStore().create(session_id, config);
}

StoreResult AhbManager::delete_ahb(const std::string& session_id,
                                   const std::string& name) {
    return AhbConfigStore().erase(session_id, name);
}

StoreResult AhbManager::get_ahb(const std::string& session_id,
                                const std::string& name, AhbConfig& config) {
    return AhbConfigStore().get(session_id, name, config);
}

StoreResult AhbManager::get_latest_ahb(const std::string& session_id,
                                       std::string& name) {
    return AhbConfigStore().get_latest(session_id, name);
}

StoreResult AhbManager::list_all(const std::string& session_id,
                                 std::vector<AhbConfig>& configs) {
    return AhbConfigStore().list(session_id, configs);
}

}  // namespace xdebug_waveform
