#pragma once

#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace xdebug_waveform {

// Parse a raw hex value string coming from the FSDB hex-format sample path.
// Returns false for empty input, invalid/trailing characters (for example an
// all-X/Z sample or malformed suffix), or values overflowing uint64_t, so
// callers can distinguish "unknown" from zero.
inline bool parse_hex_u64(const std::string& text, std::uint64_t& out) {
    if (text.empty()) return false;
    if (!std::isxdigit(static_cast<unsigned char>(text[0]))) return false;
    const char* start = text.c_str();
    char* end = nullptr;
    errno = 0;
    const unsigned long long parsed = std::strtoull(start, &end, 16);
    if (end == start || *end != '\0' || errno == ERANGE) return false;
    out = static_cast<std::uint64_t>(parsed);
    return true;
}

}  // namespace xdebug_waveform
