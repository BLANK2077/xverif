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
    // Which PPROT bit carries the secure/non-secure attribute. ARM AMBA
    // APB4/APB5 puts security on PPROT[1] (PPROT[0] is privileged).
    int security_bit = 1;
    ClockSampleSpec clock_sample;
    ResetConfig reset;
};

} // namespace xdebug_waveform
