#include "service/engine_action_handler.h"
#include "service/engine_action_registry.h"
#include "service/engine_globals.h"
#include "service/config_store_error.h"
#include "api/text_response_builder.h"
#include "waveform_action_error_helpers.h"
#include "waveform_action_support.h"

#include "core/npi/time_contract.h"
#include "core/output/completeness.h"
#include "waveform/ahb/ahb_manager.h"
#include "waveform/apb/apb_manager.h"
#include "waveform/axi/axi_manager.h"
#include "waveform/common/clock_sampling.h"
#include "waveform/export/streaming_table_exporter.h"
#include "waveform/io/fsdb_value_reader.h"
#include "waveform/list/list_manager.h"
#include "waveform/service/action_support.h"

#include "npi_fsdb.h"
#include "npi_L1.h"

#include <limits>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace xdebug_design {
namespace {

Json table_source_not_found_error(const std::string& kind,
                                  const std::string& name) {
    return make_handler_error(
        "CONFIG_NOT_FOUND",
        kind + " config not found: " + name,
        {
            {"invalid_arg", "args." + kind},
            {"expected", "name of a loaded " + kind + " config"},
            {"missing_name", name},
            {"missing_resource", kind + " config"},
        });
}

void append_unique_nonempty(std::vector<std::string>& dst,
                            std::set<std::string>& seen,
                            const std::string& path) {
    if (path.empty()) return;
    if (seen.insert(path).second) {
        dst.push_back(path);
    }
}

bool collect_source_paths(ContractJsonView& args,
                          std::string& source_kind,
                          std::vector<std::string>& paths,
                          Json& error) {
    paths.clear();
    std::set<std::string> seen;

    const char* selectors[] = {"signals", "list", "axi", "apb", "ahb"};
    int present_count = 0;
    for (std::size_t i = 0; i < sizeof(selectors) / sizeof(selectors[0]); ++i) {
        if (args[selectors[i]].exists()) {
            ++present_count;
            source_kind = selectors[i];
        }
    }
    if (present_count != 1) {
        error = make_handler_error(
            "INVALID_REQUEST",
            "table.export requires exactly one signal source: signals, list, axi, apb, or ahb",
            {{"invalid_arg", "args"},
             {"expected", "exactly one of args.signals, args.list, args.axi, args.apb, or args.ahb"}});
        return false;
    }

    if (source_kind == "signals") {
        ContractJsonView raw = args["signals"];
        if (!raw.is_array() || raw.empty()) {
            error = make_handler_error(
                "INVALID_REQUEST",
                "table.export args.signals must be a non-empty array of signal paths",
                {{"invalid_arg", "args.signals"},
                 {"expected", "non-empty array of unique leaf signal paths"}});
            return false;
        }
        for (std::size_t i = 0; i < raw.size(); ++i) {
            ContractJsonView elem = raw[i];
            if (!elem.is_string()) {
                error = make_handler_error(
                    "INVALID_REQUEST",
                    "table.export args.signals items must be non-empty signal paths",
                    {{"invalid_arg", "args.signals[" + std::to_string(i) + "]"},
                     {"expected", "non-empty leaf signal path"}});
                return false;
            }
            const std::string p = elem.get<std::string>();
            if (p.empty()) {
                error = make_handler_error(
                    "INVALID_REQUEST",
                    "table.export args.signals items must be non-empty signal paths",
                    {{"invalid_arg", "args.signals[" + std::to_string(i) + "]"},
                     {"expected", "non-empty leaf signal path"}});
                return false;
            }
            if (!seen.insert(p).second) {
                error = make_handler_error(
                    "INVALID_REQUEST",
                    "table.export args.signals contains duplicate path: " + p,
                    {{"invalid_arg", "args.signals[" + std::to_string(i) + "]"},
                     {"expected", "unique leaf signal paths"}});
                return false;
            }
            paths.push_back(p);
        }
        return true;
    }

    if (source_kind == "list") {
        const std::string name = args.value("list", std::string());
        xdebug_waveform::SignalList lst;
        xdebug_waveform::ListManager manager;
        xdebug_waveform::StoreResult loaded =
            manager.get_list(xdebug_waveform::g_session_id, name, lst);
        if (loaded.status == xdebug_waveform::StoreStatus::NotFound) {
            error = table_source_not_found_error("list", name);
            return false;
        }
        if (!loaded.ok()) {
            error = make_config_store_error(loaded);
            return false;
        }
        for (const std::string& sig : lst.signals) {
            append_unique_nonempty(paths, seen, sig);
        }
    } else if (source_kind == "axi") {
        const std::string name = args.value("axi", std::string());
        xdebug_waveform::AxiConfig cfg;
        xdebug_waveform::AxiManager manager;
        xdebug_waveform::StoreResult loaded =
            manager.get_axi(xdebug_waveform::g_session_id, name, cfg);
        if (loaded.status == xdebug_waveform::StoreStatus::NotFound) {
            error = table_source_not_found_error("axi", name);
            return false;
        }
        if (!loaded.ok()) {
            error = make_config_store_error(loaded);
            return false;
        }
        append_unique_nonempty(paths, seen, cfg.clock_sample.clock);
        append_unique_nonempty(paths, seen, cfg.reset.signal);
        append_unique_nonempty(paths, seen, cfg.awaddr);
        append_unique_nonempty(paths, seen, cfg.awid);
        append_unique_nonempty(paths, seen, cfg.awlen);
        append_unique_nonempty(paths, seen, cfg.awsize);
        append_unique_nonempty(paths, seen, cfg.awburst);
        append_unique_nonempty(paths, seen, cfg.awvalid);
        append_unique_nonempty(paths, seen, cfg.awready);
        append_unique_nonempty(paths, seen, cfg.awprot);
        append_unique_nonempty(paths, seen, cfg.awcache);
        append_unique_nonempty(paths, seen, cfg.awlock);
        append_unique_nonempty(paths, seen, cfg.awqos);
        append_unique_nonempty(paths, seen, cfg.awregion);
        append_unique_nonempty(paths, seen, cfg.awuser);
        append_unique_nonempty(paths, seen, cfg.wdata);
        append_unique_nonempty(paths, seen, cfg.wstrb);
        append_unique_nonempty(paths, seen, cfg.wlast);
        append_unique_nonempty(paths, seen, cfg.wvalid);
        append_unique_nonempty(paths, seen, cfg.wready);
        append_unique_nonempty(paths, seen, cfg.wuser);
        append_unique_nonempty(paths, seen, cfg.bid);
        append_unique_nonempty(paths, seen, cfg.bresp);
        append_unique_nonempty(paths, seen, cfg.bvalid);
        append_unique_nonempty(paths, seen, cfg.bready);
        append_unique_nonempty(paths, seen, cfg.buser);
        append_unique_nonempty(paths, seen, cfg.araddr);
        append_unique_nonempty(paths, seen, cfg.arid);
        append_unique_nonempty(paths, seen, cfg.arlen);
        append_unique_nonempty(paths, seen, cfg.arsize);
        append_unique_nonempty(paths, seen, cfg.arburst);
        append_unique_nonempty(paths, seen, cfg.arvalid);
        append_unique_nonempty(paths, seen, cfg.arready);
        append_unique_nonempty(paths, seen, cfg.arprot);
        append_unique_nonempty(paths, seen, cfg.arcache);
        append_unique_nonempty(paths, seen, cfg.arlock);
        append_unique_nonempty(paths, seen, cfg.arqos);
        append_unique_nonempty(paths, seen, cfg.arregion);
        append_unique_nonempty(paths, seen, cfg.aruser);
        append_unique_nonempty(paths, seen, cfg.rid);
        append_unique_nonempty(paths, seen, cfg.rdata);
        append_unique_nonempty(paths, seen, cfg.rresp);
        append_unique_nonempty(paths, seen, cfg.rlast);
        append_unique_nonempty(paths, seen, cfg.rvalid);
        append_unique_nonempty(paths, seen, cfg.rready);
        append_unique_nonempty(paths, seen, cfg.ruser);
    } else if (source_kind == "apb") {
        const std::string name = args.value("apb", std::string());
        xdebug_waveform::ApbConfig cfg;
        xdebug_waveform::ApbManager manager;
        xdebug_waveform::StoreResult loaded =
            manager.get_apb(xdebug_waveform::g_session_id, name, cfg);
        if (loaded.status == xdebug_waveform::StoreStatus::NotFound) {
            error = table_source_not_found_error("apb", name);
            return false;
        }
        if (!loaded.ok()) {
            error = make_config_store_error(loaded);
            return false;
        }
        append_unique_nonempty(paths, seen, cfg.clock_sample.clock);
        append_unique_nonempty(paths, seen, cfg.reset.signal);
        append_unique_nonempty(paths, seen, cfg.paddr);
        append_unique_nonempty(paths, seen, cfg.psel);
        append_unique_nonempty(paths, seen, cfg.penable);
        append_unique_nonempty(paths, seen, cfg.pwrite);
        append_unique_nonempty(paths, seen, cfg.pwdata);
        append_unique_nonempty(paths, seen, cfg.prdata);
        append_unique_nonempty(paths, seen, cfg.pready);
        append_unique_nonempty(paths, seen, cfg.pslverr);
        append_unique_nonempty(paths, seen, cfg.pstrb);
        append_unique_nonempty(paths, seen, cfg.pprot);
    } else if (source_kind == "ahb") {
        const std::string name = args.value("ahb", std::string());
        xdebug_waveform::AhbConfig cfg;
        xdebug_waveform::AhbManager manager;
        xdebug_waveform::StoreResult loaded =
            manager.get_ahb(xdebug_waveform::g_session_id, name, cfg);
        if (loaded.status == xdebug_waveform::StoreStatus::NotFound) {
            error = table_source_not_found_error("ahb", name);
            return false;
        }
        if (!loaded.ok()) {
            error = make_config_store_error(loaded);
            return false;
        }
        append_unique_nonempty(paths, seen, cfg.clock_sample.clock);
        append_unique_nonempty(paths, seen, cfg.reset.signal);
        append_unique_nonempty(paths, seen, cfg.haddr);
        append_unique_nonempty(paths, seen, cfg.htrans);
        append_unique_nonempty(paths, seen, cfg.hwrite);
        append_unique_nonempty(paths, seen, cfg.hready);
        append_unique_nonempty(paths, seen, cfg.hresp);
        append_unique_nonempty(paths, seen, cfg.hwdata);
        append_unique_nonempty(paths, seen, cfg.hrdata);
        append_unique_nonempty(paths, seen, cfg.hburst);
        append_unique_nonempty(paths, seen, cfg.hsize);
        append_unique_nonempty(paths, seen, cfg.hprot);
        append_unique_nonempty(paths, seen, cfg.hnonsec);
    }

    if (paths.empty()) {
        error = make_handler_error(
            "INVALID_REQUEST",
            "selected signal source contains no signals to export",
            {{"invalid_arg", "args." + source_kind},
             {"expected", "non-empty signal source"}});
        return false;
    }
    return true;
}

class TableExportHandler : public EngineActionHandler {
public:
    const char* action_name() const override { return "table.export"; }
    bool needs_design() const override { return false; }
    bool needs_waveform() const override { return true; }

protected:
    Json project_xout_summary(const Json& summary) const override {
        return project_xout_summary_fields(
            summary,
            {"status", "source_kind", "signal_count", "sample_kind",
             "file_format", "value_format", "time_unit", "begin", "end",
             "row_count", "output_bytes", "output", "line_limit",
             "scan_complete", "analysis_complete", "response_truncated",
             "total_count", "returned_count", "truncation_scopes"});
    }

public:
    std::string render_xout(const Json& response) const override {
        xdebug::TextResponseBuilder out("table.export");
        const Json summary = response.value("summary", Json::object());
        const Json data = response.value("data", Json::object());

        out.emit_section("summary");
        const Json projected = project_xout_summary(summary);
        for (auto it = projected.begin(); it != projected.end(); ++it) {
            if (it.value().is_object()) {
                for (auto sub = it.value().begin(); sub != it.value().end(); ++sub) {
                    out.emit_kv(it.key() + "." + sub.key(),
                                xdebug::json_to_xout_value(sub.value()));
                }
            } else {
                out.emit_kv(it.key(), xdebug::json_to_xout_value(it.value()));
            }
        }

        const std::string status = summary.value("status", std::string());
        if (status == "preview" && data.contains("rows") && data["rows"].is_array()) {
            out.emit_section("preview");
            std::vector<std::string> headers;
            headers.push_back(data.value("time_column", std::string("time")));
            if (data.contains("columns") && data["columns"].is_array()) {
                for (const auto& col : data["columns"]) {
                    headers.push_back(col.value("path", std::string()));
                }
            }
            std::vector<std::vector<std::string> > rows;
            rows.reserve(data["rows"].size());
            for (const auto& r : data["rows"]) {
                if (!r.is_array()) continue;
                std::vector<std::string> cells;
                cells.reserve(r.size());
                for (const auto& c : r) {
                    cells.push_back(c.is_string() ? c.get<std::string>()
                                                  : xdebug::json_to_xout_value(c));
                }
                rows.push_back(std::move(cells));
            }
            out.emit_table(headers, rows);
        } else if (data.contains("columns") && data["columns"].is_array()) {
            out.emit_section("columns");
            std::vector<std::vector<std::string> > col_rows;
            const std::size_t max_show = 16;
            const std::size_t total = data["columns"].size();
            const std::size_t show = total < max_show ? total : max_show;
            for (std::size_t i = 0; i < show; ++i) {
                const auto& col = data["columns"][i];
                col_rows.push_back({
                    std::to_string(col.value("index", 0)),
                    col.value("path", std::string()),
                    std::to_string(col.value("width", 0)),
                });
            }
            out.emit_table({"index", "path", "width"}, col_rows);
            if (total > show) {
                out.emit_kv("omitted_columns", std::to_string(total - show));
            }
        }
        return out.str();
    }

    Json run(ContractBoundRequest& r, EngineActionContext&) const override {
        using namespace xdebug_waveform;
        auto a = r.args();

        std::string source_kind;
        std::vector<std::string> paths;
        Json source_error;
        if (!collect_source_paths(a, source_kind, paths, source_error)) {
            return source_error;
        }

        // Validate every leaf signal exists and is not an aggregate root.
        StreamingTableOptions opts;
        opts.signals.reserve(paths.size());
        const std::string source_arg = "args." + source_kind;
        for (const std::string& p : paths) {
            npiFsdbSigHandle handle =
                npi_fsdb_sig_by_name(g_fsdb_file, p.c_str(), nullptr);
            if (!handle) {
                return waveform_signal_not_found_error(action_name(), p);
            }
            if (fsdb_signal_is_aggregate_root(handle)) {
                return waveform_aggregate_signal_error(
                    action_name(), source_arg, p);
            }
            TableSignalColumn col;
            col.path = p;
            col.handle = handle;
            const FsdbSignalWidth w = fsdb_signal_width(handle);
            col.width = w.reliable && w.width >= 0 ? w.width : 0;
            opts.signals.push_back(std::move(col));
        }

        // Resolve time_range (defaults to full [file_min, file_max]).
        npiFsdbTime file_min = 0;
        npiFsdbTime file_max = 0;
        if (!npi_fsdb_min_time(g_fsdb_file, &file_min) ||
            !npi_fsdb_max_time(g_fsdb_file, &file_max)) {
            return make_handler_error("INVALID_TIME",
                                      "failed to read FSDB time bounds");
        }
        npiFsdbTime begin = file_min;
        npiFsdbTime end = file_max;
        ContractJsonView time_range = a["time_range"];
        if (time_range.exists()) {
            std::string time_error;
            if (time_range["begin"].exists()) {
                const std::string bs = time_range.value("begin", std::string());
                if (!parse_user_time(bs.c_str(), false, begin, time_error)) {
                    return waveform_time_error(
                        action_name(), "args.time_range.begin",
                        time_error.empty() ? "failed to parse begin time"
                                           : time_error);
                }
            }
            if (time_range["end"].exists()) {
                const std::string es = time_range.value("end", std::string());
                if (!parse_user_time(es.c_str(), true, end, time_error)) {
                    return waveform_time_error(
                        action_name(), "args.time_range.end",
                        time_error.empty() ? "failed to parse end time"
                                           : time_error);
                }
                if (end == std::numeric_limits<npiFsdbTime>::max()) {
                    end = file_max;
                }
            }
        }
        if (end < begin) {
            return make_handler_error(
                "TIME_RANGE_INVALID",
                "end time is before begin time",
                {{"invalid_arg", "args.time_range.end"},
                 {"expected", "end must be greater than or equal to begin"}});
        }
        // Clamp export window to waveform [file_min, file_max] so period/raw/
        // clock_edge all share identical bounds and never extrapolate past EOF.
        const npiFsdbTime clamped_begin = begin < file_min ? file_min : begin;
        const npiFsdbTime clamped_end = end > file_max ? file_max : end;
        opts.begin = clamped_begin;
        opts.end = clamped_end;

        // Parse sampling schedule (default raw).
        std::string sample_kind_str = "raw";
        ContractJsonView sample = a["sample"];
        if (sample.exists()) {
            sample_kind_str = sample.value("kind", std::string("raw"));
            if (sample_kind_str != "raw" && sample_kind_str != "clock_edge" &&
                sample_kind_str != "period") {
                return make_handler_error(
                    "INVALID_ENUM",
                    "table.export args.sample.kind must be raw, clock_edge, or period",
                    {{"invalid_arg", "args.sample.kind"},
                     {"expected", "raw, clock_edge, or period"},
                     {"available_values", Json::array({"raw", "clock_edge", "period"})}});
            }
            if (sample_kind_str == "raw") {
                if (sample.contains("clock") || sample.contains("edge") ||
                    sample.contains("sample_point") || sample.contains("period")) {
                    return make_handler_error(
                        "INVALID_REQUEST",
                        "args.sample.kind=raw forbids clock, edge, sample_point, and period",
                        {{"invalid_arg", "args.sample"},
                         {"expected", "omit clock/edge/sample_point/period in raw mode"}});
                }
                opts.sample_kind = TableSampleKind::Raw;
            } else if (sample_kind_str == "clock_edge") {
                if (sample.contains("period")) {
                    return make_handler_error(
                        "INVALID_REQUEST",
                        "args.sample.period is forbidden when sample.kind=clock_edge",
                        {{"invalid_arg", "args.sample.period"},
                         {"expected", "omit period in clock_edge mode"}});
                }
                const std::string clk = sample.value("clock", std::string());
                if (clk.empty()) {
                    return make_handler_error(
                        "INVALID_REQUEST",
                        "args.sample.kind=clock_edge requires non-empty args.sample.clock",
                        {{"invalid_arg", "args.sample.clock"},
                         {"expected", "leaf clock signal path"}});
                }
                npiFsdbSigHandle clk_handle =
                    npi_fsdb_sig_by_name(g_fsdb_file, clk.c_str(), nullptr);
                if (!clk_handle) {
                    return waveform_signal_not_found_error(action_name(), clk);
                }
                if (fsdb_signal_is_aggregate_root(clk_handle)) {
                    return waveform_aggregate_signal_error(
                        action_name(), "args.sample.clock", clk);
                }
                opts.sample_kind = TableSampleKind::ClockEdge;
                opts.clock_spec.clock = clk;
                const std::string edge_str = sample.value("edge", std::string("posedge"));
                std::string edge_err;
                if (!parse_clock_edge_kind(edge_str, opts.clock_spec.edge, edge_err)) {
                    return make_handler_error(
                        "INVALID_ENUM", edge_err,
                        {{"invalid_arg", "args.sample.edge"},
                         {"expected", "posedge, negedge, or dual"},
                         {"available_values", Json::array({"posedge", "negedge", "dual"})}});
                }
                if (sample.contains("sample_point")) {
                    if (opts.clock_spec.edge == ClockEdgeKind::Negedge) {
                        return make_handler_error(
                            "INVALID_REQUEST",
                            "args.sample.sample_point is forbidden when sample.edge=negedge",
                            {{"invalid_arg", "args.sample.sample_point"},
                             {"expected", "omit sample_point for negedge"}});
                    }
                    const std::string sp_str =
                        sample.value("sample_point", std::string("before"));
                    std::string sp_err;
                    if (!parse_clock_sample_point_kind(
                            sp_str, opts.clock_spec.sample_point, sp_err)) {
                        return make_handler_error(
                            "INVALID_ENUM", sp_err,
                            {{"invalid_arg", "args.sample.sample_point"},
                             {"expected", "before or after"},
                             {"available_values", Json::array({"before", "after"})}});
                    }
                    opts.clock_spec.has_sample_point = true;
                } else if (opts.clock_spec.edge != ClockEdgeKind::Negedge) {
                    opts.clock_spec.sample_point = ClockSamplePointKind::Before;
                    opts.clock_spec.has_sample_point = true;
                }
            } else {
                if (sample.contains("clock") || sample.contains("edge") ||
                    sample.contains("sample_point")) {
                    return make_handler_error(
                        "INVALID_REQUEST",
                        "args.sample.kind=period forbids clock, edge, and sample_point",
                        {{"invalid_arg", "args.sample"},
                         {"expected", "only kind and period in period mode"}});
                }
                const std::string period_str = sample.value("period", std::string());
                if (period_str.empty()) {
                    return make_handler_error(
                        "INVALID_REQUEST",
                        "args.sample.kind=period requires a positive args.sample.period",
                        {{"invalid_arg", "args.sample.period"},
                         {"expected", "positive duration string such as 10ns"}});
                }
                npiFsdbTime period_ticks = 0;
                std::string per_err;
                xdebug_core::TimeParseOptions period_opts;
                period_opts.allow_max = false;
                period_opts.use_fsdb_max = false;
                period_opts.allow_negative = false;
                if (!xdebug_core::parse_time(g_fsdb_file, period_str,
                                             period_opts, period_ticks, per_err) ||
                    period_ticks == 0) {
                    return make_handler_error(
                        "INVALID_TIME",
                        per_err.empty()
                            ? "args.sample.period must resolve to a positive tick duration"
                            : per_err,
                        {{"invalid_arg", "args.sample.period"},
                         {"expected", "positive duration string such as 10ns"}});
                }
                opts.sample_kind = TableSampleKind::Period;
                opts.period_ticks = period_ticks;
            }
        }

        // Value format (hex | bin | dec).
        const std::string val_fmt_str = a.value("value_format", std::string("hex"));
        if (val_fmt_str == "hex") {
            opts.value_format = TableValueFormat::Hex;
        } else if (val_fmt_str == "bin") {
            opts.value_format = TableValueFormat::Bin;
        } else if (val_fmt_str == "dec") {
            opts.value_format = TableValueFormat::Dec;
        } else {
            return make_handler_error(
                "INVALID_ENUM",
                "table.export args.value_format must be hex, bin, or dec",
                {{"invalid_arg", "args.value_format"},
                 {"expected", "hex, bin, or dec"},
                 {"available_values", Json::array({"hex", "bin", "dec"})}});
        }

        // Time column unit (tick | ps | ns | us).
        const std::string time_unit_str = a.value("time_unit", std::string("tick"));
        if (time_unit_str == "tick") {
            opts.time_unit = TableTimeUnit::Tick;
        } else if (time_unit_str == "ps") {
            opts.time_unit = TableTimeUnit::Ps;
        } else if (time_unit_str == "ns") {
            opts.time_unit = TableTimeUnit::Ns;
        } else if (time_unit_str == "us") {
            opts.time_unit = TableTimeUnit::Us;
        } else {
            return make_handler_error(
                "INVALID_ENUM",
                "table.export args.time_unit must be tick, ps, ns, or us",
                {{"invalid_arg", "args.time_unit"},
                 {"expected", "tick, ps, ns, or us"},
                 {"available_values", Json::array({"tick", "ps", "ns", "us"})}});
        }

        opts.skip_no_transition = a.value("skip_no_transition", false);
        opts.max_rows = a.value("max_rows", static_cast<std::int64_t>(1000000));
        if (opts.max_rows < 1) {
            return make_handler_error(
                "INVALID_REQUEST",
                "table.export args.max_rows must be >= 1",
                {{"invalid_arg", "args.max_rows"},
                 {"expected", "positive integer >= 1"}});
        }

        // Output destination vs preview mode.
        ContractJsonView output = a["output"];
        const std::string output_path =
            output.exists() ? output.value("path", std::string()) : std::string();
        const std::string file_fmt_str =
            output.exists() ? output.value("file_format", std::string("csv"))
                            : std::string("csv");
        if (output.exists() && output.contains("file_format") && output_path.empty()) {
            return make_handler_error(
                "INVALID_REQUEST",
                "table.export output.file_format requires a non-empty output.path",
                {{"invalid_arg", "args.output.file_format"},
                 {"expected", "output object with both path and file_format"}});
        }
        if (file_fmt_str == "csv") {
            opts.file_format = TableFileFormat::Csv;
        } else if (file_fmt_str == "tsv") {
            opts.file_format = TableFileFormat::Tsv;
        } else {
            return make_handler_error(
                "INVALID_ENUM",
                "table.export args.output.file_format must be csv or tsv",
                {{"invalid_arg", "args.output.file_format"},
                 {"expected", "csv or tsv"},
                 {"available_values", Json::array({"csv", "tsv"})}});
        }

        const bool written_mode = !output_path.empty();
        if (written_mode && a.contains("line_limit")) {
            return make_handler_error(
                "INVALID_REQUEST",
                "table.export args.line_limit is only valid in preview mode (omit args.output.path)",
                {{"invalid_arg", "args.line_limit"},
                 {"expected", "omit line_limit when args.output.path is present"}});
        }

        opts.preview_mode = !written_mode;
        opts.output_path = output_path;
        opts.line_limit = written_mode
                              ? static_cast<std::int64_t>(0)
                              : a.value("line_limit", static_cast<std::int64_t>(20));
        if (!written_mode && opts.line_limit < 0) {
            return make_handler_error(
                "INVALID_REQUEST",
                "table.export args.line_limit must be >= 0",
                {{"invalid_arg", "args.line_limit"},
                 {"expected", "non-negative integer"}});
        }

        StreamingTableResult result;
        std::string export_error;
        if (!export_streaming_table(g_fsdb_file, opts, result, export_error)) {
            return make_handler_error(
                "ACTION_FAILED", export_error,
                {{"cause_code", "EXPORT_FAILED"}});
        }

        Json columns = Json::array();
        for (std::size_t i = 0; i < opts.signals.size(); ++i) {
            columns.push_back({
                {"index", i},
                {"path", opts.signals[i].path},
                {"width", opts.signals[i].width},
            });
        }

        std::vector<std::string> truncation_scopes;
        if (result.truncated_by_max_rows) {
            truncation_scopes.push_back("export_rows");
        }
        if (opts.preview_mode && result.response_truncated) {
            truncation_scopes.push_back("response_rows");
        }

        Json out;
        out["summary"] = {
            {"status", written_mode ? "written" : "preview"},
            {"source_kind", source_kind},
            {"signal_count", opts.signals.size()},
            {"sample_kind", sample_kind_str},
            {"file_format", file_fmt_str},
            {"value_format", val_fmt_str},
            {"time_unit", time_unit_str},
            {"begin", xdebug_core::format_time(g_fsdb_file, begin)},
            {"end", xdebug_core::format_time(g_fsdb_file, end)},
            {"row_count", result.row_count},
        };
        if (written_mode) {
            out["summary"]["output_bytes"] = result.output_bytes;
            out["summary"]["output"] = {
                {"path", output_path},
                {"file_format", file_fmt_str},
            };
        } else {
            out["summary"]["line_limit"] = opts.line_limit;
        }
        xdebug_core::set_completeness(
            out["summary"],
            !result.truncated_by_max_rows,
            !result.truncated_by_max_rows,
            opts.preview_mode ? result.response_truncated : false,
            static_cast<std::size_t>(result.row_count),
            opts.preview_mode ? result.preview_rows.size()
                              : static_cast<std::size_t>(result.row_count),
            truncation_scopes);

        out["time_column"] = result.time_column_header;
        out["columns"] = std::move(columns);
        if (opts.preview_mode) {
            Json rows_json = Json::array();
            for (const auto& row : result.preview_rows) {
                Json rj = Json::array();
                for (const auto& cell : row) rj.push_back(cell);
                rows_json.push_back(std::move(rj));
            }
            out["rows"] = std::move(rows_json);
        }
        return out;
    }
};

} // namespace

std::unique_ptr<EngineActionHandler> make_table_export_handler() {
    return std::unique_ptr<EngineActionHandler>(new TableExportHandler);
}

} // namespace xdebug_design
