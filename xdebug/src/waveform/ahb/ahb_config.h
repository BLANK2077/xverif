#pragma once

#include "../common/clock_sampling.h"
#include "../common/reset_config.h"

#include <string>

namespace xdebug_waveform {

// AHB interface signal mapping.
//
// Required signals describe one master -> slave view of the bus: the address
// phase (haddr/htrans/hwrite) and the pipelined data phase (hready/hresp plus
// the write or read data bus).
//
// Optional signals cover AHB5/AHB-Lite attributes. They are only sampled and
// published when the loaded configuration names them, mirroring how APB treats
// pready/pslverr.
struct AhbConfig {
    std::string name;
    // Required
    std::string haddr;
    std::string htrans;
    std::string hwrite;
    std::string hready;
    std::string hresp;
    std::string hwdata;
    std::string hrdata;
    // Optional burst attributes. Only signals that change the published
    // transfer fields are part of the public contract; AHB5 attribute signals
    // such as HPROT/HMASTER/hwstrb are intentionally not accepted yet.
    std::string hburst;
    std::string hsize;
    // Security/protection attributes. HNONSEC and HPROT are available on the
    // AHB-Lite interface without enabling AHB5.
    std::string hprot;
    std::string hnonsec;
    // Sampling
    ClockSampleSpec clock_sample;
    ResetConfig reset;
};

}  // namespace xdebug_waveform
