#pragma once

#include "../common/clock_sampling.h"
#include "../common/reset_config.h"

#include <string>

namespace xdebug_waveform {

struct ApbConfig {
    std::string name;
    std::string paddr;
    std::string pwdata;
    std::string prdata;
    std::string pwrite;
    std::string penable;
    std::string psel;
    std::string pready;
    std::string pslverr;
    // Optional APB4/APB5 attributes. Only consumed when the interface names
    // them; a missing signal means the attribute is not observable.
    std::string pstrb;
    std::string pprot;
    // Which PPROT bit carries the secure/non-secure attribute. Arm APB puts it
    // on bit 0; some VIP interfaces expose it on a different bit.
    int security_bit = 0;
    ClockSampleSpec clock_sample;
    ResetConfig reset;
};

} // namespace xdebug_waveform
