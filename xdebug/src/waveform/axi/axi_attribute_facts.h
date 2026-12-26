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
                                           int data_width_bits,
                                           const std::string& burst_raw = std::string()) {
    AxiProtocolFacts facts;
    uint64_t addr = 0;
    uint64_t len = 0;
    uint64_t size = 0;
    if (!raw_hex_to_uint64(addr_raw, addr) ||
        !raw_hex_to_uint64(len_raw, len) ||
        !raw_hex_to_uint64(size_raw, size)) {
        return facts;
    }
    // AXI4 AxSIZE covers 0..7 (1B..128B); values above 7 or implausible AxLEN
    // are treated as unknown.
    if (size > 7 || len >= (1ULL << 20)) return facts;
    const uint64_t beat_bytes = 1ULL << size;
    const uint64_t aligned_addr = addr & ~(beat_bytes - 1ULL);
    const uint64_t bytes = (len + 1ULL) << size;
    if (bytes == 0 || aligned_addr + bytes - 1ULL < aligned_addr) return facts;
    uint64_t burst = 1;  // default INCR when burst is omitted
    bool has_known_burst = burst_raw.empty();
    if (!burst_raw.empty()) {
        has_known_burst = raw_hex_to_uint64(burst_raw, burst) && burst <= 2;
    }
    if (has_known_burst) {
        facts.has_crosses_4kb = true;
        if (burst == 0) {
            // FIXED burst stays within the aligned container of beat_bytes.
            facts.crosses_4kb = false;
        } else if (burst == 2) {
            // WRAP burst wraps within (len + 1) * beat_bytes aligned boundary.
            const uint64_t wrap_start = (addr / bytes) * bytes;
            const uint64_t wrap_end = wrap_start + bytes - 1ULL;
            facts.crosses_4kb = (wrap_start & ~static_cast<uint64_t>(0xFFF)) !=
                                (wrap_end & ~static_cast<uint64_t>(0xFFF));
        } else {
            // INCR: first beat accesses addr..aligned_addr+beat_bytes-1; last
            // beat ends at aligned_addr + (len + 1) * beat_bytes - 1.
            const uint64_t start_line = addr & ~static_cast<uint64_t>(0xFFF);
            const uint64_t end_line =
                (aligned_addr + bytes - 1ULL) & ~static_cast<uint64_t>(0xFFF);
            facts.crosses_4kb = start_line != end_line;
        }
    }
    facts.has_is_unaligned = true;
    facts.is_unaligned = (addr & (beat_bytes - 1ULL)) != 0;
    if (data_width_bits > 0) {
        facts.has_is_narrow = true;
        facts.is_narrow = beat_bytes <
            static_cast<uint64_t>(data_width_bits) / 8ULL;
    }
    return facts;
}

}  // namespace xdebug_waveform
