#include "service/engine_action_handler.h"
#include "service/engine_action_registry.h"
#include "service/engine_globals.h"
#include "protocol_action_helpers.h"
#include "protocol_statistics_filter.h"
#include "waveform/io/fsdb_value_reader.h"
#include "core/output/completeness.h"

#include "waveform/axi/axi_analyzer.h"
#include "waveform/axi/axi_manager.h"

#include <memory>

namespace xdebug_design {
namespace {

class AxiStatisticsHandler : public EngineActionHandler {
public:
    const char* action_name() const override { return "axi.statistics"; }
    bool needs_design() const override { return false; }
    bool needs_waveform() const override { return true; }

    Json run(
        ContractBoundRequest& request,
        EngineActionContext&) const override {
        using namespace xdebug_waveform;
        auto args = request.args();
        const std::string name = args.value("name", std::string());
        if (name.empty()) return protocol_missing_name_error(action_name(), "axi");

        StatisticsFilter filter;
        StatisticsFilterError filter_error;
        Json filter_args = Json::object();
        if (args["filter"].exists()) {
            filter_args["filter"] = args["filter"].consume_subtree(
                "axi_statistics_filter_parser");
        }
        if (!parse_statistics_filter(
                filter_args, true, filter, filter_error, true, true))
            return protocol_invalid_arg_error(
                action_name(), filter_error.invalid_arg, filter_error.message,
                filter_error.expected);

        AxiConfig config;
        ProtocolEnsureResult ensured = ensure_axi_analyzed(name, config);
        if (!ensured.ok()) {
            if (ensured.status == ProtocolEnsureStatus::ConfigNotFound)
                return protocol_config_not_found_error(
                    action_name(), "axi", name);
            if (ensured.status == ProtocolEnsureStatus::StoreError)
                return make_config_store_error(ensured.store);
            if (!g_axi_analyzer.last_cache_error().empty())
                return make_analysis_cache_error(
                    g_axi_analyzer.last_cache_error());
            return protocol_analyze_error(action_name(), "axi", name,
                                          ensured.message);
        }

        if (filter.address_mode != StatisticsAddressMode::None &&
            !g_axi_analyzer.ensure_address_index(name))
            return make_analysis_cache_error(
                g_axi_analyzer.last_cache_error());
        if (filter.has_ids && !g_axi_analyzer.ensure_id_index(name))
            return make_analysis_cache_error(
                g_axi_analyzer.last_cache_error());

        const AxiResult* result = g_axi_analyzer.get_result(name);
        if (!result)
            return protocol_analyze_error(action_name(), "axi", name,
                                          "canonical AXI result unavailable");

        size_t matched_read = 0;
        size_t matched_write = 0;
        size_t matched_secure = 0;
        size_t matched_nonsecure = 0;
        size_t matched_exclusive = 0;
        size_t matched_cacheable = 0;
        size_t unresolved = 0;
        size_t unresolved_security = 0;
        for (const AxiTransaction& transaction : result->all) {
            const auto security = xdebug_waveform::security_from_bit(
                transaction.prot, transaction.has_prot,
                transaction.security_bit);
            const auto exclusive = xdebug_waveform::attribute_from_bit(
                transaction.lock, transaction.has_lock, 0);
            const auto cacheable = xdebug_waveform::attribute_from_bit(
                transaction.cache, transaction.has_cache, 1);
            if (filter.has_security &&
                security == xdebug_waveform::SecurityState::Unknown)
                ++unresolved_security;
            const StatisticsMatch match = match_statistics_transaction(
                filter, {transaction.is_write, transaction.addr, transaction.id,
                         security, exclusive, cacheable,
                         transaction.addr_width, transaction.id_width});
            if (match == StatisticsMatch::Unresolved) {
                ++unresolved;
            } else if (match == StatisticsMatch::Yes) {
                if (transaction.is_write) ++matched_write;
                else ++matched_read;
                if (security == xdebug_waveform::SecurityState::Secure)
                    ++matched_secure;
                else if (security == xdebug_waveform::SecurityState::NonSecure)
                    ++matched_nonsecure;
                if (exclusive == xdebug_waveform::AttributeState::Yes)
                    ++matched_exclusive;
                if (cacheable == xdebug_waveform::AttributeState::Yes)
                    ++matched_cacheable;
            }
        }

        const AxiDiagnostics& diagnostics = result->diagnostics;
        const bool ambiguous = unresolved > 0 || !diagnostics.analysis_complete;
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
            {"matched_exclusive_count", matched_exclusive},
            {"matched_cacheable_count", matched_cacheable},
            {"filter_applied", filter.filter_applied},
            {"analysis_quality", ambiguous ? "ambiguous" : "complete"},
            {"full_scan_count", diagnostics.full_scan_count},
        };
        xdebug_core::set_completeness(
            out["summary"],
            diagnostics.analysis_complete,
            diagnostics.analysis_complete,
            false,
            matched_count,
            matched_count,
            diagnostics.analysis_complete
                ? std::vector<std::string>{}
                : std::vector<std::string>{"analysis_transactions"});
        const FsdbSignalWidth awaddr =
            fsdb_signal_width(g_fsdb_file, config.awaddr);
        const FsdbSignalWidth araddr =
            fsdb_signal_width(g_fsdb_file, config.araddr);
        const FsdbSignalWidth awid =
            fsdb_signal_width(g_fsdb_file, config.awid);
        const FsdbSignalWidth arid =
            fsdb_signal_width(g_fsdb_file, config.arid);
        auto select_width = [&](const FsdbSignalWidth& write,
                                const FsdbSignalWidth& read) {
            if (filter.direction == StatisticsDirection::Write)
                return write.reliable ? write.width : 0;
            if (filter.direction == StatisticsDirection::Read)
                return read.reliable ? read.width : 0;
            return write.reliable && read.reliable &&
                   write.width == read.width ? write.width : 0;
        };
        out["filter"] = statistics_filter_json(
            filter, true, select_width(awaddr, araddr),
            select_width(awid, arid));
        if (filter.direction == StatisticsDirection::All) {
            Json width_diagnostics = Json::array();
            if (awaddr.reliable && araddr.reliable &&
                awaddr.width != araddr.width) {
                for (size_t index = 0; index < filter.address_values.size();
                     ++index) {
                    width_diagnostics.push_back({
                        {"signal", nullptr},
                        {"role", "filter.addresses[" +
                             std::to_string(index) + "]"},
                        {"reason", "conflicting_signal_widths"}});
                }
            }
            if (awid.reliable && arid.reliable &&
                awid.width != arid.width) {
                for (size_t index = 0; index < filter.ids.size(); ++index) {
                    width_diagnostics.push_back({
                        {"signal", nullptr},
                        {"role", "filter.ids[" + std::to_string(index) + "]"},
                        {"reason", "conflicting_signal_widths"}});
                }
            }
            if (!width_diagnostics.empty())
                out["summary"]["width_diagnostics"] = width_diagnostics;
        }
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

std::unique_ptr<EngineActionHandler> make_axi_statistics_handler() {
    return std::unique_ptr<EngineActionHandler>(new AxiStatisticsHandler);
}

}  // namespace xdebug_design
