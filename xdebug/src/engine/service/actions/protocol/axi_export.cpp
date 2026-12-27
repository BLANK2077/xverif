#include "service/engine_action_handler.h"
#include "service/engine_action_registry.h"
#include "service/config_store_error.h"
#include "service/engine_globals.h"
#include "protocol_action_helpers.h"

#include "waveform/apb/apb_manager.h"
#include "waveform/apb/apb_analyzer.h"
#include "waveform/axi/axi_manager.h"
#include "waveform/axi/axi_analyzer.h"
#include "waveform/axi/axi_exporter.h"
#include "waveform/common/xdebug_waveform_paths.h"
#include "waveform/io/fsdb_value_reader.h"
#include "core/value/logic_value.h"
#include "core/output/completeness.h"

#include <atomic>
#include <chrono>
#include <fstream>
#include <memory>
#include <ctime>
#include <sstream>
#include <algorithm>
#include <unistd.h>

namespace xdebug_design {
namespace {
class AxiExportHandler : public EngineActionHandler {
public:
    const char* action_name() const override { return "axi.export"; }
    bool needs_design() const override { return false; }
    bool needs_waveform() const override { return true; }

protected:
    Json project_xout_summary(const Json& summary) const override {
        return project_xout_summary_fields_with_nonzero(
            summary,
            {"name", "status", "write_count", "read_count", "output",
             "requested_range", "scanned_range", "scan_complete",
             "analysis_complete", "response_truncated", "total_count",
             "returned_count", "truncation_scopes"},
            {"incomplete_write_count", "incomplete_read_count",
             "buffered_w_beat_count", "buffered_w_burst_count",
             "orphan_w_beat_count", "orphan_b_count", "orphan_r_beat_count",
             "response_dependency_violation_count",
             "beat_count_mismatch_count"});
    }

public:
    Json run(
        ContractBoundRequest& request,
        EngineActionContext& ctx) const override {
        using namespace xdebug_waveform;
        auto args = request.args();
        std::string name = args.value("name", "");
        if (name.empty()) return protocol_missing_name_error(action_name(), "axi");

        AxiManager am;
        AxiConfig cfg;
        StoreResult loaded = am.get_axi(g_session_id, name, cfg);
        if (loaded.status == StoreStatus::NotFound)
            return protocol_config_not_found_error(action_name(), "axi", name);
        if (!loaded.ok()) return make_config_store_error(loaded);

        auto time_range = args["time_range"];
        std::string begin_s;
        std::string end_s;
        if (time_range.is_object()) {
            begin_s = time_range.value("begin", std::string());
            end_s = time_range.value("end", std::string());
        }
        if (begin_s.empty() || end_s.empty())
            return make_handler_error(
                "MISSING_FIELD",
                "axi.export requires args.time_range.begin/end",
                {{"invalid_arg", "args.time_range"},
                 {"expected", "args.time_range.begin and args.time_range.end"},
                 {"correct_example", protocol_action_example(action_name())}});

        npiFsdbTime begin = 0, end = 0;
        std::string time_err;
        if (!parse_user_time(begin_s.c_str(), false, begin, time_err))
            return protocol_time_error(action_name(), "args.time_range.begin", time_err);
        if (!parse_user_time(end_s.c_str(), true, end, time_err))
            return protocol_time_error(action_name(), "args.time_range.end", time_err);
        if (end < begin)
            return protocol_time_error(action_name(), "args.time_range",
                                       "axi.export end time is before begin time");

        auto output = args["output"];
        std::string format = output.value("file_format", std::string("tsv"));
        std::string output_prefix = output.value("path", std::string());
        if (output.contains("file_format") && output_prefix.empty())
            return protocol_invalid_arg_error(
                action_name(), "args.output.file_format",
                "output.file_format requires a non-empty output.path",
                "output object with both path and file_format");
        if (format != "tsv" && format != "csv")
            return protocol_invalid_enum_error(
                action_name(), "args.output.file_format",
                "output.file_format must be tsv or csv",
                Json::array({"tsv", "csv"}));

        if (output_prefix.empty()) {
            static std::atomic<uint64_t> export_seq{0};
            const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            std::ostringstream oss;
            oss << xdebug_waveform_axi_exports_dir(g_session_id)
                << "/" << name << "_" << begin << "_" << end
                << "_" << now_ms << "_" << static_cast<long long>(getpid())
                << "_" << ++export_seq;
            output_prefix = oss.str();
        }

        AxiExporter exporter;
        AxiExportResult result;
        result.format = format;
        std::string error;
        if (!analyze_axi_config(name, cfg, error)) {
            if (!g_axi_analyzer.last_cache_error().empty())
                return make_analysis_cache_error(
                    g_axi_analyzer.last_cache_error());
            return make_handler_error("ACTION_FAILED", error,
                                      {{"cause_code", "ANALYZE_FAILED"},
                                       {"correct_example", protocol_action_example(action_name())}});
        }
        const AxiResult* canonical = g_axi_analyzer.get_result(name);
        if (!canonical)
            return make_handler_error("ACTION_FAILED", "AXI canonical result unavailable: " + name,
                                      {{"cause_code", "ANALYZE_FAILED"},
                                       {"correct_example", protocol_action_example(action_name())}});
        exporter.build(*canonical, cfg, begin, end, result);
        result.format = format;

        Json summary = {{"name", name},
                        {"write_count", result.writes.size()},
                        {"read_count", result.reads.size()},
                        {"status", "written"},
                        {"sample_count", result.sample_count},
                        {"full_scan_count", result.full_scan_count},
                        {"incomplete_write_count", result.incomplete_write_count},
                        {"incomplete_read_count", result.incomplete_read_count},
                        {"buffered_w_beat_count", result.buffered_w_beat_count},
                        {"buffered_w_burst_count", result.buffered_w_burst_count},
                        {"orphan_w_beat_count", result.orphan_w_beat_count},
                        {"orphan_b_count", result.orphan_b_count},
                        {"orphan_r_beat_count", result.orphan_r_beat_count},
                        {"response_dependency_violation_count", result.response_dependency_violation_count},
                        {"requested_range", {{"begin", format_time(begin)}, {"end", format_time(end)}}},
                        {"scanned_range", {{"begin", format_time(result.scan_begin)},
                                            {"end", format_time(result.scan_end)}}}};

        std::string write_file, read_file, meta_file;
        if (!exporter.write_files(output_prefix, result, write_file, read_file, meta_file, error))
            return make_handler_error("ACTION_FAILED", error,
                                      {{"cause_code", "EXPORT_FAILED"},
                                       {"invalid_arg", "args.output.path"},
                                       {"expected", "writable output path prefix"},
                                       {"correct_example", protocol_action_example(action_name())}});

        Json out;
        summary["output"] = {{"path", output_prefix},
                             {"write_path", write_file},
                             {"read_path", read_file},
                             {"meta_path", meta_file},
                             {"file_format", format}};
        const std::size_t total_count =
            result.writes.size() + result.reads.size();
        xdebug_core::set_completeness(
            summary,
            result.analysis_complete,
            result.analysis_complete,
            false,
            total_count,
            total_count,
            result.analysis_complete
                ? std::vector<std::string>{}
                : std::vector<std::string>{"analysis_transactions"});
        out["summary"] = summary;
        return out;
    }
};

}  // namespace

std::unique_ptr<EngineActionHandler> make_axi_export_handler() {
    return std::unique_ptr<EngineActionHandler>(new AxiExportHandler);
}

}  // namespace xdebug_design
