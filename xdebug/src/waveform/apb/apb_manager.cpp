#include "apb_manager.h"

#include "../common/protocol_config_store.h"
#include "../common/xdebug_waveform_paths.h"

namespace xdebug_waveform {
namespace {

StoreJson apb_to_json(const ApbConfig& config) {
    StoreJson value = {
        {"name", config.name},
        {"paddr", config.paddr},
        {"pwdata", config.pwdata},
        {"prdata", config.prdata},
        {"pwrite", config.pwrite},
        {"penable", config.penable},
        {"psel", config.psel},
        {"clock", config.clock_sample.clock},
        {"reset", reset_config_json(config.reset)},
        {"edge", clock_edge_kind_text(config.clock_sample.edge)}
    };
    if (!config.pready.empty()) value["pready"] = config.pready;
    if (!config.pslverr.empty()) value["pslverr"] = config.pslverr;
    if (!config.pstrb.empty()) value["pstrb"] = config.pstrb;
    if (!config.pprot.empty()) value["pprot"] = config.pprot;
    value["security_bit"] = config.security_bit;
    if (config.clock_sample.edge != ClockEdgeKind::Negedge) {
        value["sample_point"] =
            clock_sample_point_text(config.clock_sample.sample_point);
    }
    return value;
}

bool json_to_apb(
    const StoreJson& value,
    ApbConfig& config,
    std::string& error) {
    if (!value.is_object()) {
        error = "APB config must be an object";
        return false;
    }
    static const std::set<std::string> base_fields = {
        "name", "paddr", "pwdata", "prdata", "pwrite", "penable",
        "psel", "clock", "reset", "edge"
    };
    const bool has_pready = value.contains("pready");
    const bool has_pslverr = value.contains("pslverr");
    const bool has_pstrb = value.contains("pstrb");
    const bool has_pprot = value.contains("pprot");
    const bool has_sample_point = value.contains("sample_point");
    const bool has_security_bit = value.contains("security_bit");
    if (value.size() !=
        base_fields.size() +
            (has_pready ? 1U : 0U) +
            (has_pslverr ? 1U : 0U) +
            (has_pstrb ? 1U : 0U) +
            (has_pprot ? 1U : 0U) +
            (has_security_bit ? 1U : 0U) +
            (has_sample_point ? 1U : 0U)) {
        error = "APB config contains unknown or missing fields";
        return false;
    }
    for (const auto& field : base_fields) {
        if (!value.contains(field)) {
            error = "APB config is missing field: " + field;
            return false;
        }
    }
    for (const char* field : {
             "name", "paddr", "pwdata", "prdata", "pwrite", "penable",
             "psel", "clock", "edge"}) {
        if (!value[field].is_string() ||
            value[field].get<std::string>().empty()) {
            error = std::string("APB config field must be a non-empty string: ") +
                    field;
            return false;
        }
    }
    for (const char* field : {"pready", "pslverr", "pstrb", "pprot"}) {
        if (value.contains(field) &&
            (!value[field].is_string() ||
             value[field].get<std::string>().empty())) {
            error =
                std::string(
                    "APB optional config field must be a non-empty string: ") +
                field;
            return false;
        }
    }

    config.name = value["name"].get<std::string>();
    config.paddr = value["paddr"].get<std::string>();
    config.pwdata = value["pwdata"].get<std::string>();
    config.prdata = value["prdata"].get<std::string>();
    config.pwrite = value["pwrite"].get<std::string>();
    config.penable = value["penable"].get<std::string>();
    config.psel = value["psel"].get<std::string>();
    config.pready =
        has_pready ? value["pready"].get<std::string>() : std::string();
    config.pslverr =
        has_pslverr ? value["pslverr"].get<std::string>() : std::string();
    config.pstrb =
        has_pstrb ? value["pstrb"].get<std::string>() : std::string();
    config.pprot =
        has_pprot ? value["pprot"].get<std::string>() : std::string();
    if (has_security_bit) {
        if (!value["security_bit"].is_number_integer()) {
            error = "APB security_bit must be an integer";
            return false;
        }
        const int bit = value["security_bit"].get<int>();
        if (bit < 0 || bit > 2) {
            error = "APB security_bit must be 0, 1, or 2";
            return false;
        }
        config.security_bit = bit;
    } else {
        config.security_bit = 1;
    }
    config.clock_sample.clock = value["clock"].get<std::string>();
    std::string parse_error;
    if (!parse_reset_config(value["reset"], config.reset, parse_error)) {
        error = "APB reset is invalid: " + parse_error;
        return false;
    }
    if (!parse_clock_edge_kind(
            value["edge"].get<std::string>(),
            config.clock_sample.edge,
            parse_error)) {
        error = "APB edge is invalid: " + parse_error;
        return false;
    }
    if (config.clock_sample.edge == ClockEdgeKind::Negedge) {
        if (has_sample_point) {
            error = "APB negedge config must not contain sample_point";
            return false;
        }
        config.clock_sample.has_sample_point = false;
    } else {
        if (!has_sample_point || !value["sample_point"].is_string()) {
            error = "APB non-negedge config requires sample_point";
            return false;
        }
        config.clock_sample.has_sample_point = true;
        if (!parse_clock_sample_point_kind(
                value["sample_point"].get<std::string>(),
                config.clock_sample.sample_point,
                parse_error)) {
            error = "APB sample_point is invalid: " + parse_error;
            return false;
        }
    }
    error.clear();
    return true;
}

struct ApbConfigPolicy {
    static const char* label() { return "APB"; }

    static std::string store_path(const std::string& session_id) {
        return xdebug_waveform_apb_path(session_id);
    }

    static StoreJson to_json(const ApbConfig& config) {
        return apb_to_json(config);
    }

    static bool from_json(const StoreJson& value, ApbConfig& config,
                          std::string& error) {
        return json_to_apb(value, config, error);
    }
};

using ApbConfigStore = ProtocolConfigStore<ApbConfig, ApbConfigPolicy>;

} // namespace

StoreResult ApbManager::load_session(
    const std::string& session_id,
    std::vector<ApbConfig>& configs) {
    return ApbConfigStore().load(session_id, configs);
}

StoreResult ApbManager::create_apb(
    const std::string& session_id,
    const ApbConfig& config) {
    return ApbConfigStore().create(session_id, config);
}

StoreResult ApbManager::delete_apb(
    const std::string& session_id,
    const std::string& name) {
    return ApbConfigStore().erase(session_id, name);
}

StoreResult ApbManager::get_apb(
    const std::string& session_id,
    const std::string& name,
    ApbConfig& config) {
    return ApbConfigStore().get(session_id, name, config);
}

StoreResult ApbManager::get_latest_apb(
    const std::string& session_id,
    std::string& name) {
    return ApbConfigStore().get_latest(session_id, name);
}

StoreResult ApbManager::list_all(
    const std::string& session_id,
    std::vector<ApbConfig>& configs) {
    return ApbConfigStore().list(session_id, configs);
}

} // namespace xdebug_waveform
