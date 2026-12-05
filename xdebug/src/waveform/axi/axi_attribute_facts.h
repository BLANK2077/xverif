#pragma once

#include "../common/security_state.h"

#include <cstdint>
#include <string>

namespace xdebug_waveform {

// AXI protocol facts derived from the address channel. Each fact carries a
// "has_" flag so an unavailable input degrades to "not published" instead of
// guessing.
struct AxiProtocolFacts {
    bool has_crosses_4kb = false;
    bool crosses_4kb = false;
    bool has_is_unaligned = false;
    bool is_unaligned = false;
    bool has_is_narrow = false;
    bool is_narrow = false;
};

inline AxiProtocolFacts axi_protocol_facts(const std::string& addr_raw,
                                           const std::string& len_raw,
                                           const std::string& size_raw,
                                           int data_width_bits) {
    AxiProtocolFacts facts;
    uint64_t addr = 0;
    uint64_t len = 0;
    uint64_t size = 0;
    if (!raw_hex_to_uint64(addr_raw, addr) ||
        !raw_hex_to_uint64(len_raw, len) ||
        !raw_hex_to_uint64(size_raw, size)) {
        return facts;
    }
    // AxSIZE above 6 (>64B) or an implausible AxLEN is treated as unknown.
    if (size > 6 || len >= (1ULL << 20)) return facts;
    const uint64_t bytes = (len + 1ULL) << size;
    if (bytes == 0 || addr + bytes - 1ULL < addr) return facts;
    const uint64_t start_line = addr & ~static_cast<uint64_t>(0xFFF);
    const uint64_t end_line =
        (addr + bytes - 1ULL) & ~static_cast<uint64_t>(0xFFF);
    facts.has_crosses_4kb = true;
    facts.crosses_4kb = start_line != end_line;
    facts.has_is_unaligned = true;
    facts.is_unaligned = (addr & ((1ULL << size) - 1ULL)) != 0;
    if (data_width_bits > 0) {
        facts.has_is_narrow = true;
        facts.is_narrow = (1ULL << size) <
            static_cast<uint64_t>(data_width_bits) / 8ULL;
    }
    return facts;
}

}  // namespace xdebug_waveform
