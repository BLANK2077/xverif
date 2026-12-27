#include "ahb_phase_decoder.h"

#include "../common/hex_value.h"

#include <cctype>

namespace xdebug_waveform {
namespace {

std::string normalize_hex(const std::string& value) {
    std::string text;
    text.reserve(value.size());
    for (char ch : value) {
        text.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch))));
    }
    std::size_t first = text.find_first_not_of('0');
    if (first == std::string::npos) return "0";
    return text.substr(first);
}

bool is_xz(const std::string& value) {
    for (char ch : value) {
        const char lower = static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch)));
        if (lower == 'x' || lower == 'z' || lower == 'u' || lower == 'w' ||
            lower == '-') {
            return true;
        }
    }
    return false;
}

}  // namespace

AhbPhaseDecoder::AhbPhaseDecoder(const AhbConfig& config,
                                 const AhbSignalSlots& slots,
                                 const AhbSignalWidths& widths)
    : config_(config), slots_(slots), widths_(widths) {}

bool AhbPhaseDecoder::is_high(const std::string& value) {
    if (value.empty()) return false;
    if (is_xz(value)) return false;
    return normalize_hex(value) != "0";
}

bool AhbPhaseDecoder::htrans_accepts_address(const std::string& htrans) {
    if (htrans.empty() || is_xz(htrans)) return false;
    const std::string normalized = normalize_hex(htrans);
    // HTRANS encoding: NONSEQ = 2'b10, SEQ = 2'b11.
    return normalized == "2" || normalized == "3";
}

std::uint32_t AhbPhaseDecoder::burst_length_for(const std::string& hburst,
                                                bool present) {
    if (!present || hburst.empty() || is_xz(hburst)) return 1;
    const std::string normalized = normalize_hex(hburst);
    // HBURST: 0 SINGLE, 1 INCR (undefined length), 2/3 = 4 beats,
    // 4/5 = 8 beats, 6/7 = 16 beats.
    if (normalized == "0") return 1;
    if (normalized == "1") return 0;
    if (normalized == "2" || normalized == "3") return 4;
    if (normalized == "4" || normalized == "5") return 8;
    if (normalized == "6" || normalized == "7") return 16;
    return 1;
}

std::string AhbPhaseDecoder::value_at(const std::vector<std::string>& values,
                                      int index) const {
    if (index < 0 || static_cast<std::size_t>(index) >= values.size())
        return std::string();
    return values[static_cast<std::size_t>(index)];
}

bool AhbPhaseDecoder::on_edge(npiFsdbTime time,
                              const std::vector<std::string>& values,
                              AhbTransfer& out) {
    if (slots_.reset >= 0 &&
        reset_is_active(config_.reset, value_at(values, slots_.reset))) {
        if (pending_.valid) ++dropped_pending_;
        pending_ = PendingAddress();
        pending_wait_ = 0;
        beat_index_ = 0;
        return false;
    }

    const bool ready = is_high(value_at(values, slots_.hready));

    bool completed = false;
    if (pending_.valid) {
        if (ready) completed = true;
        else ++pending_wait_;
    }

    if (completed) {
        out = AhbTransfer();
        out.seq = ++seq_;
        out.addr_time = pending_.addr_time;
        out.time = time;
        out.addr = pending_.addr;
        out.burst = pending_.burst;
        out.size = pending_.size;
        out.prot = pending_.prot;
        out.nonsec = pending_.nonsec;
        out.has_burst = slots_.hburst >= 0;
        out.has_size = slots_.hsize >= 0;
        out.has_prot = slots_.hprot >= 0;
        out.has_nonsec = slots_.hnonsec >= 0;
        out.prot_width = widths_.prot;
        out.nonsec_width = widths_.nonsec;
        out.addr_signal = config_.haddr;
        out.addr_width = widths_.addr;
        out.burst_width = widths_.burst;
        out.size_width = widths_.size;
        out.is_write = pending_.is_write;
        out.beat_index = pending_.beat_index;
        out.burst_length = pending_.burst_length;
        out.wait_cycles = pending_wait_;

        const std::string hwdata = value_at(values, slots_.hwdata);
        const std::string hrdata = value_at(values, slots_.hrdata);
        out.data = pending_.is_write ? hwdata : hrdata;
        out.data_signal = pending_.is_write ? config_.hwdata : config_.hrdata;
        out.data_width =
            pending_.is_write ? widths_.data_write : widths_.data_read;

        out.has_numeric_addr = parse_hex_u64(out.addr, out.numeric_addr);

        out.has_error = false;
        if (slots_.hresp >= 0) {
            const std::string hresp = value_at(values, slots_.hresp);
            out.has_error = !(hresp.empty() || is_xz(hresp) ||
                              normalize_hex(hresp) == "0");
        }

        pending_ = PendingAddress();
        pending_wait_ = 0;
    }

    if (!ready) return completed;

    const std::string htrans = value_at(values, slots_.htrans);
    if (!htrans_accepts_address(htrans)) return completed;

    const bool sequential = normalize_hex(htrans) == "3";
    PendingAddress next;
    next.valid = true;
    next.addr_time = time;
    next.addr = value_at(values, slots_.haddr);
    next.burst = slots_.hburst >= 0
                     ? value_at(values, slots_.hburst)
                     : std::string();
    next.size = slots_.hsize >= 0 ? value_at(values, slots_.hsize)
                                  : std::string();
    next.prot = slots_.hprot >= 0 ? value_at(values, slots_.hprot)
                                  : std::string();
    next.nonsec = slots_.hnonsec >= 0 ? value_at(values, slots_.hnonsec)
                                      : std::string();
    next.is_write = is_high(value_at(values, slots_.hwrite));
    next.burst_length = burst_length_for(next.burst, slots_.hburst >= 0);
    next.beat_index = sequential ? (beat_index_ + 1U) : 0U;
    if (next.burst_length == 1) next.beat_index = 0;

    beat_index_ = next.beat_index;
    pending_ = next;
    pending_wait_ = 0;
    return completed;
}

}  // namespace xdebug_waveform
