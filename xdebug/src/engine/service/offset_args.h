#pragma once

#include "json.hpp"

#include "npi_fsdb.h"
#include "waveform/io/offset.h"

#include <string>

namespace xdebug_design {

using Json = nlohmann::ordered_json;

// Parse one structured `offset` object:
//   {"unit":"cycle","cycles":2,"clock":"top.clk","edge":"posedge"}
//   {"unit":"time","duration":"5ns"}
// `arg_path` is the public request path used in error payloads.
bool parse_offset_object(npiFsdbFileHandle fsdb, const Json& raw,
                         const std::string& arg_path,
                         xdebug_waveform::Offset& out, Json& error);

// Echo object placed in the response summary when the request supplies an
// offset.  Absolute-time offsets get the D6 discouragement only when the
// request also carries clock context.
Json offset_echo_json(const xdebug_waveform::Offset& offset,
                      bool has_clock_context);

// Resolve the read time for a point-read action whose anchor is already parsed.
// `origin_time` is the formatted read time.  Returns false with a
// handler-ready message when the offset cannot be resolved.
bool resolve_offset_read_time(npiFsdbFileHandle fsdb,
                              const xdebug_waveform::Offset& offset,
                              npiFsdbTime anchor, npiFsdbTime& read_time,
                              std::string& origin_time, std::string& error);

} // namespace xdebug_design
