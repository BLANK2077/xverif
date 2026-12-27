#include "apb_transaction_json.h"

#include "../common/security_state.h"
#include "core/value/logic_value.h"

namespace xdebug_waveform {
namespace {

std::string rendered_value(const std::string& raw, int width) {
    return xdebug_core::render_logic_value(
        xdebug_core::logic_value_from_fsdb_raw(raw, 'h', width));
}

}  // namespace

void append_apb_attribute_json(nlohmann::ordered_json& out,
                               npiFsdbFileHandle,
                               const ApbTransaction& transaction) {
    if (transaction.has_pstrb) {
        out["pstrb"] =
            rendered_value(transaction.pstrb, transaction.pstrb_width);
    }
    if (transaction.has_pprot) {
        out["pprot"] =
            rendered_value(transaction.pprot, transaction.pprot_width);
    }
    const auto sec = security_from_bit(
        transaction.pprot, transaction.has_pprot, transaction.security_bit);
    if (sec != SecurityState::Unknown) {
        out["security"] = security_state_text(sec);
    }
}

}  // namespace xdebug_waveform
