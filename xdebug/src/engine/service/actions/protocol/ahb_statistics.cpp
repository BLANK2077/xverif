#include "service/engine_action_handler.h"
#include "service/engine_action_registry.h"
#include "service/engine_globals.h"
#include "protocol_action_helpers.h"
#include "protocol_statistics_filter.h"
#include "waveform/io/fsdb_value_reader.h"
#include "core/output/completeness.h"

#include "waveform/ahb/ahb_analyzer.h"
#include "waveform/ahb/ahb_manager.h"

#include <memory>
#include <string>

namespace xdebug_design {
namespace {

class AhbStatisticsHandler : public EngineActionHandler {
public:
    const char* action_name() const override { return "ahb.statistics"; }
    bool needs_design() const override { return false; }
    bool needs_waveform() const override { return true; }

    Json run(ContractBoundRequest& request,
             EngineActionContext&) const override {
        using namespace xdebug_waveform;
        auto args = request.args();
        const std::string name = args.value("name", std::string());
        if (name.empty()) return protocol_missing_name_error(action_name(), "ahb");

        StatisticsFilter filter;
        StatisticsFilterError filter_error;
        Json filter_args = Json::object();
        if (args["filter"].exists()) {
            filter_args["filter"] =
                args["filter"].consume_subtree("ahb_statistics_filter_parser");
        }
        if (!parse_statistics_filter(filter_args, false, filter,
                                     filter_error, true)) {
            return protocol_invalid_arg_error(
                action_name(), filter_error.invalid_arg,
                filter_error.message, filter_error.expected);
        }

        AhbConfig config;
        ProtocolEnsureResult ensured = ensure_ahb_analyzed(name, config);
        if (!ensured.ok()) {
            if (ensured.status == ProtocolEnsureStatus::ConfigNotFound)
                return protocol_config_not_found_error(action_name(), "ahb",
                                                       name);
            if (ensured.status == ProtocolEnsureStatus::StoreError)
                return make_config_store_error(ensured.store);
            if (!g_ahb_analyzer.last_cache_error().empty())
                return make_analysis_cache_error(
                    g_ahb_analyzer.last_cache_error());
            return protocol_analyze_error(action_name(), "ahb", name,
                                          ensured.message);
        }

        const AhbResult* result = g_ahb_analyzer.get_result(name);
        if (!result)
            return protocol_analyze_error(action_name(), "ahb", name,
                                          "canonical AHB result unavailable");

        size_t matched_read = 0;
        size_t matched_write = 0;
        size_t unresolved = 0;
        size_t error_count = 0;
        size_t total_wait_cycles = 0;
        size_t matched_secure = 0;
        size_t matched_nonsecure = 0;
        size_t unresolved_security = 0;
        for (const AhbTransfer* transaction : result->all) {
            if (!transaction) continue;
            const auto security = xdebug_waveform::security_from_lsb(
                transaction->nonsec, transaction->has_nonsec);
            if (filter.has_security &&
                security == xdebug_waveform::SecurityState::Unknown) {
                ++unresolved_security;
            }
            const StatisticsMatch match = match_statistics_transaction(
                filter, {transaction->is_write, transaction->addr,
                         std::string(), security,
                         xdebug_waveform::AttributeState::Unknown,
                         xdebug_waveform::AttributeState::Unknown,
                         transaction->addr_width, 0});
            if (match == StatisticsMatch::Unresolved) {
                ++unresolved;
            } else if (match == StatisticsMatch::Yes) {
                if (transaction->is_write) ++matched_write;
                else ++matched_read;
                if (transaction->has_error) ++error_count;
                total_wait_cycles += transaction->wait_cycles;
                if (security == xdebug_waveform::SecurityState::Secure)
                    ++matched_secure;
                else if (security == xdebug_waveform::SecurityState::NonSecure)
                    ++matched_nonsecure;
            }
        }

        const AhbDiagnostics& diagnostics = result->diagnostics;
        const bool ambiguous =
            unresolved > 0 || !diagnostics.analysis_complete;
        const size_t matched_count = matched_read + matched_write;
        Json out;
        out["summary"] = {
            {"name", name},
            {"scanned_transaction_count", result->all.size()},
            {"matched_transaction_count", matched_count},
            {"matched_read_count", matched_read},
            {"matched_write_count", matched_write},
            {"unresolved_transaction_count", unresolved},
            {"matched_secure_count", matched_secure},
            {"matched_nonsecure_count", matched_nonsecure},
            {"unresolved_security_count", unresolved_security},
            {"error_transaction_count", error_count},
            {"dropped_pending_count", diagnostics.dropped_pending},
            {"total_wait_cycles", total_wait_cycles},
            {"filter_applied", filter.filter_applied},
            {"analysis_quality", ambiguous ? "ambiguous" : "complete"},
            {"full_scan_count", diagnostics.full_scan_count},
        };
        xdebug_core::set_completeness(
            out["summary"], diagnostics.analysis_complete,
            diagnostics.analysis_complete, false, matched_count,
            matched_count,
            diagnostics.analysis_complete
                ? std::vector<std::string>{}
                : std::vector<std::string>{"analysis_transactions"});
        const FsdbSignalWidth address_width =
            fsdb_signal_width(g_fsdb_file, config.haddr);
        out["filter"] = statistics_filter_json(
            filter, false,
            address_width.reliable ? address_width.width : 0);
        if (unresolved > 0) {
            out["notes"] = {{"unresolved_transaction_count",
                             statistics_unresolved_note()}};
        }
        return out;
    }

    std::string render_xout(const Json& response) const override {
        return render_statistics_xout(action_name(), response);
    }
};

}  // namespace

std::unique_ptr<EngineActionHandler> make_ahb_statistics_handler() {
    return std::unique_ptr<EngineActionHandler>(new AhbStatisticsHandler);
}

}  // namespace xdebug_design
