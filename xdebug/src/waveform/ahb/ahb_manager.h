#pragma once

#include "ahb_config.h"
#include "waveform/common/versioned_json_store.h"

#include <string>
#include <vector>

namespace xdebug_waveform {

// Per-session persistence for saved AHB interface configurations.
class AhbManager {
public:
    StoreResult create_ahb(const std::string& session_id,
                           const AhbConfig& config);
    StoreResult delete_ahb(const std::string& session_id,
                           const std::string& name);
    StoreResult get_ahb(const std::string& session_id, const std::string& name,
                        AhbConfig& config);
    StoreResult get_latest_ahb(const std::string& session_id,
                               std::string& name);
    StoreResult list_all(const std::string& session_id,
                         std::vector<AhbConfig>& configs);

private:
    StoreResult load_session(const std::string& session_id,
                             std::vector<AhbConfig>& configs);
};

}  // namespace xdebug_waveform
