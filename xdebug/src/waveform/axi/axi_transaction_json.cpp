#include "axi_transaction_json.h"

#include "axi_attribute_facts.h"
#include "../common/security_state.h"
#include "core/npi/time_contract.h"
#include "core/value/logic_value.h"

namespace xdebug_waveform {

namespace {

std::string rendered(const std::string& raw, int width) {
    return xdebug_core::render_logic_value(
        xdebug_core::logic_value_from_fsdb_raw(raw, 'h', width));
}

void add_attribute(AxiJson& out, const char* name, AttributeState state) {
    if (state == AttributeState::Unknown) return;
    out[name] = state == AttributeState::Yes;
}

// AXI derived protocol facts. All of them degrade to "not emitted" when the
// underlying raw value is unavailable instead of guessing.
void add_protocol_facts(AxiJson& out, const AxiTransaction& txn) {
    const auto sec = security_from_bit(txn.prot, txn.has_prot, txn.security_bit);
    if (sec != SecurityState::Unknown) {
        out["security"] = security_state_text(sec);
    }
    const AttributeState privileged =
        attribute_from_bit(txn.prot, txn.has_prot, 0);
    if (privileged != AttributeState::Unknown) {
        out["privileged"] = privileged == AttributeState::Yes ? "privileged" : "unprivileged";
    }
    const AttributeState instruction =
        attribute_from_bit(txn.prot, txn.has_prot, 2);
    if (instruction != AttributeState::Unknown) {
        out["instruction"] = instruction == AttributeState::Yes ? "instruction" : "data";
    }

    add_attribute(out, "bufferable",
                  attribute_from_bit(txn.cache, txn.has_cache, 0));
    add_attribute(out, "cacheable",
                  attribute_from_bit(txn.cache, txn.has_cache, 1));
    add_attribute(out, "read_allocate",
                  attribute_from_bit(txn.cache, txn.has_cache, 2));
    add_attribute(out, "write_allocate",
                  attribute_from_bit(txn.cache, txn.has_cache, 3));
    add_attribute(out, "exclusive",
                  attribute_from_bit(txn.lock, txn.has_lock, 0));

    const AxiProtocolFacts facts = axi_protocol_facts(
        txn.addr, txn.len, txn.size, txn.data_width, txn.burst);
    if (facts.has_crosses_4kb && facts.crosses_4kb) out["crosses_4kb"] = true;
    if (facts.has_is_unaligned && facts.is_unaligned) out["is_unaligned"] = true;
    if (facts.has_is_narrow && facts.is_narrow) out["is_narrow"] = true;
}

} // namespace

AxiJson axi_transaction_to_json(npiFsdbFileHandle file,
                                const AxiTransaction& txn,
                                bool include_data,
                                bool include_first_beat) {
    AxiJson out;
    out["direction"] = txn.is_write ? "write" : "read";
    if (txn.is_write) out["phase_order"] = txn.phase_order;
    out["latency"] = xdebug_core::format_duration(
        file, txn.resp_time >= txn.addr_time ? txn.resp_time - txn.addr_time : 0);
    if (txn.response_dependency_violation) {
        out["response_dependency_violation"] = true;
    }

    AxiJson address;
    if (txn.has_addr_valid_begin_time)
        address["valid_begin_time"] = xdebug_core::format_time(file, txn.addr_valid_begin_time);
    address["handshake_time"] = xdebug_core::format_time(file, txn.addr_time);
    address["addr"] = rendered(txn.addr, txn.addr_width);
    address["id"] = rendered(txn.id, txn.id_width);
    address["len"] = rendered(txn.len, txn.len_width);
    address["size"] = rendered(txn.size, txn.size_width);
    address["burst"] = rendered(txn.burst, txn.burst_width);
    if (txn.has_prot) address["prot"] = rendered(txn.prot, txn.prot_width);
    if (txn.has_cache) address["cache"] = rendered(txn.cache, txn.cache_width);
    if (txn.has_lock) address["lock"] = rendered(txn.lock, txn.lock_width);
    if (txn.has_qos) address["qos"] = rendered(txn.qos, txn.qos_width);
    if (txn.has_region)
        address["region"] = rendered(txn.region, txn.region_width);
    if (txn.has_addr_user)
        address["user"] = rendered(txn.addr_user, txn.addr_user_width);
    out["address"] = std::move(address);

    add_protocol_facts(out, txn);

    if (!txn.data_handshake_times.empty() || !txn.data.empty()) {
        AxiJson data;
        if (txn.has_first_data_valid_begin_time)
            data["valid_begin_time"] = xdebug_core::format_time(
                file, txn.first_data_valid_begin_time);
        data["first_handshake_time"] = xdebug_core::format_time(file, txn.first_data_time);
        data["last_handshake_time"] = xdebug_core::format_time(file, txn.last_data_time);
        data["beat_count"] = txn.data.size();
        if (txn.expected_beat_count != txn.data.size()) {
            data["expected_beat_count"] = txn.expected_beat_count;
        }
        const auto beat_json = [&](size_t i) {
            AxiJson beat = {
                {"index", i + 1},
                {"handshake_time", xdebug_core::format_time(
                    file, i < txn.data_handshake_times.size()
                        ? txn.data_handshake_times[i]
                        : txn.first_data_time)},
                {"data", rendered(txn.data[i], txn.data_width)},
            };
            if (txn.is_write && i < txn.wstrb.size())
                beat["wstrb"] = rendered(
                    txn.wstrb[i], txn.wstrb_width);
            if (txn.has_data_user && i < txn.data_user.size())
                beat["user"] = rendered(
                    txn.data_user[i], txn.data_user_width);
            if (!txn.is_write && i < txn.data_resp.size())
                beat["resp"] = rendered(
                    txn.data_resp[i], txn.resp_width);
            const bool expected_last = (i + 1 == txn.data.size());
            const bool actual_last = i < txn.data_last.size()
                ? txn.data_last[i]
                : expected_last;
            if (actual_last != expected_last) {
                beat["last"] = actual_last;
            }
            return beat;
        };
        if (include_data) {
            AxiJson beats = AxiJson::array();
            for (size_t i = 0; i < txn.data.size(); ++i) {
                beats.push_back(beat_json(i));
            }
            data["beats"] = std::move(beats);
        } else if (include_first_beat && !txn.data.empty()) {
            data["first_beat"] = beat_json(0);
        }
        out["data"] = std::move(data);
    }

    out["response"] = {
        {"handshake_time", xdebug_core::format_time(file, txn.resp_time)},
        {"resp", rendered(txn.resp, txn.resp_width)},
    };
    if (txn.has_resp_user)
        out["response"]["user"] =
            rendered(txn.resp_user, txn.resp_user_width);
    return out;
}

} // namespace xdebug_waveform
