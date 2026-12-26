#include "axi_manager.h"

#include "../common/protocol_config_store.h"
#include "../common/xdebug_waveform_paths.h"

#include <utility>

namespace xdebug_waveform {
namespace {

const std::vector<std::string>& axi_signal_fields() {
    static const std::vector<std::string> fields = {
        "awaddr", "awid", "awlen", "awsize", "awburst",
        "awvalid", "awready",
        "wdata", "wstrb", "wlast", "wvalid", "wready",
        "bid", "bresp", "bvalid", "bready",
        "araddr", "arid", "arlen", "arsize", "arburst",
        "arvalid", "arready",
        "rid", "rdata", "rresp", "rlast", "rvalid", "rready"
    };
    return fields;
}

const std::vector<std::string>& axi_optional_signal_fields() {
    static const std::vector<std::string> fields = {
        "awprot", "awcache", "awlock", "awqos", "awregion", "awuser",
        "arprot", "arcache", "arlock", "arqos", "arregion", "aruser",
        "wuser", "buser", "ruser"
    };
    return fields;
}

std::vector<std::string*> axi_optional_targets(AxiConfig& config) {
    return {&config.awprot, &config.awcache, &config.awlock, &config.awqos,
            &config.awregion, &config.awuser, &config.arprot, &config.arcache,
            &config.arlock, &config.arqos, &config.arregion, &config.aruser,
            &config.wuser, &config.buser, &config.ruser};
}

std::vector<const std::string*> axi_optional_values(const AxiConfig& config) {
    return {&config.awprot, &config.awcache, &config.awlock, &config.awqos,
            &config.awregion, &config.awuser, &config.arprot, &config.arcache,
            &config.arlock, &config.arqos, &config.arregion, &config.aruser,
            &config.wuser, &config.buser, &config.ruser};
}

StoreJson axi_to_json(const AxiConfig& config) {
    StoreJson value = {
        {"name", config.name},
        {"awaddr", config.awaddr},
        {"awid", config.awid},
        {"awlen", config.awlen},
        {"awsize", config.awsize},
        {"awburst", config.awburst},
        {"awvalid", config.awvalid},
        {"awready", config.awready},
        {"wdata", config.wdata},
        {"wstrb", config.wstrb},
        {"wlast", config.wlast},
        {"wvalid", config.wvalid},
        {"wready", config.wready},
        {"bid", config.bid},
        {"bresp", config.bresp},
        {"bvalid", config.bvalid},
        {"bready", config.bready},
        {"araddr", config.araddr},
        {"arid", config.arid},
        {"arlen", config.arlen},
        {"arsize", config.arsize},
        {"arburst", config.arburst},
        {"arvalid", config.arvalid},
        {"arready", config.arready},
        {"rid", config.rid},
        {"rdata", config.rdata},
        {"rresp", config.rresp},
        {"rlast", config.rlast},
        {"rvalid", config.rvalid},
        {"rready", config.rready},
        {"clock", config.clock_sample.clock},
        {"reset", reset_config_json(config.reset)},
        {"edge", clock_edge_kind_text(config.clock_sample.edge)}
    };
    if (config.clock_sample.edge != ClockEdgeKind::Negedge) {
        value["sample_point"] =
            clock_sample_point_text(config.clock_sample.sample_point);
    }
    const auto& names = axi_optional_signal_fields();
    const auto values = axi_optional_values(config);
    for (size_t i = 0; i < names.size(); ++i) {
        if (!values[i]->empty()) value[names[i]] = *values[i];
    }
    value["security_bit"] = config.security_bit;
    return value;
}

bool json_to_axi(
    const StoreJson& value,
    AxiConfig& config,
    std::string& error) {
    if (!value.is_object()) {
        error = "AXI config must be an object";
        return false;
    }

    const bool has_sample_point = value.contains("sample_point");
    const bool has_security_bit = value.contains("security_bit");
    size_t optional_present = 0;
    for (const auto& field : axi_optional_signal_fields()) {
        if (!value.contains(field)) continue;
        if (!value[field].is_string() || value[field].get<std::string>().empty()) {
            error =
                std::string(
                    "AXI optional config field must be a non-empty string: ") +
                field;
            return false;
        }
        ++optional_present;
    }
    const size_t expected_fields =
        1U + axi_signal_fields().size() + 3U +
        (has_sample_point ? 1U : 0U) + optional_present +
        (has_security_bit ? 1U : 0U);
    if (value.size() != expected_fields) {
        error = "AXI config contains unknown or missing fields";
        return false;
    }
    for (const char* field : {"name", "clock", "reset", "edge"}) {
        if (!value.contains(field)) {
            error = std::string("AXI config is missing field: ") + field;
            return false;
        }
    }
    for (const auto& field : axi_signal_fields()) {
        if (!value.contains(field)) {
            error = "AXI config is missing field: " + field;
            return false;
        }
    }
    for (const char* field : {"name", "clock", "edge"}) {
        if (!value[field].is_string() ||
            value[field].get<std::string>().empty()) {
            error =
                std::string("AXI config field must be a non-empty string: ") +
                field;
            return false;
        }
    }
    for (const auto& field : axi_signal_fields()) {
        if (!value[field].is_string() ||
            value[field].get<std::string>().empty()) {
            error =
                "AXI config field must be a non-empty string: " + field;
            return false;
        }
    }

    config.name = value["name"].get<std::string>();
    config.awaddr = value["awaddr"].get<std::string>();
    config.awid = value["awid"].get<std::string>();
    config.awlen = value["awlen"].get<std::string>();
    config.awsize = value["awsize"].get<std::string>();
    config.awburst = value["awburst"].get<std::string>();
    config.awvalid = value["awvalid"].get<std::string>();
    config.awready = value["awready"].get<std::string>();
    config.wdata = value["wdata"].get<std::string>();
    config.wstrb = value["wstrb"].get<std::string>();
    config.wlast = value["wlast"].get<std::string>();
    config.wvalid = value["wvalid"].get<std::string>();
    config.wready = value["wready"].get<std::string>();
    config.bid = value["bid"].get<std::string>();
    config.bresp = value["bresp"].get<std::string>();
    config.bvalid = value["bvalid"].get<std::string>();
    config.bready = value["bready"].get<std::string>();
    config.araddr = value["araddr"].get<std::string>();
    config.arid = value["arid"].get<std::string>();
    config.arlen = value["arlen"].get<std::string>();
    config.arsize = value["arsize"].get<std::string>();
    config.arburst = value["arburst"].get<std::string>();
    config.arvalid = value["arvalid"].get<std::string>();
    config.arready = value["arready"].get<std::string>();
    config.rid = value["rid"].get<std::string>();
    config.rdata = value["rdata"].get<std::string>();
    config.rresp = value["rresp"].get<std::string>();
    config.rlast = value["rlast"].get<std::string>();
    config.rvalid = value["rvalid"].get<std::string>();
    config.rready = value["rready"].get<std::string>();
    {
        const auto& names = axi_optional_signal_fields();
        auto targets = axi_optional_targets(config);
        for (size_t i = 0; i < names.size(); ++i) {
            *targets[i] = value.contains(names[i])
                ? value[names[i]].get<std::string>()
                : std::string();
        }
    }
    if (has_security_bit) {
        if (!value["security_bit"].is_number_integer()) {
            error = "AXI security_bit must be an integer";
            return false;
        }
        const int bit = value["security_bit"].get<int>();
        if (bit < 0 || bit > 2) {
            error = "AXI security_bit must be 0, 1, or 2";
            return false;
        }
        config.security_bit = bit;
    } else {
        config.security_bit = 1;
    }
    config.clock_sample.clock = value["clock"].get<std::string>();

    std::string parse_error;
    if (!parse_reset_config(value["reset"], config.reset, parse_error)) {
        error = "AXI reset is invalid: " + parse_error;
        return false;
    }
    if (!parse_clock_edge_kind(
            value["edge"].get<std::string>(),
            config.clock_sample.edge,
            parse_error)) {
        error = "AXI edge is invalid: " + parse_error;
        return false;
    }
    if (config.clock_sample.edge == ClockEdgeKind::Negedge) {
        if (has_sample_point) {
            error = "AXI negedge config must not contain sample_point";
            return false;
        }
        config.clock_sample.has_sample_point = false;
    } else {
        if (!has_sample_point || !value["sample_point"].is_string()) {
            error = "AXI non-negedge config requires sample_point";
            return false;
        }
        config.clock_sample.has_sample_point = true;
        if (!parse_clock_sample_point_kind(
                value["sample_point"].get<std::string>(),
                config.clock_sample.sample_point,
                parse_error)) {
            error = "AXI sample_point is invalid: " + parse_error;
            return false;
        }
    }
    error.clear();
    return true;
}

struct AxiConfigPolicy {
    static const char* label() { return "AXI"; }

    static std::string store_path(const std::string& session_id) {
        return xdebug_waveform_axi_path(session_id);
    }

    static StoreJson to_json(const AxiConfig& config) {
        return axi_to_json(config);
    }

    static bool from_json(const StoreJson& value, AxiConfig& config,
                          std::string& error) {
        return json_to_axi(value, config, error);
    }
};

using AxiConfigStore = ProtocolConfigStore<AxiConfig, AxiConfigPolicy>;

} // namespace

StoreResult AxiManager::load_session(
    const std::string& session_id,
    std::vector<AxiConfig>& configs) {
    return AxiConfigStore().load(session_id, configs);
}

StoreResult AxiManager::create_axi(
    const std::string& session_id,
    const AxiConfig& config) {
    return AxiConfigStore().create(session_id, config);
}

StoreResult AxiManager::delete_axi(
    const std::string& session_id,
    const std::string& name) {
    return AxiConfigStore().erase(session_id, name);
}

StoreResult AxiManager::get_axi(
    const std::string& session_id,
    const std::string& name,
    AxiConfig& config) {
    return AxiConfigStore().get(session_id, name, config);
}

StoreResult AxiManager::get_latest_axi(
    const std::string& session_id,
    std::string& name) {
    return AxiConfigStore().get_latest(session_id, name);
}

StoreResult AxiManager::list_all(
    const std::string& session_id,
    std::vector<AxiConfig>& configs) {
    return AxiConfigStore().list(session_id, configs);
}

} // namespace xdebug_waveform
