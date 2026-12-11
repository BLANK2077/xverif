#pragma once

#include <cstdint>
#include <cstdlib>
#include <string>

namespace xdebug_waveform {

// Parse a raw hex value string coming from the FSDB hex-format sample path.
// Returns false for empty input or input with no hex digits (for example an
// all-X/Z sample), so callers can distinguish "unknown" from zero.
inline bool parse_hex_u64(const std::string& text, std::uint64_t& out) {
    if (text.empty()) return false;
    const char* start = text.c_str();
    char* end = nullptr;
    out = std::strtoull(start, &end, 16);
    return end != start;
}

}  // namespace xdebug_waveform
