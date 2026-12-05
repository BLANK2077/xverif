#pragma once

#include "ahb_phase_decoder.h"
#include "json.hpp"
#include "npi_fsdb.h"

namespace xdebug_waveform {

// Canonical JSON projection of one completed AHB transfer. query, cursor and
// export all render the same field set so the public response never drifts
// between actions.
nlohmann::ordered_json ahb_transaction_json(npiFsdbFileHandle fsdb,
                                            const AhbTransfer& transaction);

}  // namespace xdebug_waveform
