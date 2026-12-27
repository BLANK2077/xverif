#include "../server_internal.h"
#include "../../export/waveform_exporter.h"
#include "../../common/security_state.h"
#include "../../apb/apb_transaction_json.h"
#include "../../axi/axi_transaction_json.h"

namespace xdebug_waveform {

StoreResult read_apb_from_registry(
    const std::string& session_id,
    const char* name,
    xdebug_waveform::ApbConfig& out_config) {
    xdebug_waveform::ApbManager am;
    return am.get_apb(session_id, name, out_config);
}

StoreResult read_ahb_from_registry(
    const std::string& session_id,
    const char* name,
    xdebug_waveform::AhbConfig& out_config) {
    xdebug_waveform::AhbManager am;
    return am.get_ahb(session_id, name, out_config);
}

StoreResult read_axi_from_registry(
    const std::string& session_id,
    const char* name,
    xdebug_waveform::AxiConfig& out_config) {
    xdebug_waveform::AxiManager am;
    return am.get_axi(session_id, name, out_config);
}

std::string format_apb_txn(const xdebug_waveform::ApbTransaction* txn) {
    if (!txn) return "";
    return "time=" + format_time(txn->time) + " addr='h" + txn->addr + " data='h" + txn->data;
}

std::string format_apb_txn_with_type(const xdebug_waveform::ApbTransaction* txn) {
    if (!txn) return "";
    return "time=" + format_time(txn->time) + " type=" + (txn->is_write ? "WR" : "RD")
           + " addr='h" + txn->addr + " data='h" + txn->data;
}

std::string format_apb_count_json(size_t count) {
    Json j;
    j["count"] = count;
    return json_response(j);
}

Json apb_txn_to_json(const xdebug_waveform::ApbTransaction* txn, bool include_type) {
    Json j;
    if (!txn) return j;
    j["time"] = format_time(txn->time);
    if (include_type) j["direction"] = txn->is_write ? "write" : "read";
    j["addr"] = xdebug_core::render_logic_value(
        xdebug_core::logic_value_from_fsdb_raw(txn->addr, 'h', txn->addr_width));
    j["data"] = xdebug_core::render_logic_value(
        xdebug_core::logic_value_from_fsdb_raw(txn->data, 'h', txn->data_width));
    if (txn->has_error) j["has_error"] = true;
    xdebug_waveform::append_apb_attribute_json(j, g_fsdb_file, *txn);
    return j;
}

Json ahb_txn_to_json(const xdebug_waveform::AhbTransfer* txn, bool include_type) {
    Json j;
    if (!txn) return j;
    j["time"] = format_time(txn->time);
    j["addr_time"] = format_time(txn->addr_time);
    if (include_type) j["direction"] = txn->is_write ? "write" : "read";
    j["addr"] = xdebug_core::render_logic_value(
        xdebug_core::logic_value_from_fsdb_raw(txn->addr, 'h', txn->addr_width));
    j["data"] = xdebug_core::render_logic_value(
        xdebug_core::logic_value_from_fsdb_raw(txn->data, 'h', txn->data_width));
    if (txn->has_burst) {
        j["burst"] = xdebug_core::render_logic_value(
            xdebug_core::logic_value_from_fsdb_raw(txn->burst, 'h', txn->burst_width));
    }
    if (txn->has_size) {
        j["size"] = xdebug_core::render_logic_value(
            xdebug_core::logic_value_from_fsdb_raw(txn->size, 'h', txn->size_width));
    }
    if (txn->burst_length > 1 || txn->beat_index > 0) {
        j["beat_index"] = txn->beat_index;
        j["burst_length"] = txn->burst_length;
    }
    if (txn->wait_cycles > 0) j["wait_cycles"] = txn->wait_cycles;
    if (txn->has_error) j["has_error"] = true;
    if (txn->has_prot)
        j["prot"] = xdebug_core::render_logic_value(
            xdebug_core::logic_value_from_fsdb_raw(txn->prot, 'h',
                                                   txn->prot_width));
    if (txn->has_nonsec)
        j["nonsec"] = xdebug_core::render_logic_value(
            xdebug_core::logic_value_from_fsdb_raw(txn->nonsec, 'h',
                                                   txn->nonsec_width));
    const auto sec = xdebug_waveform::security_from_lsb(txn->nonsec, txn->has_nonsec);
    if (sec != xdebug_waveform::SecurityState::Unknown) {
        j["security"] = xdebug_waveform::security_state_text(sec);
    }
    return j;
}

std::string format_apb_txn_json(const xdebug_waveform::ApbTransaction* txn) {
    if (!txn) return std::string(END_MARKER);
    Json j = apb_txn_to_json(txn, false);
    return json_response(j);
}

std::string format_apb_txn_json_with_type(const xdebug_waveform::ApbTransaction* txn) {
    if (!txn) return std::string(END_MARKER);
    Json j = apb_txn_to_json(txn, true);
    return json_response(j);
}

bool ensure_axi_analyzed(int client_fd, const char* name) {
    xdebug_waveform::AxiConfig config;
    StoreResult stored =
        read_axi_from_registry(g_session_id, name, config);
    if (!require_store_result(client_fd, stored)) return false;
    if (!g_axi_analyzer.analyze(name, g_fsdb_file, config)) {
        std::string err = std::string(ERROR_PREFIX) + "Failed to analyze AXI: " + name + "\n" + END_MARKER;
        send_all(client_fd, err.c_str(), err.length());
        return false;
    }
    return true;
}

Json json_array_hex(const std::vector<std::string>& values) {
    Json out = Json::array();
    for (size_t i = 0; i < values.size(); ++i) {
        out.push_back("'h" + values[i]);
    }
    return out;
}

std::string format_axi_txn(const xdebug_waveform::AxiTransaction* txn) {
    if (!txn) return "";
    std::string out = "addr_time=" + format_time(txn->addr_time)
        + " type=" + (txn->is_write ? "WR" : "RD")
        + " id='h" + txn->id
        + " addr='h" + txn->addr
        + " len='h" + txn->len
        + " beats=" + std::to_string(txn->data.size())
        + " first_data_time=" + format_time(txn->first_data_time)
        + " last_data_time=" + format_time(txn->last_data_time)
        + " resp_time=" + format_time(txn->resp_time)
        + " resp='h" + txn->resp;
    if (!txn->data.empty()) out += " data0='h" + txn->data.front();
    return out;
}

Json axi_txn_to_json(const xdebug_waveform::AxiTransaction* txn, bool include_data) {
    if (!txn) return Json();
    return axi_transaction_to_json(g_fsdb_file, *txn, include_data);
}

std::string format_axi_txn_json(const xdebug_waveform::AxiTransaction* txn) {
    if (!txn) return std::string(END_MARKER);
    Json j = axi_txn_to_json(txn, true);
    return json_response(j);
}


}  // namespace xdebug_waveform
