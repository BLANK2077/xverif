#pragma once

#include "core/session/transport_common.h"

#include <string>

namespace xdebug_core {

inline bool is_uds_transport(const std::string& transport) {
    return transport.empty() || transport == "uds";
}

} // namespace xdebug_core
