#pragma once

#include "json.hpp"

#include "npi_fsdb.h"
#include "waveform/io/offset.h"

#include <string>

namespace xdebug_waveform {

using OffsetJson = nlohmann::ordered_json;

// Parse one structured offset object shared by public actions and configs:
//   {"unit":"cycle","cycles":2,"clock":"top.clk","edge":"posedge"}
//   {"unit":"time","duration":"5ns"}
// Returns a human-readable error string on failure.  Callers own the public
// error shape.
bool parse_offset_object(npiFsdbFileHandle fsdb, const OffsetJson& raw,
                         Offset& out, std::string& error);

// Echo object for the response summary.  Absolute-time offsets carry the D6
// discouragement only when the request also supplies clock context.
OffsetJson offset_echo_json(const Offset& offset, bool has_clock_context);

} // namespace xdebug_waveform
