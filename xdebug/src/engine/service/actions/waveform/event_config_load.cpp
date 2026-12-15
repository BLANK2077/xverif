#include "service/engine_action_handler.h"
#include "service/engine_action_registry.h"
#include "service/config_store_error.h"
#include "service/engine_globals.h"
#include "event_action_helpers.h"
#include "waveform_action_error_helpers.h"

#include "design/protocol/protocol.h"
#include "waveform/io/fsdb_value_reader.h"
#include "waveform/event/event_manager.h"
#include "waveform/event/event_analyzer.h"
#include "waveform/list/list_manager.h"
#include "waveform/list/signal_list.h"
#include "waveform/export/waveform_exporter.h"
#include "waveform/common/xdebug_waveform_paths.h"
#include "waveform/service/action_support.h"
#include "waveform/service/rc_generator.h"
#include "core/value/logic_value.h"
#include "core/npi/time_contract.h"

#include "npi.h"
#include "npi_fsdb.h"
#include "npi_L1.h"
#include "npi_hdl.h"

#include <fstream>
#include <memory>
#include <algorithm>
#include <map>
#include <sstream>
#include <vector>

namespace xdebug_design {
namespace {
class EventConfigLoadHandler : public EngineActionHandler {
public:
    const char* action_name() const override { return "event.config.load"; }
    bool needs_design() const override { return false; }
    bool needs_waveform() const override { return true; }
    bool include_xout_summary() const override { return false; }
    Json run(ContractBoundRequest& request, EngineActionContext& ctx) const override {
        using namespace xdebug_waveform;
        auto args = request.args();
        std::string name = args.value("name", "");
        if (name.empty())
            return event_missing_field_error("event.config.load", "args.name", "event config name");

        Json config_args = Json::object();
        ContractJsonView config_path = args["config_path"];
        if (!config_path.exists() ||
            config_path.get<std::string>().empty()) {
            return event_missing_field_error(
                action_name(),
                "args.config_path",
                "non-empty path to a persisted event config JSON document");
        }
        config_args["config_path"] =
            config_path.get<std::string>();
        nlohmann::json cfg_j; std::string err;
        if (!load_config_from_args(config_args, cfg_j, err))
            return make_handler_error(
                "INVALID_ARGUMENT",
                err,
                {{"invalid_arg", "args.config_path"},
                 {"expected", "readable persisted config path with valid event config content"},
                 {"correct_example", event_config_example("event.config.load")},
                 {"example_note", "Example only; load config first, then use event.find or event.export with args.name."}});

        EventConfig cfg;
        if (!parse_event_config(cfg_j, cfg, err))
            return make_handler_error(
                "INVALID_ARGUMENT",
                err,
                {{"invalid_arg", "args.config_path"},
                 {"expected", "strict event config with clock/signals compatible with the active waveform"},
                 {"correct_example", event_config_example("event.config.load")}});
        cfg.name = name;

        npiFsdbSigHandle clock_handle = npi_fsdb_sig_by_name(
            xdebug_waveform::g_fsdb_file,
            cfg.clock_sample.clock.c_str(),
            nullptr);
        if (xdebug_waveform::fsdb_signal_is_aggregate_root(clock_handle)) {
            return waveform_aggregate_signal_error(
                action_name(), "args.config_path", cfg.clock_sample.clock);
        }
        if (cfg.has_reset) {
            npiFsdbSigHandle reset_handle = npi_fsdb_sig_by_name(
                xdebug_waveform::g_fsdb_file,
                cfg.reset.signal.c_str(),
                nullptr);
            if (xdebug_waveform::fsdb_signal_is_aggregate_root(reset_handle)) {
                return waveform_aggregate_signal_error(
                    action_name(), "args.config_path", cfg.reset.signal);
            }
        }
        for (const auto& signal : cfg.signals) {
            npiFsdbSigHandle handle = npi_fsdb_sig_by_name(
                xdebug_waveform::g_fsdb_file,
                signal.second.c_str(),
                nullptr);
            if (xdebug_waveform::fsdb_signal_is_aggregate_root(handle)) {
                return waveform_aggregate_signal_error(
                    action_name(),
                    "config.signals." + signal.first,
                    signal.second);
            }
        }

        EventManager em;
        StoreResult created =
            em.create_event(g_session_id, g_fsdb_file_path, cfg);
        if (!created.ok()) return make_config_store_error(created);

        Json out;
        out["summary"] = {{"status", "loaded"}};
        out["config"] = event_config_json(cfg);
        return out;
    }
};

}  // namespace

std::unique_ptr<EngineActionHandler> make_event_config_load_handler() {
    return std::unique_ptr<EngineActionHandler>(new EventConfigLoadHandler);
}

}  // namespace xdebug_design
