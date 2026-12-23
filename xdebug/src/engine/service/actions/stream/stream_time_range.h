#pragma once

#include "service/contract_bound_request.h"
#include "service/engine_globals.h"
#include "waveform/stream/stream_analyzer.h"
#include "core/npi/time_contract.h"

#include "npi_fsdb.h"

namespace xdebug_design {
namespace xdebug_stream_time {

inline bool parse_time_arg(const std::string& text, bool allow_max,
                           npiFsdbTime& out, std::string& error) {
    if (text.empty()) {
        out = 0;
        return true;
    }
    xdebug_core::TimeParseOptions options;
    options.allow_max = allow_max;
    options.use_fsdb_max = true;
    options.default_unit = "ns";
    return xdebug_core::parse_time(g_fsdb_file, text, options, out, error);
}

inline bool range_from_args(ContractJsonView args,
                            xdebug_waveform::StreamQueryOptions& options,
                            std::string& error,
                            std::string& invalid_arg,
                            std::string& error_code) {
    invalid_arg = "args.time_range";
    error_code = "INVALID_TIME";
    npiFsdbTime min_t = 0, max_t = 0;
    npi_fsdb_min_time(g_fsdb_file, &min_t);
    npi_fsdb_max_time(g_fsdb_file, &max_t);
    auto time_range = args["time_range"];
    std::string start = time_range.value("begin", std::string());
    std::string end = time_range.value("end", std::string("max"));
    if (start.empty()) {
        options.begin = min_t;
    } else if (!parse_time_arg(start, false, options.begin, error)) {
        invalid_arg = "args.time_range.begin";
        return false;
    }
    if (end.empty() || end == "max") {
        options.end = max_t;
    } else if (!parse_time_arg(end, true, options.end, error)) {
        invalid_arg = "args.time_range.end";
        return false;
    }
    if (options.end < options.begin) {
        error_code = "TIME_RANGE_INVALID";
        invalid_arg = "args.time_range.end";
        error = "time_range.end is before time_range.begin";
        return false;
    }
    options.limit = args.value("line_limit", 32);
    if (options.limit <= 0) options.limit = 32;
    options.channel_filter = args.value("channel", std::string());
    return true;
}

}  // namespace xdebug_stream_time
}  // namespace xdebug_design
