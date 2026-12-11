#pragma once

#include "../common/clock_sampling.h"
#include "../common/reset_config.h"

#include <string>

namespace xdebug_waveform {

struct AxiConfig {
    std::string name;
    // Write Address
    std::string awaddr, awid, awlen, awsize, awburst;
    std::string awvalid, awready;
    // Write Data
    std::string wdata, wstrb, wlast, wvalid, wready;
    // Write Response
    std::string bid, bresp, bvalid, bready;
    // Read Address
    std::string araddr, arid, arlen, arsize, arburst;
    std::string arvalid, arready;
    // Read Data
    std::string rid, rdata, rresp, rlast, rvalid, rready;
    // Optional AXI4 sideband attributes. Only consumed when the interface names
    // them; an absent signal leaves the derived attribute unknown.
    std::string awprot, awcache, awlock, awqos, awregion, awuser;
    std::string arprot, arcache, arlock, arqos, arregion, aruser;
    std::string wuser, buser, ruser;
    // Which AxPROT bit carries secure/non-secure. Arm AXI uses bit 1.
    int security_bit = 1;
    // Common
    ClockSampleSpec clock_sample;
    ResetConfig reset;
};

} // namespace xdebug_waveform
