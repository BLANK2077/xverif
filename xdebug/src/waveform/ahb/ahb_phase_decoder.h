#pragma once

#include "ahb_config.h"
#include "npi_fsdb.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xdebug_waveform {

// One completed AHB transfer.
//
// AHB pipelines the address phase (cycle N) and the data phase (cycle N+1,
// extended while HREADY is LOW). `addr_time` is the cycle where the address
// phase was accepted; `time` is the cycle where the data phase completed.
// `time` is the canonical time used for ordering, filtering and export, and
// matches the APB convention of publishing completion times.
struct AhbTransfer {
    std::uint64_t seq = 0;
    npiFsdbTime addr_time = 0;
    npiFsdbTime time = 0;
    std::string addr;
    std::string data;
    std::string burst;
    std::string size;
    std::string prot;
    std::string nonsec;
    std::string addr_signal;
    std::string data_signal;
    int addr_width = 0;
    int data_width = 0;
    int burst_width = 0;
    int size_width = 0;
    int prot_width = 0;
    int nonsec_width = 0;
    bool is_write = false;
    bool has_error = false;
    bool has_burst = false;
    bool has_size = false;
    bool has_prot = false;
    bool has_nonsec = false;
    bool has_numeric_addr = false;
    std::uint64_t numeric_addr = 0;
    std::uint32_t beat_index = 0;
    std::uint32_t burst_length = 1;
    std::uint32_t wait_cycles = 0;
};

// Index of each signal inside the per-edge sampled value vector. `-1` means the
// interface does not provide that signal.
struct AhbSignalSlots {
    int reset = -1;
    int haddr = -1;
    int htrans = -1;
    int hwrite = -1;
    int hready = -1;
    int hresp = -1;
    int hwdata = -1;
    int hrdata = -1;
    int hburst = -1;
    int hsize = -1;
    int hprot = -1;
    int hnonsec = -1;
};

struct AhbSignalWidths {
    int addr = 0;
    int data_write = 0;
    int data_read = 0;
    int burst = 0;
    int size = 0;
    int prot = 0;
    int nonsec = 0;
};

// Pure AHB address/data phase state machine.
//
// Deliberately free of NPI calls so the pipelining semantics can be unit
// tested without an FSDB. The analyzer feeds one clock-sampled edge at a time
// and publishes whatever the decoder returns.
class AhbPhaseDecoder {
public:
    AhbPhaseDecoder(const AhbConfig& config, const AhbSignalSlots& slots,
                    const AhbSignalWidths& widths);

    // Returns true and fills `out` when the data phase of a previously
    // accepted address phase completes at this edge.
    bool on_edge(npiFsdbTime time, const std::vector<std::string>& values,
                 AhbTransfer& out);

    // Pending address phases discarded by reset or by an unusable sample.
    std::size_t dropped_pending() const { return dropped_pending_; }

private:
    struct PendingAddress {
        bool valid = false;
        npiFsdbTime addr_time = 0;
        std::string addr;
        std::string burst;
        std::string size;
        std::string prot;
        std::string nonsec;
        bool is_write = false;
        std::uint32_t beat_index = 0;
        std::uint32_t burst_length = 1;
    };

    static bool is_high(const std::string& value);
    static bool htrans_accepts_address(const std::string& htrans);
    static std::uint32_t burst_length_for(const std::string& hburst,
                                          bool present);

    std::string value_at(const std::vector<std::string>& values,
                         int index) const;

    AhbConfig config_;
    AhbSignalSlots slots_;
    AhbSignalWidths widths_;
    PendingAddress pending_;
    std::uint32_t pending_wait_ = 0;
    std::uint32_t beat_index_ = 0;
    std::uint64_t seq_ = 0;
    std::size_t dropped_pending_ = 0;
};

}  // namespace xdebug_waveform
