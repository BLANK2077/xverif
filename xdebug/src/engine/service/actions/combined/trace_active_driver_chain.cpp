#include "service/engine_action_handler.h"
#include "service/engine_globals.h"
#include "service/trace_source_path_formatter.h"
#include "service/offset_args.h"

#include "core/npi/time_contract.h"
#include "core/schema/runtime_schema_validator.h"

#include "combined/active_trace_service.h"
#include "combined/active_trace_chain.h"
#include "core/ai/common_blocks.h"

#include <memory>
#include <string>

namespace xdebug_design {
namespace {

Json active_driver_chain_domain_request(
    ContractBoundRequest& request,
    const std::string& signal,
    const std::string& time) {
    Json projected = {
        {"args", {
            {"signal", signal},
            {"time", time},
        }},
        {"limits", Json::object()},
    };
    auto limits = request.limits();
    for (const char* key : {
             "max_depth",
             "max_nodes",
             "max_trace_signals",
         }) {
        ContractJsonView value = limits[key];
        if (value.exists()) {
            projected["limits"][key] = value.get<int>();
        }
    }
    return projected;
}

class ActiveDriverChainHandler : public EngineActionHandler {
public:
    const char* action_name() const override { return "trace.active_driver_chain"; }
    bool needs_design() const override { return true; }
    bool needs_waveform() const override { return true; }
    Json run(ContractBoundRequest& request, EngineActionContext& ctx) const override {
        auto args = request.args();
        std::string signal = args.value("signal", std::string());
        std::string requested_time = args.value("time", std::string());
        xdebug_waveform::Offset offset;
        bool has_offset = false;
        std::string read_time = requested_time;
        std::string origin_time;
        npiFsdbTime anchor = 0;
        {
            std::string time_error;
            xdebug_core::TimeParseOptions time_options;
            time_options.default_unit = "ns";
            if (!xdebug_core::parse_time(g_fsdb_file, requested_time,
                                         time_options, anchor, time_error)) {
                return make_handler_error(
                    "INVALID_TIME", time_error,
                    {{"invalid_arg", "args.time"},
                     {"expected", "time string with units such as 10ns"},
                     {"correct_example", xdebug_core::valid_request_example(action_name())},
                     {"next_actions", Json::array({"Provide args.time as a time string with units (for example 10ns)."})}});
            }
        }
        ContractJsonView offset_view = args["offset"];
        if (offset_view.exists()) {
            Json raw = offset_view.consume_subtree(
                "trace_active_driver_chain_offset_parser");
            Json offset_error;
            if (!parse_offset_object(g_fsdb_file, raw, "args.offset",
                                     offset, offset_error)) {
                return offset_error;
            }
            npiFsdbTime read_tick = 0;
            std::string resolve_error;
            if (!resolve_offset_read_time(g_fsdb_file, offset, anchor,
                                          read_tick, origin_time,
                                          resolve_error)) {
                return make_handler_error(
                    "OFFSET_OUT_OF_RANGE", resolve_error,
                    {{"invalid_arg", "args.offset"},
                     {"expected", "offset that resolves to a time inside the waveform window"},
                     {"correct_example", xdebug_core::valid_request_example(action_name())}});
            }
            read_time = xdebug_core::format_time(g_fsdb_file, read_tick);
            has_offset = true;
        }
        Json domain_request = active_driver_chain_domain_request(
            request,
            signal,
            read_time);
        Json raw = xdebug::build_active_driver_chain_payload(
            domain_request,
            g_daidir_path,
            g_fsdb_path,
            g_fsdb_file);
        if (raw.contains("error")) return raw;
        Json out = simplify_active_driver_chain_payload(raw,
                                                       signal,
                                                       requested_time,
                                                       trace_result_limit_from_request(request));
        if (has_offset) {
            out["summary"]["origin_time"] = origin_time;
            out["summary"]["offset"] =
                offset_echo_json(offset, false);
        }
        xdebug::append_common_blocks_to_payload(out);
        return out;
    }

    std::string render_xout(const Json& response) const override {
        return append_common_blocks_xout(
            render_source_path_xout(action_name(), response), response);
    }

};

} // namespace

std::unique_ptr<EngineActionHandler> make_trace_active_driver_chain_handler() {
    return std::unique_ptr<EngineActionHandler>(new ActiveDriverChainHandler);
}

} // namespace xdebug_design
