#include "ahb_transaction_json.h"

#include "core/npi/time_contract.h"
#include "../common/security_state.h"
#include "core/value/logic_value.h"

namespace xdebug_waveform {
namespace {

std::string rendered_value(const std::string& raw, int width) {
    return xdebug_core::render_logic_value(
        xdebug_core::logic_value_from_fsdb_raw(raw, 'h', width));
}

}  // namespace

nlohmann::ordered_json ahb_transaction_json(npiFsdbFileHandle fsdb,
                                            const AhbTransfer& transaction) {
    nlohmann::ordered_json out{
        {"time", xdebug_core::format_time(fsdb, transaction.time)},
        {"addr_time", xdebug_core::format_time(fsdb, transaction.addr_time)},
        {"direction", transaction.is_write ? "write" : "read"},
        {"addr", rendered_value(transaction.addr, transaction.addr_width)},
        {"data", rendered_value(transaction.data, transaction.data_width)}};
    if (transaction.has_burst) {
        out["burst"] = rendered_value(transaction.burst, transaction.burst_width);
    }
    if (transaction.has_size) {
        out["size"] = rendered_value(transaction.size, transaction.size_width);
    }
    out["beat_index"] = transaction.beat_index;
    out["burst_length"] = transaction.burst_length;
    out["wait_cycles"] = transaction.wait_cycles;
    out["has_error"] = transaction.has_error;
    if (transaction.has_prot) {
        out["prot"] = rendered_value(transaction.prot, transaction.prot_width);
    }
    if (transaction.has_nonsec) {
        out["nonsec"] =
            rendered_value(transaction.nonsec, transaction.nonsec_width);
    }
    out["security"] = security_state_text(security_from_lsb(
        transaction.nonsec, transaction.has_nonsec));
    return out;
}

}  // namespace xdebug_waveform
