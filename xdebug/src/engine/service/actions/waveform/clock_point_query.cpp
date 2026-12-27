#include "clock_point_query.h"

#include "service/engine_action_handler.h"
#include "waveform_action_error_helpers.h"

#include "core/npi/time_contract.h"
#include "waveform/io/fsdb_value_reader.h"
#include "waveform/common/clock_sample_parse.h"
#include "waveform/common/clock_sampling_response.h"
#include "core/value/logic_value.h"

#include "npi_L1.h"

namespace xdebug_design {
namespace {

Json invalid_arg(const std::string& arg, const std::string& expected) {
    return make_handler_error(
        "INVALID_ARGUMENT",
        "invalid clock sampling argument: " + arg,
        {{"invalid_arg", arg},
         {"expected", expected},
         {"correct_example", {{"api_version", "xdebug.v1"},
                              {"action", "value.at"},
                              {"target", {{"session_id", "case_a"}}},
                              {"args", {{"signal", "top.u.valid"},
                                        {"time", "10ns"},
                                        {"clock", "top.u.clk"}}}}},
         {"example_note", "Example only; use the same clock fields on value/list/verify actions that sample waveform values."}});
}

Json value_object(npiFsdbSigHandle signal, const std::string& raw, char fmt) {
    // The raw FSDB radix only affects parsing.  Display formatting is applied
    // once at the engine response boundary so all value-bearing fields agree.
    return xdebug_core::logic_value_json(
        xdebug_waveform::logic_value_from_fsdb_signal(signal, raw, fmt));
}

Json missing_edge_cell() {
    return Json{{"status", "missing_edge"}, {"value", nullptr}};
}

Json cell_json(npiFsdbFileHandle fsdb,
               npiFsdbSigHandle signal,
               const xdebug_waveform::ClockPointCell& cell,
               char prefix) {
    if (cell.status == "missing_edge") return missing_edge_cell();
    Json out = {{"status", cell.status.empty() ? "missing_value" : cell.status}};
    if (cell.status == "ok") {
        if (cell.has_value_time) out["time"] = xdebug_core::format_time(fsdb, cell.value_time);
        if (cell.has_origin_time) {
            out["origin_time"] = xdebug_core::format_time(fsdb, cell.origin_time);
        }
        if (cell.clamped) out["clamped"] = true;
        out["value"] = value_object(signal, cell.raw_value, prefix);
    } else {
        out["value"] = nullptr;
    }
    return out;
}

Json sample_rows_json(npiFsdbFileHandle fsdb,
                      const std::vector<xdebug_waveform::ClockPointRow>& rows,
                      const std::vector<xdebug_waveform::ClockPointSignal>& signals,
                      const char* key,
                      const Json& time,
                      char prefix) {
    if (time.is_null()) return Json::array();
    Json out = Json::array();
    for (size_t index = 0; index < rows.size(); ++index) {
        const auto& row = rows[index];
        const xdebug_waveform::ClockPointCell* cell = &row.middle;
        if (std::string(key) == "before") cell = &row.before;
        else if (std::string(key) == "after") cell = &row.after;
        out.push_back({{"signal", row.label},
                       {"path", row.path},
                       {"time", time},
                       {"cell", cell_json(
                           fsdb,
                           index < signals.size() ? signals[index].handle : nullptr,
                           *cell,
                           prefix)}});
    }
    return out;
}

} // namespace

bool parse_point_clock_args(const Json& args,
                            xdebug_waveform::ClockSampleSpec& spec,
                            Json& error) {
    xdebug_waveform::ClockSampleParseOptions options;
    options.require_clock = true;
    options.allow_edge_semantics = true;
    std::string failed_field;
    std::string parse_error;
    if (!xdebug_waveform::parse_clock_sample_fields(
            args, options, spec, failed_field, parse_error)) {
        if (failed_field == "clock") {
            error = make_handler_error(
                "MISSING_FIELD",
                "args.clock is required",
                {{"invalid_arg", "args.clock"},
                 {"expected", "existing clock signal path"},
                 {"correct_example",
                  {{"api_version", "xdebug.v1"},
                   {"action", "value.at"},
                   {"target", {{"session_id", "case_a"}}},
                   {"args", {{"signal", "top.u.valid"},
                             {"time", "10ns"},
                             {"clock", "top.u.clk"}}}}}});
            return false;
        }
        const std::string arg =
            failed_field.empty() ? "args.clock" : "args." + failed_field;
        std::string expected = "use args.clock, args.edge, and args.sample_point";
        if (failed_field == "edge") {
            expected = "posedge, negedge, or dual";
        } else if (failed_field == "sample_point") {
            expected = "before or after";
        } else if (failed_field == "edge_semantics") {
            expected = "strict or level1";
        }
        error = invalid_arg(arg, expected);
        if (error.contains("error") && error["error"].is_object()) {
            error["error"]["message"] = parse_error;
        }
        return false;
    }
    if (!xdebug_waveform::normalize_clock_sample_spec(nullptr, spec,
                                                      parse_error)) {
        return false;
    }
    return true;
}

bool build_clock_point_query(npiFsdbFileHandle fsdb,
                             const xdebug_waveform::ClockSampleSpec& spec,
                             npiFsdbTime requested_time,
                             const std::string& formatted_requested_time,
                             const std::vector<PointSignalSpec>& signals,
                             npiFsdbValType value_type,
                             char value_prefix,
                             const std::string& action,
                             const std::string& invalid_arg,
                             xdebug_waveform::SignalValueReader* reader,
                             ClockPointQueryResult& out,
                             Json& error,
                             bool sample_brackets) {
    (void)formatted_requested_time;
    std::vector<xdebug_waveform::ClockPointSignal> point_signals;
    point_signals.reserve(signals.size());
    for (const auto& sig : signals) {
        npiFsdbSigHandle handle =
            npi_fsdb_sig_by_name(fsdb, sig.path.c_str(), nullptr);
        if (xdebug_waveform::fsdb_signal_is_aggregate_root(handle)) {
            error = waveform_aggregate_signal_error(
                action, invalid_arg, sig.path);
            return false;
        }
        point_signals.push_back({sig.label, sig.path, handle, sig.offset});
    }

    xdebug_waveform::ClockPointResult point_result;
    std::string sampler_error;
    xdebug_waveform::ClockPointSampler sampler(fsdb, spec, reader);
    if (!sampler.sample(requested_time, point_signals, value_type, value_prefix,
                        point_result, sampler_error, sample_brackets)) {
        error = make_handler_error_from_message(sampler_error);
        return false;
    }

    Json rows = Json::array();
    for (size_t index = 0; index < point_result.rows.size(); ++index) {
        const auto& row_result = point_result.rows[index];
        npiFsdbSigHandle signal =
            index < point_signals.size() ? point_signals[index].handle : nullptr;
        Json row;
        row["signal"] = row_result.label;
        row["path"] = row_result.path;
        if (sample_brackets) {
            row["before"] = cell_json(fsdb, signal, row_result.before, value_prefix);
        }
        row["middle"] = cell_json(fsdb, signal, row_result.middle, value_prefix);
        if (sample_brackets) {
            row["after"] = cell_json(fsdb, signal, row_result.after, value_prefix);
        }
        rows.push_back(row);
    }

    Json context = xdebug_waveform::clock_point_context_json(
        fsdb, spec, point_result.context);

    out.clock_context = context;
    out.rows = rows;
    if (sample_brackets) {
        out.samples = {
            {"before", sample_rows_json(fsdb, point_result.rows, point_signals, "before",
                context["previous_sample_time"], value_prefix)},
            {"middle", sample_rows_json(fsdb, point_result.rows, point_signals, "middle",
                context["requested_time"], value_prefix)},
            {"after", sample_rows_json(fsdb, point_result.rows, point_signals, "after",
                context["next_sample_time"], value_prefix)}
        };
    } else {
        out.samples = Json::object();
    }
    return true;
}

Json point_cell_value(const Json& row, const char* key) {
    if (!row.contains(key) || !row[key].is_object()) return Json();
    const Json& cell = row[key];
    if (cell.value("status", std::string()) != "ok") return cell.value("status", std::string());
    return cell.value("value", Json());
}

} // namespace xdebug_design
