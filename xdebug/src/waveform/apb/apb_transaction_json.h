#pragma once

#include "apb_analyzer.h"
#include "json.hpp"
#include "npi_fsdb.h"

namespace xdebug_waveform {

// Append the optional APB4/APB5 attribute fields to a transaction projection.
// The caller keeps owning the action-specific base shape (is_write vs type vs
// direction); this helper only adds the shared attribute vocabulary so query,
// cursor, export and transfer_window cannot drift.
void append_apb_attribute_json(nlohmann::ordered_json& out,
                               npiFsdbFileHandle fsdb,
                               const ApbTransaction& transaction);

}  // namespace xdebug_waveform
