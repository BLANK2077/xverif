#include "service/engine_action_handler.h"
#include "service/engine_action_registry.h"
#include "service/config_store_error.h"
#include "service/engine_globals.h"
#include "protocol_action_helpers.h"

#include "waveform/ahb/ahb_analyzer.h"
#include "waveform/ahb/ahb_manager.h"

#include <memory>
#include <string>
#include <vector>

namespace xdebug_design {
namespace {
class AhbConfigListHandler : public EngineActionHandler {
public:
    const char* action_name() const override { return "ahb.config.list"; }
    bool needs_design() const override { return false; }
    bool needs_waveform() const override { return true; }
    bool include_xout_summary() const override { return false; }
    Json run(ContractBoundRequest& request,
             EngineActionContext&) const override {
        auto args = request.args();
        std::string name = args.value("name", "");
        xdebug_waveform::AhbManager manager;
        if (name.empty()) {
            std::vector<xdebug_waveform::AhbConfig> configs;
            xdebug_waveform::StoreResult listed =
                manager.list_all(xdebug_waveform::g_session_id, configs);
            if (!listed.ok()) return make_config_store_error(listed);
            Json arr = Json::array();
            for (const auto& cfg : configs) arr.push_back(ahb_config_json(cfg));
            return Json{{"summary", {{"count", configs.size()}}},
                        {"configs", arr}};
        }
        xdebug_waveform::AhbConfig cfg;
        xdebug_waveform::StoreResult loaded =
            manager.get_ahb(xdebug_waveform::g_session_id, name, cfg);
        if (loaded.status == xdebug_waveform::StoreStatus::NotFound)
            return protocol_config_not_found_error(action_name(), "ahb", name);
        if (!loaded.ok()) return make_config_store_error(loaded);
        Json out;
        out["summary"] = {{"name", name}, {"status", "found"}};
        out["config"] = ahb_config_json(cfg);
        return out;
    }
};

}  // namespace

std::unique_ptr<EngineActionHandler> make_ahb_config_list_handler() {
    return std::unique_ptr<EngineActionHandler>(new AhbConfigListHandler);
}

}  // namespace xdebug_design
