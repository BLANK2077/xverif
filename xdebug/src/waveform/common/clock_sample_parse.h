#pragma once

#include "json.hpp"
#include "waveform/common/clock_sampling.h"

#include <string>

namespace xdebug_waveform {

using ClockSampleJson = nlohmann::ordered_json;

struct ClockSampleParseOptions {
    // Human-readable owner prefix used in error messages ("" for action args).
    std::string owner;
    bool require_clock = true;
    bool allow_edge_semantics = false;
    bool reject_sample_point_for_negedge = false;
};

// Unified parser for the `clock`/`edge`/`sample_point`/`edge_semantics` subset
// shared by action args and inline/stored protocol/stream/event configs.  It
// only parses and validates; it never changes sampling arbitration, grouping or
// edge detection.
//
// `failed_field` is the object-relative field name that caused the failure
// ("clock", "edge", "sample_point", "edge_semantics", or a legacy field name);
// an empty value means a general object-level error.
bool parse_clock_sample_fields(const ClockSampleJson& object,
                               const ClockSampleParseOptions& options,
                               ClockSampleSpec& spec,
                               std::string& failed_field,
                               std::string& error);

} // namespace xdebug_waveform
