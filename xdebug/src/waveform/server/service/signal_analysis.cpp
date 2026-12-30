#include "../server_internal.h"
#include "core/session/request_deadline.h"
#include "../../common/expression.h"
#include "../../common/clock_interval_scanner.h"
#include "../../common/clock_sample_parse.h"
#include "../../common/clock_sampling_response.h"
#include "../../io/value_reader.h"
#include "../../common/offset_args.h"
#include "core/value/logic_value.h"

#include <algorithm>
#include <functional>

namespace xdebug_waveform {

namespace {

bool scan_signal_changes(
    const std::string& signal,
    npiFsdbTime begin,
    npiFsdbTime end,
    npiFsdbValType fmt,
    const std::function<bool(npiFsdbTime, const std::string&)>& on_change,
    std::string& error) {
    npiFsdbSigHandle sig = npi_fsdb_sig_by_name(g_fsdb_file, signal.c_str(), NULL);
    if (!sig) {
        error = "Signal not found: " + signal;
        return false;
    }
    if (fsdb_signal_is_aggregate_root(sig)) {
        error = aggregate_signal_error_message(signal);
        return false;
    }
    SignalValueReader reader(g_fsdb_file, fmt);
    ReaderEntry entry;
    entry.key = signal;
    entry.path = signal;
    std::string scan_error;
    const bool ok = reader.scan_changes(
        {entry}, begin, end, fmt,
        [&](npiFsdbTime time, const std::vector<ReaderCell>& values,
            const std::vector<std::size_t>&) -> bool {
            const ReaderCell& cell = values[0];
            if (cell.status != CellStatus::Ok) return true;
            return on_change(time, cell.raw);
        },
        scan_error);
    if (!ok) {
        error = scan_error.empty() ? "Failed to scan signal changes"
                                   : scan_error;
        return false;
    }
    return true;
}

} // namespace

bool clock_sample_from_args(const Json& args, ClockSampleSpec& spec, std::string& error) {
    ClockSampleParseOptions options;
    options.require_clock = false;
    options.allow_edge_semantics = true;
    std::string failed_field;
    std::string parse_error;
    if (!parse_clock_sample_fields(args, options, spec, failed_field,
                                   parse_error)) {
        error = parse_error;
        if (!failed_field.empty() && failed_field != "clock") {
            error = "args." + failed_field + ": " + error;
        }
        return false;
    }
    if (!normalize_clock_sample_spec(g_fsdb_file, spec, error)) {
        return false;
    }
    return true;
}

bool read_signal_changes(const std::string& signal,
                                npiFsdbTime begin,
                                npiFsdbTime end,
                                npiFsdbValType fmt,
                                fsdbTimeValPairVec_t& changes,
                                std::string& error,
                                int max_changes,
                                bool* truncated) {
    changes.clear();
    if (truncated) *truncated = false;
    return scan_signal_changes(
        signal, begin, end, fmt,
        [&](npiFsdbTime time, const std::string& raw) -> bool {
            if (max_changes >= 0 &&
                static_cast<int>(changes.size()) >= max_changes) {
                if (truncated) *truncated = true;
                return false;
            }
            changes.emplace_back(time, raw);
            return true;
        },
        error);
}

Json changes_to_json(const fsdbTimeValPairVec_t& changes,
                     char prefix,
                     const std::string& signal,
                     int limit,
                     bool& truncated) {
    Json arr = Json::array();
    truncated = false;
    const FsdbSignalWidth width = fsdb_signal_width(g_fsdb_file, signal);
    for (size_t i = 0; i < changes.size(); ++i) {
        if (limit >= 0 && static_cast<int>(arr.size()) >= limit) {
            truncated = true;
            break;
        }
        const xdebug_core::LogicValue value =
            xdebug_core::logic_value_from_fsdb_raw(
                changes[i].second, prefix,
                width.reliable ? width.width : 0);
        Json item;
        item["time"] = format_time(changes[i].first);
        if (!value.valid) {
            // A row whose text cannot be parsed is not a real X/Z sample.
            item["status"] = "invalid_value";
        } else {
            item["status"] = "ok";
            item["value"] = xdebug_core::logic_value_json(value);
        }
        arr.push_back(item);
    }
    return arr;
}

bool build_signal_alias_handles(const Json& signals,
                                       std::vector<std::string>& aliases,
                                       std::vector<std::string>& paths,
                                       fsdbSigVec_t& handles,
                                       std::string& error) {
    if (!signals.is_object()) {
        error = "signals must be an object";
        return false;
    }
    if (signals.empty()) {
        error = "signals must be a non-empty alias-to-path object";
        return false;
    }
    std::map<std::string, std::string> seen;
    for (auto it = signals.begin(); it != signals.end(); ++it) {
        if (!it.value().is_string()) {
            error = "signal path must be string for alias: " + it.key();
            return false;
        }
        std::string alias = it.key();
        std::string path = it.value().get<std::string>();
        if (alias.empty()) {
            error = "signal alias must not be empty";
            return false;
        }
        if (path.empty()) {
            error = "signal path must not be empty for alias: " + alias;
            return false;
        }
        auto prev = seen.find(alias);
        if (prev != seen.end() && prev->second != path) {
            error = "alias maps to different signals: " + alias;
            return false;
        }
        if (prev != seen.end()) continue;
        npiFsdbSigHandle sig = npi_fsdb_sig_by_name(g_fsdb_file, path.c_str(), NULL);
        if (!sig) {
            error = "Signal not found: " + path;
            return false;
        }
        if (fsdb_signal_is_aggregate_root(sig)) {
            error = aggregate_signal_error_message(path);
            return false;
        }
        seen[alias] = path;
        aliases.push_back(alias);
        paths.push_back(path);
        handles.push_back(sig);
    }
    return true;
}

namespace {

std::string trim_copy(const std::string& text) {
    size_t begin = 0;
    while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin]))) ++begin;
    size_t end = text.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    return text.substr(begin, end - begin);
}

std::string bit_string_from_value(const std::string& value) {
    std::string bits = xdebug_waveform::expr_bits_only(value);
    for (char& c : bits) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return bits;
}

Json bit_value_json(const std::string& bits, int width) {
    return xdebug_core::logic_value_json(
        xdebug_core::logic_value_from_fsdb_raw(bits, 'b', width));
}

int compare_bit_strings(const std::string& lhs, const std::string& rhs) {
    const size_t lw = lhs.size();
    const size_t rw = rhs.size();
    const size_t width = lw > rw ? lw : rw;
    const size_t lpad = width - lw;
    const size_t rpad = width - rw;
    for (size_t i = 0; i < width; ++i) {
        const char a = i < lpad ? '0' : lhs[i - lpad];
        const char b = i < rpad ? '0' : rhs[i - rpad];
        if (a != b) return a < b ? -1 : 1;
    }
    return 0;
}

bool bits_to_u64(const std::string& bits, uint64_t& out, std::string& error) {
    if (bits.empty()) {
        error = "INVALID_REQUEST: counter value is empty";
        return false;
    }
    if (bits.size() > 64) {
        error = "INVALID_REQUEST: counter width exceeds 64 bits";
        return false;
    }
    if (xdebug_waveform::expr_value_has_unknown(bits)) {
        return false;
    }
    uint64_t value = 0;
    for (char c : bits) {
        if (c != '0' && c != '1') {
            error = "INVALID_REQUEST: counter value contains non-binary data";
            return false;
        }
        value = (value << 1) | (c == '1' ? 1ULL : 0ULL);
    }
    out = value;
    return true;
}

std::string long_double_to_decimal(long double value) {
    std::ostringstream oss;
    oss.setf(std::ios::fixed);
    oss.precision(6);
    oss << static_cast<double>(value);
    std::string text = oss.str();
    while (text.size() > 1 && text.back() == '0') text.pop_back();
    if (!text.empty() && text.back() == '.') text.pop_back();
    return text;
}

bool add_signal_alias(Json& signals,
                      const std::string& alias,
                      const std::string& path,
                      std::string& error) {
    if (alias.empty()) {
        error = "INVALID_REQUEST: signal alias must not be empty";
        return false;
    }
    if (path.empty()) {
        error = "INVALID_REQUEST: signal path must not be empty";
        return false;
    }
    if (signals.contains(alias) && signals[alias].get<std::string>() != path) {
        error = "INVALID_REQUEST: duplicate alias maps to different signals: " + alias;
        return false;
    }
    signals[alias] = path;
    return true;
}

struct CounterInput {
    std::string expr;
    std::vector<std::string> aliases;
    std::vector<std::string> paths;
};

bool parse_counter_concat(const std::string& text,
                          CounterInput& out,
                          std::string& error) {
    std::string trimmed = trim_copy(text);
    if (trimmed.empty()) {
        error = "INVALID_REQUEST: counter.statistics requires non-empty args.cnt";
        return false;
    }
    if (trimmed.front() != '{') {
        out.aliases.push_back("__cnt0");
        out.paths.push_back(trimmed);
        return true;
    }
    if (trimmed.size() < 3 || trimmed.back() != '}') {
        error = "INVALID_REQUEST: counter concat must be {signal[,signal...]}";
        return false;
    }
    std::string body = trimmed.substr(1, trimmed.size() - 2);
    size_t start = 0;
    int index = 0;
    while (start <= body.size()) {
        size_t comma = body.find(',', start);
        std::string part = trim_copy(body.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
        if (part.empty() || part.find('{') != std::string::npos || part.find('}') != std::string::npos ||
            part.find('\'') != std::string::npos) {
            error = "INVALID_REQUEST: counter concat supports signal paths only";
            return false;
        }
        out.aliases.push_back("__cnt" + std::to_string(index++));
        out.paths.push_back(part);
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    return !out.paths.empty();
}

bool build_counter_inputs(const Json& args,
                          Json& signal_union,
                          std::string& valid_expr,
                          CounterInput& counter,
                          std::string& error) {
    if (!args.contains("vld")) {
        error = "MISSING_FIELD: counter.statistics requires args.vld";
        return false;
    }
    if (!args.contains("cnt")) {
        error = "MISSING_FIELD: counter.statistics requires args.cnt";
        return false;
    }

    const Json& vld = args["vld"];
    if (vld.is_string()) {
        valid_expr = "__vld";
        if (!add_signal_alias(signal_union, "__vld", vld.get<std::string>(), error)) return false;
    } else if (vld.is_object()) {
        valid_expr = server_compact_expr_ws(vld.value("expr", std::string()));
        if (valid_expr.empty() || !vld.contains("signals") || !vld["signals"].is_object()) {
            error = "INVALID_REQUEST: object args.vld requires expr and signals";
            return false;
        }
        Expression parsed_valid;
        std::string parse_error;
        if (!parsed_valid.parse(valid_expr, parse_error)) {
            error = parse_error;
            return false;
        }
        const std::set<std::string>& referenced_aliases =
            parsed_valid.aliases();
        const std::vector<std::string> path_like_aliases =
            expression_aliases_that_look_like_paths(referenced_aliases);
        if (!path_like_aliases.empty()) {
            error =
                "expression operands must be aliases, not direct signal paths: " +
                path_like_aliases.front() +
                "; put real signal paths in args.vld.signals";
            return false;
        }
        for (const auto& alias : referenced_aliases) {
            if (!vld["signals"].contains(alias)) {
                error =
                    "INVALID_REQUEST: args.vld.expr references undeclared alias: " +
                    alias;
                return false;
            }
        }
        for (auto it = vld["signals"].begin(); it != vld["signals"].end(); ++it) {
            if (!it.value().is_string()) {
                error = "INVALID_REQUEST: args.vld.signals values must be string paths";
                return false;
            }
            if (referenced_aliases.find(it.key()) ==
                referenced_aliases.end()) {
                error =
                    "INVALID_REQUEST: args.vld.signals contains alias not used by expr: " +
                    it.key();
                return false;
            }
            if (!add_signal_alias(signal_union, it.key(), it.value().get<std::string>(), error)) return false;
        }
    } else {
        error = "INVALID_REQUEST: args.vld must be a signal path or expression object";
        return false;
    }

    if (!args["cnt"].is_string()) {
        error = "INVALID_REQUEST: counter.statistics args.cnt must be a signal path or concat string";
        return false;
    }
    if (!parse_counter_concat(args["cnt"].get<std::string>(), counter, error)) return false;
    for (size_t i = 0; i < counter.aliases.size(); ++i) {
        if (!add_signal_alias(signal_union, counter.aliases[i], counter.paths[i], error)) return false;
    }
    return true;
}

std::string counter_bits_from_values(const CounterInput& counter,
                                     const std::map<std::string, std::string>& values) {
    std::string bits;
    for (const auto& alias : counter.aliases) {
        auto it = values.find(alias);
        if (it == values.end()) return "";
        bits += bit_string_from_value(it->second);
    }
    return bits;
}

bool validate_expression_alias_contract(
    const std::string& expr,
    std::string& error,
    std::set<std::string>* referenced_aliases = nullptr) {
    Expression parsed;
    std::string parse_error;
    if (!parsed.parse(expr, parse_error)) {
        error = parse_error;
        return false;
    }
    std::vector<std::string> bad_aliases =
        expression_aliases_that_look_like_paths(parsed.aliases());
    if (!bad_aliases.empty()) {
        error = "expression operands must be aliases, not direct signal paths: " +
                bad_aliases.front() +
                "; put real signal paths in args.signals";
        return false;
    }
    if (referenced_aliases) {
        referenced_aliases->insert(
            parsed.aliases().begin(), parsed.aliases().end());
    }
    return true;
}

} // namespace

Json ai_signal_changes(const Json& args, std::string& error) {
    std::string signal = args.value("signal", std::string());
    if (signal.empty()) {
        error = "signal.changes requires args.signal";
        return Json();
    }
    npiFsdbTime begin = 0, end = 0;
    if (!json_time_range(args, begin, end, error)) return Json();
    int limit = args.value("line_limit", 1000);
    const std::string mode = args.value("mode", std::string("timeline"));
    if (mode != "timeline" && mode != "summary") {
        error = "signal.changes args.mode must be timeline or summary";
        return Json();
    }
    if (mode == "summary" && args.contains("line_limit")) {
        error = "signal.changes args.line_limit is valid only in timeline mode";
        return Json();
    }
    const bool include_timeline = mode == "timeline";
    npiFsdbValType fmt = npiFsdbHexStrVal;
    if (!json_value_format(args, fmt, error)) return Json();

    // Stream directly into a bounded timeline buffer (at most `limit` rows)
    // while tracking exact total rows and first/final endpoints in O(1) memory.
    fsdbTimeValPairVec_t selected;
    if (include_timeline && limit > 0) {
        selected.reserve(std::min<size_t>(static_cast<size_t>(limit), 1024U));
    }
    size_t total_rows = 0;
    npiFsdbTime first_time = 0;
    npiFsdbTime last_time = 0;
    std::string first_value;
    std::string last_value;
    const bool truncated = false;
    if (!scan_signal_changes(
            signal, begin, end, fmt,
            [&](npiFsdbTime time, const std::string& raw) -> bool {
                if (total_rows == 0) {
                    first_time = time;
                    first_value = raw;
                }
                last_time = time;
                last_value = raw;
                ++total_rows;
                if (include_timeline &&
                    (limit < 0 || selected.size() < static_cast<size_t>(limit))) {
                    selected.emplace_back(time, raw);
                }
                return true;
            },
            error)) {
        return Json();
    }
    const bool includes_initial = total_rows > 0;
    const size_t actual_transitions = includes_initial ? total_rows - 1 : 0;
    const bool response_truncated =
        include_timeline && limit >= 0 &&
        total_rows > static_cast<size_t>(limit);
    Json data;
    data["summary"] = {
        {"signal", signal},
        {"actual_transition_count", static_cast<int>(actual_transitions)}
    };
    std::vector<std::string> truncation_scopes;
    if (truncated) truncation_scopes.push_back("analysis_changes");
    if (response_truncated) truncation_scopes.push_back("response_changes");
    xdebug_core::set_completeness(
        data["summary"],
        !truncated,
        !truncated,
        response_truncated,
        total_rows,
        include_timeline ? selected.size() : 0,
        truncation_scopes);
    data["begin"] = format_time(begin);
    data["end"] = format_time(end);
    data["includes_initial_value"] = includes_initial;
    if (includes_initial) {
        data["initial_value"] = wave_value_json(
            first_value, json_value_prefix(fmt), signal);
        data["final_value"] = wave_value_json(
            last_value, json_value_prefix(fmt), signal);
        data["first_change"] = format_time(first_time);
        data["last_change"] = format_time(last_time);
    }
    data["mode"] = mode;
    if (include_timeline) {
        bool rows_truncated = false;
        data["changes"] = changes_to_json(
            selected, json_value_prefix(fmt), signal, -1, rows_truncated);
    }
    return data;
}

Json ai_signal_stability(const Json& args, std::string& error) {
    std::string signal = args.value("signal", std::string());
    if (signal.empty()) {
        error = "signal.stability requires args.signal";
        return Json();
    }
    npiFsdbTime begin = 0, end = 0;
    if (!json_time_range(args, begin, end, error)) return Json();
    npiFsdbValType fmt = npiFsdbHexStrVal;
    if (!json_value_format(args, fmt, error)) return Json();
    npiFsdbSigHandle sig = npi_fsdb_sig_by_name(g_fsdb_file, signal.c_str(), NULL);
    if (!sig) {
        error = "Signal not found: " + signal;
        return Json();
    }
    if (fsdb_signal_is_aggregate_root(sig)) {
        error = aggregate_signal_error_message(signal);
        return Json();
    }
    Json arr = Json::array();
    bool stable = true;
    std::string first;
    SignalValueReader reader(g_fsdb_file, fmt);
    ReaderEntry entry;
    entry.key = signal;
    entry.path = signal;
    std::string scan_error;
    const bool ok = reader.scan_changes(
        {entry}, begin, end, fmt,
        [&](npiFsdbTime time, const std::vector<ReaderCell>& values,
            const std::vector<std::size_t>&) -> bool {
            const ReaderCell& cell = values[0];
            if (cell.status != CellStatus::Ok) return true;
            std::string text =
                value_with_prefix(cell.raw, json_value_prefix(fmt));
            Json item;
            item["time"] = format_time(time);
            item["value"] = wave_value_json(cell.raw, json_value_prefix(fmt),
                                            signal);
            arr.push_back(item);
            if (first.empty()) {
                first = text;
            } else if (text != first) {
                stable = false;
                return false;
            }
            return true;
        },
        scan_error);
    if (!ok) {
        error = scan_error.empty() ? "Failed to scan signal stability"
                                   : scan_error;
        return Json();
    }

    Json data;
    data["signal"] = signal;
    data["begin"] = format_time(begin);
    data["end"] = format_time(end);
    data["changes"] = arr;
    const size_t change_row_count = arr.size();
    const size_t actual_transition_count = stable ? 0 : 1;
    Json summary = {
        {"stable", stable},
        {"change_row_count", static_cast<int>(change_row_count)},
        {"actual_transition_count", static_cast<int>(actual_transition_count)},
        {"scan_stopped_on_first_transition", !stable}
    };
    std::vector<std::string> truncation_scopes;
    if (!stable) {
        truncation_scopes.push_back("scan_after_first_transition");
    }
    xdebug_core::set_completeness(
        summary,
        stable,
        true,
        false,
        change_row_count,
        change_row_count,
        truncation_scopes);
    data["summary"] = summary;
    data["includes_initial_value"] = change_row_count > 0;
    return data;
}

Json ai_signal_xz_verify(const Json& args, std::string& error) {
    const std::string signal = args.value("signal", std::string());
    const std::string expected_state = args.value("expected_state", std::string());
    const std::string match_mode = args.value("match_mode", std::string("exact"));
    if (signal.empty() || expected_state.empty()) {
        error = signal.empty()
                    ? "INVALID_REQUEST: signal.xz_verify requires args.signal"
                    : "INVALID_REQUEST: signal.xz_verify requires args.expected_state";
        return Json();
    }
    if (expected_state != "x" && expected_state != "z") {
        error = "INVALID_REQUEST: args.expected_state must be x or z";
        return Json();
    }
    if (match_mode != "exact" && match_mode != "contains") {
        error = "INVALID_REQUEST: args.match_mode must be exact or contains";
        return Json();
    }

    npiFsdbTime begin = 0, end = 0;
    if (!json_time_range(args, begin, end, error)) return Json();
    npiFsdbSigHandle sig = npi_fsdb_sig_by_name(g_fsdb_file, signal.c_str(), nullptr);
    if (!sig) {
        error = "Signal not found: " + signal;
        return Json();
    }
    if (fsdb_signal_is_aggregate_root(sig)) {
        error = aggregate_signal_error_message(signal);
        return Json();
    }

    const char expected_bit = expected_state[0];
    bool always_matched = true;
    bool have_value = false;
    int checked_value_count = 0;
    Json initial_value = nullptr;
    Json first_mismatch = nullptr;
    SignalValueReader reader(g_fsdb_file, npiFsdbBinStrVal);
    ReaderEntry entry;
    entry.key = signal;
    entry.path = signal;
    std::string scan_error;
    const bool ok = reader.scan_changes(
        {entry}, begin, end, npiFsdbBinStrVal,
        [&](npiFsdbTime time, const std::vector<ReaderCell>& values,
            const std::vector<std::size_t>&) -> bool {
            const ReaderCell& cell = values[0];
            if (cell.status != CellStatus::Ok) return true;
            xdebug_core::LogicValue value =
                logic_value_from_fsdb_signal(sig, cell.raw, 'b');
            if (!value.valid || value.bits.empty()) return true;
            Json value_json = xdebug_core::logic_value_json(value);
            if (!have_value) {
                initial_value = value_json;
                have_value = true;
            }
            ++checked_value_count;
            const bool matched = match_mode == "exact"
                ? std::all_of(value.bits.begin(), value.bits.end(),
                              [expected_bit](char bit) {
                                  return bit == expected_bit;
                              })
                : value.bits.find(expected_bit) != std::string::npos;
            if (!matched) {
                always_matched = false;
                first_mismatch = {
                    {"sample_time", format_time(time)},
                    {"value", value_json}
                };
                return false;
            }
            return true;
        },
        scan_error);
    if (!ok) {
        error = scan_error.empty() ? "Failed to scan signal values"
                                   : scan_error;
        return Json();
    }
    if (!have_value) {
        error = "VALUE_NOT_AVAILABLE: no waveform value is available for signal " +
                signal + " in the requested window";
        return Json();
    }

    Json data;
    data["summary"] = {
        {"signal", signal},
        {"expected_state", expected_state},
        {"match_mode", match_mode},
        {"verdict", always_matched ? "pass" : "fail"},
        {"checked_value_count", checked_value_count},
        {"stop_reason", always_matched ? "window_end" : "first_mismatch"}
    };
    xdebug_core::set_completeness(
        data["summary"],
        always_matched,
        true,
        false,
        static_cast<std::size_t>(checked_value_count),
        static_cast<std::size_t>(checked_value_count),
        always_matched
            ? std::vector<std::string>{}
            : std::vector<std::string>{"scan_after_first_mismatch"});
    data["time_range"] = {
        {"begin", format_time(begin)},
        {"end", format_time(end)}
    };
    data["initial_value"] = initial_value;
    data["first_mismatch"] = first_mismatch;
    return data;
}

Json ai_expr_eval_at(const Json& args, std::string& error) {
    std::string time_s = args.value("at", args.value("time", std::string()));
    std::string expr = server_compact_expr_ws(args.value("expr", std::string()));
    if (time_s.empty() || expr.empty() || !args.contains("signals")) {
        error = "expr.eval_at requires args.time/args.at, args.expr and args.signals";
        return Json();
    }
    if (!validate_expression_alias_contract(expr, error)) return Json();
    ClockSampleSpec clock_sample;
    if (!clock_sample_from_args(args, clock_sample, error)) return Json();
    npiFsdbTime t = 0;
    if (!parse_user_time(time_s.c_str(), false, t, error)) return Json();
    std::vector<std::string> aliases, paths;
    fsdbSigVec_t handles;
    if (!build_signal_alias_handles(args["signals"], aliases, paths, handles, error)) return Json();

    Offset default_offset;
    bool has_offset = false;
    if (args.contains("offset")) {
        std::string offset_error;
        if (!parse_offset_object(g_fsdb_file, args["offset"], default_offset,
                                 offset_error)) {
            error = "INVALID_ARGUMENT: " + offset_error;
            return Json();
        }
        has_offset = true;
    }
    std::map<std::string, Offset> entry_offsets;
    bool has_entry_offsets = false;
    if (args.contains("entry_offsets")) {
        const Json& raw = args["entry_offsets"];
        if (!raw.is_object() || raw.empty()) {
            error = "INVALID_ARGUMENT: args.entry_offsets must be a non-empty object";
            return Json();
        }
        std::set<std::string> alias_set(aliases.begin(), aliases.end());
        for (auto it = raw.begin(); it != raw.end(); ++it) {
            if (alias_set.count(it.key()) == 0) {
                error = "INVALID_ARGUMENT: unknown entry_offsets alias: " + it.key();
                return Json();
            }
            Offset parsed;
            std::string offset_error;
            if (!parse_offset_object(g_fsdb_file, it.value(), parsed,
                                     offset_error)) {
                error = "INVALID_ARGUMENT: " + offset_error;
                return Json();
            }
            entry_offsets[it.key()] = parsed;
        }
        has_entry_offsets = true;
    }
    auto offset_for = [&](const std::string& alias) {
        auto found = entry_offsets.find(alias);
        return found == entry_offsets.end() ? default_offset : found->second;
    };

    std::vector<ClockPointSignal> point_signals;
    for (size_t i = 0; i < aliases.size(); ++i) {
        point_signals.push_back(
            {aliases[i], paths[i], handles[i], offset_for(aliases[i])});
    }
    ClockPointResult point_result;
    SignalValueReader value_reader(g_fsdb_file, npiFsdbBinStrVal);
    ClockPointSampler sampler(g_fsdb_file, clock_sample, &value_reader);
    std::string sampler_error;
    if (!sampler.sample(t, point_signals, npiFsdbBinStrVal, 'b', point_result, sampler_error)) {
        error = sampler_error;
        return Json();
    }

    auto eval_cells = [&](const char* column, Json& operands, ExprTri& result, bool required) -> bool {
        std::map<std::string, std::string> value_map;
        operands = Json::array();
        for (size_t i = 0; i < point_result.rows.size(); ++i) {
            const ClockPointCell* cell = &point_result.rows[i].middle;
            if (std::string(column) == "before") cell = &point_result.rows[i].before;
            else if (std::string(column) == "after") cell = &point_result.rows[i].after;
            if (cell->status != "ok") {
                if (required) error = "Failed to read expression operand: " + paths[i];
                return false;
            }
            value_map[aliases[i]] = cell->raw_value;
            operands.push_back({{"alias", aliases[i]},
                                {"signal", paths[i]},
                                {"value", wave_value_json(
                                    cell->raw_value, 'b', paths[i])}});
        }
        if (!xdebug_waveform::eval_event_expression(expr, value_map, result, error)) return false;
        return true;
    };

    Json operands;
    ExprTri result = ExprTri::Unknown;
    if (!eval_cells("middle", operands, result, true)) return Json();
    Json before_operands = Json::array(), after_operands = Json::array();
    ExprTri before_result = ExprTri::Unknown, after_result = ExprTri::Unknown;
    bool have_before_result = point_result.context.has_previous_sample_time &&
        eval_cells("before", before_operands, before_result, false);
    if (!have_before_result && !error.empty()) return Json();
    bool have_after_result = point_result.context.has_next_sample_time &&
        eval_cells("after", after_operands, after_result, false);
    if (!have_after_result && !error.empty()) return Json();
    Json data;
    data["summary"] = {
        {"expr", expr},
        {"time", format_time(t)},
        {"status", xdebug_waveform::expr_tri_text(result)},
        {"known", result != ExprTri::Unknown}
    };
    data["expr_value"] = result == ExprTri::True ? Json(true) : result == ExprTri::False ? Json(false) : Json(nullptr);
    data["operands"] = operands;
    data["clock_context"] = clock_point_context_json(
        g_fsdb_file, clock_sample, point_result.context);
    data["expr_samples"] = {
        {"before", have_before_result ? Json(expr_tri_text(before_result)) : Json("missing_edge")},
        {"middle", expr_tri_text(result)},
        {"after", have_after_result ? Json(expr_tri_text(after_result)) : Json("missing_edge")}
    };
    Json origin_times = Json::object();
    for (size_t i = 0; i < point_result.rows.size(); ++i) {
        const ClockPointCell& cell = point_result.rows[i].middle;
        if (cell.status == "ok" && cell.has_origin_time) {
            origin_times[aliases[i]] = format_time(cell.origin_time);
        }
    }
    if (!origin_times.empty()) data["origin_times"] = origin_times;
    if (has_offset) {
        data["summary"]["offset"] = offset_echo_json(
            default_offset, !clock_sample.clock.empty());
    }
    if (has_entry_offsets) {
        data["summary"]["entry_offset_count"] =
            static_cast<int>(entry_offsets.size());
    }
    return data;
}

Json ai_window_verify(const Json& args, std::string& error) {
    ClockSampleSpec clock_sample;
    if (!clock_sample_from_args(args, clock_sample, error)) return Json();
    std::string clock = clock_sample.clock;
    if (clock.empty() || !args.contains("conditions") ||
        !args["conditions"].is_array() || args["conditions"].empty()) {
        error = "window.verify requires args.clock and args.conditions[]";
        return Json();
    }
    npiFsdbTime begin = 0, end = 0;
    if (!json_time_range(args, begin, end, error)) return Json();
    const int evidence_limit = args.value("line_limit", 100);
    const int max_samples = args.value("max_samples", -1);

    if (!args.contains("signals") || !args["signals"].is_object()) {
        error = "window.verify requires args.signals as alias-to-signal-path object";
        return Json();
    }
    Json signal_union = args["signals"];
    std::set<std::string> referenced_aliases;
    for (const auto& cond : args["conditions"]) {
        if (!cond.contains("expr") || !cond["expr"].is_string()) {
            error = "each condition requires string expr";
            return Json();
        }
        std::string cond_expr = server_compact_expr_ws(cond.value("expr", std::string()));
        if (cond_expr.empty()) {
            error = "each condition expr must be non-empty";
            return Json();
        }
        if (!validate_expression_alias_contract(
                cond_expr, error, &referenced_aliases)) {
            return Json();
        }
        std::string mode = cond.value("mode", std::string("always"));
        if (mode != "always" && mode != "eventually" && mode != "never") {
            error = "condition mode must be always, eventually, or never";
            return Json();
        }
    }
    for (const auto& alias : referenced_aliases) {
        if (!signal_union.contains(alias)) {
            error =
                "window.verify condition references undeclared signal alias: " +
                alias;
            return Json();
        }
    }
    for (auto it = signal_union.begin(); it != signal_union.end(); ++it) {
        if (referenced_aliases.find(it.key()) ==
            referenced_aliases.end()) {
            error =
                "window.verify args.signals contains alias unused by every condition: " +
                it.key();
            return Json();
        }
    }
    std::vector<std::string> aliases, paths;
    fsdbSigVec_t handles;
    if (!build_signal_alias_handles(signal_union, aliases, paths, handles, error)) return Json();
    std::vector<ClockSampleSignal> sample_signals;
    for (size_t i = 0; i < aliases.size(); ++i) {
        sample_signals.push_back({aliases[i], paths[i], handles[i]});
    }
    std::vector<int> sig_widths(aliases.size(), 0);
    for (size_t index = 0; index < aliases.size(); ++index) {
        const FsdbSignalWidth width = fsdb_signal_width(handles[index]);
        sig_widths[index] = width.reliable ? width.width : 0;
    }
    auto rendered_signal_values = [&](const std::vector<std::string>& raw_values) {
        Json rendered = Json::object();
        const size_t n = std::min(aliases.size(), raw_values.size());
        for (size_t index = 0; index < n; ++index) {
            rendered[aliases[index]] = xdebug_core::logic_value_json(
                xdebug_core::logic_value_from_fsdb_raw(
                    raw_values[index], 'b', sig_widths[index]));
        }
        return rendered;
    };
    struct CondState {
        std::string expr;
        std::string mode;
        Expression compiled;
        std::uint64_t pass = 0;
        std::uint64_t fail = 0;
        std::uint64_t unknown = 0;
        bool decided() const {
            if (mode == "eventually") return pass > 0;
            return fail > 0 || unknown > 0;
        }
    };
    std::vector<CondState> states;
    states.reserve(args["conditions"].size());
    for (const auto& cond : args["conditions"]) {
        CondState st;
        st.expr = server_compact_expr_ws(cond.value("expr", std::string()));
        st.mode = cond.value("mode", std::string("always"));
        if (!st.compiled.parse(st.expr, error)) return Json();
        st.compiled.bind_slots(aliases);
        states.push_back(std::move(st));
    }

    std::uint64_t samples = 0;
    bool truncated = false;
    bool decisive_proof = false;
    Json findings = Json::array();
    std::uint64_t finding_count = 0;
    bool have_sample = false;
    npiFsdbTime first_sample_time = 0;
    npiFsdbTime last_sample_time = 0;
    std::vector<ExpressionValue> slot_values(aliases.size());
    std::vector<ExprTri> cached_tris(states.size(), ExprTri::False);
    std::vector<std::uint8_t> pass_flags(states.size(), 0);
    bool has_cached_tris = false;
    bool used_interval_path = false;
    ClockIntervalScanner interval_scanner(g_fsdb_file, clock_sample);
    bool ok = interval_scanner.try_scan(
        sample_signals, begin, end, npiFsdbBinStrVal, max_samples,
        [&](const ClockIntervalBatch& batch, std::size_t& consumed,
            std::string& cb_error) -> bool {
            const std::vector<std::string>& raw_vals = *batch.values;
            const std::vector<npiFsdbTime>& edge_times = batch.edges->times;
            const std::size_t seg_cnt = batch.seg_hi - batch.seg_lo;
            consumed = seg_cnt;
            if (!have_sample) {
                first_sample_time = edge_times[batch.seg_lo];
                have_sample = true;
            }
            for (size_t i = 0; i < aliases.size(); ++i) {
                if (i < raw_vals.size()) {
                    expression_value_from_binary_raw(raw_vals[i], slot_values[i]);
                } else {
                    slot_values[i].bits = "x";
                    slot_values[i].known = false;
                }
            }
            bool all_decided_after_first = true;
            for (size_t si = 0; si < states.size(); ++si) {
                CondState& st = states[si];
                ExpressionResult eval_res = st.compiled.evaluate_slots(slot_values);
                if (!eval_res.ok) {
                    cb_error = eval_res.message;
                    return false;
                }
                const ExprTri r = expression_tri_from_value(eval_res.value);
                cached_tris[si] = r;
                bool pass = false;
                if (st.mode == "eventually") pass = (r == ExprTri::True);
                else if (st.mode == "never") pass = (r == ExprTri::False);
                else pass = (r == ExprTri::True);
                pass_flags[si] = pass ? 1U : 0U;
                const bool would_be_decided =
                    st.decided() ||
                    (st.mode == "eventually" ? (r == ExprTri::True)
                                             : (r == ExprTri::Unknown || !pass));
                if (!would_be_decided) all_decided_after_first = false;
            }
            const std::size_t apply_cnt = all_decided_after_first ? 1U : seg_cnt;
            consumed = apply_cnt;
            last_sample_time = edge_times[batch.seg_lo + apply_cnt - 1];
            std::uint64_t per_edge_findings = 0;
            for (size_t si = 0; si < states.size(); ++si) {
                if (cached_tris[si] == ExprTri::Unknown || !pass_flags[si]) {
                    ++per_edge_findings;
                }
            }
            if (per_edge_findings > 0) {
                bool rendered_ready = false;
                Json rendered_vals;
                for (std::size_t k = 0; k < apply_cnt; ++k) {
                    if ((k & 1023U) == 0) {
                        xdebug_core::request_deadline_checkpoint();
                    }
                    bool any_finding_needed = false;
                    for (size_t si = 0; si < states.size(); ++si) {
                        const ExprTri r = cached_tris[si];
                        if (r == ExprTri::Unknown || !pass_flags[si]) {
                            ++finding_count;
                            if (evidence_limit < 0 ||
                                static_cast<int>(findings.size()) < evidence_limit) {
                                if (!rendered_ready) {
                                    rendered_vals = rendered_signal_values(raw_vals);
                                    rendered_ready = true;
                                }
                                findings.push_back(
                                    {{"time", format_time(edge_times[batch.seg_lo + k])},
                                     {"expr", states[si].expr},
                                     {"mode", states[si].mode},
                                     {"status", r == ExprTri::Unknown ? "unknown" : "fail"},
                                     {"signals", rendered_vals}});
                                any_finding_needed = true;
                            }
                        }
                    }
                    // Once evidence_limit is full, bulk-accumulate remaining finding_count.
                    if (!any_finding_needed && k + 1 < apply_cnt && evidence_limit >= 0 &&
                        static_cast<int>(findings.size()) >= evidence_limit) {
                        finding_count +=
                            static_cast<std::uint64_t>(apply_cnt - k - 1) * per_edge_findings;
                        break;
                    }
                }
            }
            for (size_t si = 0; si < states.size(); ++si) {
                CondState& st = states[si];
                const ExprTri r = cached_tris[si];
                if (r == ExprTri::Unknown) st.unknown += static_cast<std::uint64_t>(apply_cnt);
                else if (pass_flags[si]) st.pass += static_cast<std::uint64_t>(apply_cnt);
                else st.fail += static_cast<std::uint64_t>(apply_cnt);
            }
            if (all_decided_after_first) {
                decisive_proof = true;
                return false;
            }
            return true;
        },
        error, samples, truncated, used_interval_path);
    if (!ok) return Json();
    if (!used_interval_path) {
    int l1_samples = 0;
    ClockSampleScanner scanner(g_fsdb_file, clock_sample);
    ok = scanner.scan(sample_signals, begin, end, npiFsdbBinStrVal, '\0', max_samples,
        [&](const ClockSample& sample) -> bool {
            if (!have_sample) {
                first_sample_time = sample.time;
                have_sample = true;
            }
            last_sample_time = sample.time;
            const bool need_eval = sample.values_changed || !has_cached_tris;
            if (need_eval) {
                for (size_t i = 0; i < aliases.size(); ++i) {
                    if (i < sample.values.size()) {
                        expression_value_from_binary_raw(sample.values[i], slot_values[i]);
                    } else {
                        slot_values[i].bits = "x";
                        slot_values[i].known = false;
                    }
                }
            }
            bool all_decided = true;
            for (size_t si = 0; si < states.size(); ++si) {
                CondState& st = states[si];
                ExprTri r = cached_tris[si];
                if (need_eval) {
                    ExpressionResult eval_res = st.compiled.evaluate_slots(slot_values);
                    if (!eval_res.ok) {
                        error = eval_res.message;
                        return false;
                    }
                    r = expression_tri_from_value(eval_res.value);
                    cached_tris[si] = r;
                }
                bool pass = false;
                if (st.mode == "eventually") pass = (r == ExprTri::True);
                else if (st.mode == "never") pass = (r == ExprTri::False);
                else pass = (r == ExprTri::True);
                if (r == ExprTri::Unknown) st.unknown++;
                else if (pass) st.pass++;
                else st.fail++;
                if (r == ExprTri::Unknown || !pass) {
                    ++finding_count;
                    if (evidence_limit < 0 || static_cast<int>(findings.size()) < evidence_limit) {
                        findings.push_back({{"time", format_time(sample.time)},
                                            {"expr", st.expr}, {"mode", st.mode},
                                            {"status", r == ExprTri::Unknown ? "unknown" : "fail"},
                                            {"signals", rendered_signal_values(sample.values)}});
                    }
                }
                if (!st.decided()) all_decided = false;
            }
            has_cached_tris = true;
            if (all_decided) {
                decisive_proof = true;
                return false;
            }
            return true;
        }, error, l1_samples, truncated);
    if (!ok) return Json();
    samples = static_cast<std::uint64_t>(l1_samples);
    }

    Json conds = Json::array();
    bool all_passed = true;
    std::uint64_t failed_samples = 0, unknown_samples = 0;
    for (const auto& st : states) {
        bool passed = false;
        if (st.mode == "eventually") passed = st.pass > 0;
        else passed = samples > 0 && st.fail == 0 && st.unknown == 0;
        if (!passed) all_passed = false;
        failed_samples += st.fail;
        unknown_samples += st.unknown;
        conds.push_back({{"expr", st.expr}, {"mode", st.mode}, {"passed", passed},
                         {"pass_samples", st.pass}, {"failed_samples", st.fail}, {"unknown_samples", st.unknown}});
    }
    const bool vacuous_zero_edges =
        samples == 0 && std::all_of(states.begin(), states.end(), [](const CondState& st) {
            return st.mode != "eventually";
        });
    const bool scan_complete = !truncated;
    const bool analysis_complete =
        !vacuous_zero_edges && (decisive_proof || scan_complete);
    const bool response_truncated =
        evidence_limit >= 0 && finding_count > static_cast<std::uint64_t>(evidence_limit);
    const std::string verdict = !analysis_complete ? "inconclusive" :
                                all_passed ? "pass" : "fail";
    Json data;
    data["summary"] = {
        {"verdict", verdict},
        {"sample_count", samples},
        {"failed_samples", failed_samples},
        {"unknown_samples", unknown_samples},
        {"proof_begin", format_time(begin)},
        {"proof_end", format_time(end)},
        {"scanned_range", {{"begin", have_sample ? Json(format_time(first_sample_time)) : Json(nullptr)},
                            {"end", have_sample ? Json(format_time(last_sample_time)) : Json(nullptr)}}},
        {"stop_reason", decisive_proof ? Json("decisive_result") :
                         truncated ? Json("max_samples") : Json("window_end")},
        {"clock", clock_sample.clock}
    };
    std::vector<std::string> truncation_scopes;
    if (truncated) truncation_scopes.push_back("analysis_samples");
    if (response_truncated) truncation_scopes.push_back("response_findings");
    xdebug_core::set_completeness(
        data["summary"],
        scan_complete,
        analysis_complete,
        response_truncated,
        static_cast<std::size_t>(finding_count),
        findings.size(),
        truncation_scopes);
    data["sampling"] = clock_sampling_contract_json(clock_sample);
    data["conditions"] = conds;
    data["findings"] = findings;
    return data;
}

Json ai_signal_statistics(const Json& args, std::string& error) {
    std::string signal = args.value("signal", std::string());
    ClockSampleSpec clock_sample;
    if (!clock_sample_from_args(args, clock_sample, error)) return Json();
    std::string clock = clock_sample.clock;
    if (signal.empty()) {
        error = "signal.statistics requires args.signal";
        return Json();
    }
    if (clock.empty() &&
        (args.contains("edge") || args.contains("sample_point"))) {
        error =
            "edge and sample_point require args.clock for signal.statistics";
        return Json();
    }
    npiFsdbTime begin = 0, end = 0;
    if (!json_time_range(args, begin, end, error)) return Json();

    if (clock.empty()) {
        const int evidence_limit = args.value("line_limit", 100);
        npiFsdbValType fmt = npiFsdbHexStrVal;
        if (!json_value_format(args, fmt, error)) return Json();
        const char value_radix = json_value_prefix(fmt);

        fsdbTimeValPairVec_t selected_evidence;
        if (evidence_limit > 0) {
            selected_evidence.reserve(
                std::min<size_t>(static_cast<size_t>(evidence_limit), 1024U));
        }
        size_t total_rows = 0;
        npiFsdbTime first_time = 0;
        npiFsdbTime last_time = 0;
        std::string first_value;
        std::string last_value;
        int high_bursts = 0;
        npiFsdbTime first_high = 0, last_high = 0, last_fall = 0;
        bool has_first_high = false, has_last_high = false, has_last_fall = false;
        bool prev_high = false;
        const bool truncated = false;
        if (!scan_signal_changes(
                signal, begin, end, fmt,
                [&](npiFsdbTime time, const std::string& raw) -> bool {
                    if (total_rows == 0) {
                        first_time = time;
                        first_value = raw;
                    }
                    last_time = time;
                    last_value = raw;
                    if (evidence_limit < 0 ||
                        selected_evidence.size() < static_cast<size_t>(evidence_limit)) {
                        selected_evidence.emplace_back(time, raw);
                    }
                    ++total_rows;

                    const xdebug_core::LogicValue parsed =
                        xdebug_core::logic_value_from_fsdb_raw(raw, value_radix);
                    bool high = parsed.valid && parsed.known &&
                                parsed.bits.find('1') != std::string::npos;
                    if (high) {
                        if (!prev_high) high_bursts++;
                        if (!has_first_high) {
                            first_high = time;
                            has_first_high = true;
                        }
                        last_high = time;
                        has_last_high = true;
                    } else if (prev_high) {
                        last_fall = time;
                        has_last_fall = true;
                    }
                    prev_high = high;
                    return true;
                },
                error)) {
            return Json();
        }
        Json data;
        data["summary"] = {{"signal", signal}, {"sampling_mode", "raw_value_changes"},
                           {"begin", format_time(begin)}, {"end", format_time(end)},
                           {"actual_transition_count", total_rows == 0 ? 0 : total_rows - 1}};
        data["includes_initial_value"] = total_rows > 0;
        data["activity"] = {
            {"high_burst_count", high_bursts},
            {"first_high_time", has_first_high ? Json(format_time(first_high)) : Json(nullptr)},
            {"last_high_time", has_last_high ? Json(format_time(last_high)) : Json(nullptr)},
            {"last_fall_time", has_last_fall ? Json(format_time(last_fall)) : Json(nullptr)},
            {"max_high_cycles", nullptr}
        };
        if (total_rows > 0) {
            data["initial_value"] = wave_value_json(
                first_value, value_radix, signal);
            data["final_value"] = wave_value_json(
                last_value, value_radix, signal);
            data["first_change_time"] = format_time(first_time);
            data["last_change_time"] = format_time(last_time);
        }
        Json evidence = Json::array();
        for (size_t i = 0; i < selected_evidence.size(); ++i) {
            evidence.push_back({{"time", format_time(selected_evidence[i].first)},
                                {"kind", i == 0 ? "initial" : "value_change"},
                                {"value", wave_value_json(
                                    selected_evidence[i].second, value_radix, signal)}});
        }
        const bool response_truncated =
            evidence_limit >= 0 && total_rows > static_cast<size_t>(evidence_limit);
        std::vector<std::string> truncation_scopes;
        if (truncated) truncation_scopes.push_back("analysis_changes");
        if (response_truncated) truncation_scopes.push_back("response_evidence");
        xdebug_core::set_completeness(
            data["summary"],
            !truncated,
            !truncated,
            response_truncated,
            total_rows,
            evidence.size(),
            truncation_scopes);
        data["evidence"] = evidence;
        return data;
    }

    Json signals = {{"sig", signal}};
    std::vector<std::string> aliases, paths;
    fsdbSigVec_t handles;
    if (!build_signal_alias_handles(signals, aliases, paths, handles, error)) return Json();
    std::vector<ClockSampleSignal> sample_signals;
    for (size_t i = 0; i < aliases.size(); ++i) {
        sample_signals.push_back({aliases[i], paths[i], handles[i]});
    }
    const FsdbSignalWidth signal_width = fsdb_signal_width(handles[0]);

    const int evidence_limit = args.value("line_limit", 100);
    const int max_samples = args.value("max_samples", -1);
    std::uint64_t samples = 0, known = 0, unknown = 0;
    std::uint64_t high_cycles = 0, low_cycles = 0;
    std::uint64_t high_bursts = 0, current_high = 0, max_high_cycles = 0;
    std::uint64_t transitions = 0;
    bool truncated = false;
    bool have_known = false;
    std::string first_bits, final_bits, min_bits, max_bits, prev_bits;
    npiFsdbTime first_change_time = 0, last_change_time = 0;
    bool has_first_change = false, has_last_change = false;
    npiFsdbTime first_high_time = 0, last_high_time = 0, last_fall_time = 0;
    bool has_first_high = false, has_last_high = false, has_last_fall = false;
    bool prev_high = false;
    bool prev_was_unknown = false;
    Json evidence = Json::array();
    std::uint64_t evidence_count = 0;
    const int stat_sig_width = signal_width.reliable ? signal_width.width : 0;
    auto add_evidence = [&](npiFsdbTime time, const std::string& kind, const std::string& raw_val) {
        ++evidence_count;
        if (evidence_limit < 0 || static_cast<int>(evidence.size()) < evidence_limit) {
            evidence.push_back({{"time", format_time(time)}, {"kind", kind},
                                {"value", xdebug_core::logic_value_json(
                                    xdebug_core::logic_value_from_fsdb_raw(
                                        raw_val, 'b', stat_sig_width))}});
        }
    };

    bool has_cached_sample = false;
    bool cached_unknown = false;
    bool cached_empty_bits = false;
    bool cached_nonzero = false;
    bool cached_high = false;

    bool used_stat_interval = false;
    ClockIntervalScanner stat_interval_scanner(g_fsdb_file, clock_sample);
    if (!stat_interval_scanner.try_scan(
            sample_signals, begin, end, npiFsdbBinStrVal, max_samples,
            [&](const ClockIntervalBatch& batch, std::size_t& consumed,
                std::string& cb_error) -> bool {
                (void)cb_error;
                const std::vector<std::string>& raw_vals = *batch.values;
                const std::vector<npiFsdbTime>& edge_times = batch.edges->times;
                const std::size_t seg_cnt = batch.seg_hi - batch.seg_lo;
                consumed = seg_cnt;
                const npiFsdbTime t_first = edge_times[batch.seg_lo];
                const npiFsdbTime t_last = edge_times[batch.seg_hi - 1];
                const bool missing = raw_vals.empty();
                const std::string& raw_val = missing ? std::string("'bx") : raw_vals[0];

                if (missing || xdebug_core::fsdb_raw_has_xz(raw_val, 'b')) {
                    unknown += static_cast<std::uint64_t>(seg_cnt);
                    const std::size_t room =
                        evidence_limit < 0
                            ? seg_cnt
                            : (static_cast<int>(evidence.size()) < evidence_limit
                                   ? static_cast<std::size_t>(
                                         evidence_limit - static_cast<int>(evidence.size()))
                                   : 0U);
                    const std::size_t emit_n = std::min(seg_cnt, room);
                    if (emit_n > 0) {
                        const Json rendered_v = xdebug_core::logic_value_json(
                            xdebug_core::logic_value_from_fsdb_raw(
                                raw_val, 'b', stat_sig_width));
                        for (std::size_t k = 0; k < emit_n; ++k) {
                            if ((k & 1023U) == 0) {
                                xdebug_core::request_deadline_checkpoint();
                            }
                            evidence.push_back(
                                {{"time", format_time(edge_times[batch.seg_lo + k])},
                                 {"kind", "unknown"},
                                 {"value", rendered_v}});
                        }
                    }
                    evidence_count += static_cast<std::uint64_t>(seg_cnt);
                    if (have_known && !prev_was_unknown) {
                        transitions++;
                        if (!has_first_change) {
                            first_change_time = t_first;
                            has_first_change = true;
                        }
                        last_change_time = t_first;
                        has_last_change = true;
                    }
                    prev_was_unknown = true;
                    if (prev_high) {
                        if (current_high > max_high_cycles) max_high_cycles = current_high;
                        current_high = 0;
                        last_fall_time = t_first;
                        has_last_fall = true;
                        prev_high = false;
                    }
                    return true;
                }

                std::string bits = bit_string_from_value(raw_val);
                if (bits.empty()) {
                    unknown += static_cast<std::uint64_t>(seg_cnt);
                    prev_was_unknown = true;
                    return true;
                }
                known += static_cast<std::uint64_t>(seg_cnt);
                const bool nonzero = bits.find('1') != std::string::npos;
                const bool high = (nonzero && bits.size() == 1);
                if (!nonzero) {
                    low_cycles += static_cast<std::uint64_t>(seg_cnt);
                } else if (high) {
                    high_cycles += static_cast<std::uint64_t>(seg_cnt);
                }
                if (high) {
                    if (!prev_high) {
                        high_bursts++;
                        current_high = 0;
                        if (!has_first_high) {
                            first_high_time = t_first;
                            has_first_high = true;
                        }
                    }
                    current_high += static_cast<std::uint64_t>(seg_cnt);
                    last_high_time = t_last;
                    has_last_high = true;
                } else if (prev_high) {
                    if (current_high > max_high_cycles) max_high_cycles = current_high;
                    current_high = 0;
                    last_fall_time = t_first;
                    has_last_fall = true;
                }
                prev_high = high;
                if (!have_known) {
                    first_bits = final_bits = min_bits = max_bits = prev_bits = bits;
                    have_known = true;
                    if (prev_was_unknown) {
                        transitions++;
                        add_evidence(t_first, "value_change", raw_val);
                        if (!has_first_change) {
                            first_change_time = t_first;
                            has_first_change = true;
                        }
                        last_change_time = t_first;
                        has_last_change = true;
                    }
                } else {
                    if (prev_was_unknown || compare_bit_strings(bits, prev_bits) != 0) {
                        transitions++;
                        add_evidence(t_first, "value_change", raw_val);
                        if (!has_first_change) {
                            first_change_time = t_first;
                            has_first_change = true;
                        }
                        last_change_time = t_first;
                        has_last_change = true;
                    }
                    if (compare_bit_strings(bits, min_bits) < 0) min_bits = bits;
                    if (compare_bit_strings(bits, max_bits) > 0) max_bits = bits;
                    prev_bits = final_bits = bits;
                }
                prev_was_unknown = false;
                return true;
            },
            error, samples, truncated, used_stat_interval)) {
        return Json();
    }

    if (!used_stat_interval) {
    int l1_samples = 0;
    ClockSampleScanner scanner(g_fsdb_file, clock_sample);
    if (!scanner.scan(sample_signals, begin, end, npiFsdbBinStrVal, '\0', max_samples,
        [&](const ClockSample& sample) -> bool {
            npiFsdbTime t = sample.time;
            if (!sample.values_changed && has_cached_sample) {
                if (cached_unknown) {
                    unknown++;
                    if (!cached_empty_bits) {
                        const std::string& raw = sample.values.empty()
                            ? std::string("'bx") : sample.values[0];
                        add_evidence(t, "unknown", raw);
                    }
                    return true;
                }
                known++;
                if (!cached_nonzero) low_cycles++;
                else if (cached_high) {
                    high_cycles++;
                    current_high++;
                    last_high_time = t;
                    has_last_high = true;
                }
                return true;
            }

            has_cached_sample = true;
            const bool missing = sample.values.empty();
            const std::string& raw_val = missing ? std::string("'bx") : sample.values[0];
            if (missing || xdebug_core::fsdb_raw_has_xz(raw_val, 'b')) {
                cached_unknown = true;
                cached_empty_bits = false;
                unknown++;
                add_evidence(t, "unknown", raw_val);
                if (have_known && !prev_was_unknown) {
                    transitions++;
                    if (!has_first_change) {
                        first_change_time = t;
                        has_first_change = true;
                    }
                    last_change_time = t;
                    has_last_change = true;
                }
                prev_was_unknown = true;
                if (prev_high) {
                    if (current_high > max_high_cycles) max_high_cycles = current_high;
                    current_high = 0;
                    last_fall_time = t;
                    has_last_fall = true;
                    prev_high = false;
                }
                return true;
            }
            std::string bits = bit_string_from_value(raw_val);
            if (bits.empty()) {
                cached_unknown = true;
                cached_empty_bits = true;
                unknown++;
                prev_was_unknown = true;
                return true;
            }
            cached_unknown = false;
            cached_empty_bits = false;
            known++;
            bool nonzero = bits.find('1') != std::string::npos;
            bool high = (nonzero && bits.size() == 1);
            cached_nonzero = nonzero;
            cached_high = high;
            if (!nonzero) low_cycles++;
            else if (high) high_cycles++;
            if (high) {
                if (!prev_high) {
                    high_bursts++;
                    current_high = 0;
                    if (!has_first_high) {
                        first_high_time = t;
                        has_first_high = true;
                    }
                }
                current_high++;
                last_high_time = t;
                has_last_high = true;
            } else if (prev_high) {
                if (current_high > max_high_cycles) max_high_cycles = current_high;
                current_high = 0;
                last_fall_time = t;
                has_last_fall = true;
            }
            prev_high = high;
            if (!have_known) {
                first_bits = final_bits = min_bits = max_bits = prev_bits = bits;
                have_known = true;
                if (prev_was_unknown) {
                    transitions++;
                    add_evidence(t, "value_change", raw_val);
                    if (!has_first_change) {
                        first_change_time = t;
                        has_first_change = true;
                    }
                    last_change_time = t;
                    has_last_change = true;
                }
            } else {
                if (prev_was_unknown || compare_bit_strings(bits, prev_bits) != 0) {
                    transitions++;
                    add_evidence(t, "value_change", raw_val);
                    if (!has_first_change) {
                        first_change_time = t;
                        has_first_change = true;
                    }
                    last_change_time = t;
                    has_last_change = true;
                }
                if (compare_bit_strings(bits, min_bits) < 0) min_bits = bits;
                if (compare_bit_strings(bits, max_bits) > 0) max_bits = bits;
                prev_bits = final_bits = bits;
            }
            prev_was_unknown = false;
            return true;
        }, error, l1_samples, truncated)) return Json();
    samples = static_cast<std::uint64_t>(l1_samples);
    }
    if (prev_high && current_high > max_high_cycles) max_high_cycles = current_high;

    Json data;
    data["summary"] = {
        {"signal", signal},
        {"sampling_mode", "clock_edge"},
        {"clock", clock},
        {"sample_count", samples},
        {"known_count", known},
        {"unknown_count", unknown},
        {"begin", format_time(begin)},
        {"end", format_time(end)}
    };
    const bool response_truncated =
        evidence_limit >= 0 && evidence_count > static_cast<std::uint64_t>(evidence_limit);
    std::vector<std::string> truncation_scopes;
    if (truncated) truncation_scopes.push_back("analysis_samples");
    if (response_truncated) truncation_scopes.push_back("response_evidence");
    xdebug_core::set_completeness(
        data["summary"],
        !truncated,
        !truncated,
        response_truncated,
        static_cast<std::size_t>(evidence_count),
        evidence.size(),
        truncation_scopes);
    data["evidence"] = evidence;
    data["sampling"] = clock_sampling_contract_json(clock_sample);
    data["transition_count"] = transitions;
    if (have_known) {
        const int width = signal_width.reliable ? signal_width.width : 0;
        data["first"] = bit_value_json(first_bits, width);
        data["final"] = bit_value_json(final_bits, width);
        data["min"] = bit_value_json(min_bits, width);
        data["max"] = bit_value_json(max_bits, width);
        if (has_first_change) data["first_change_time"] = format_time(first_change_time);
        if (has_last_change) data["last_change_time"] = format_time(last_change_time);
        if (first_bits.size() == 1) {
            data["low_cycles"] = low_cycles;
            data["high_cycles"] = high_cycles;
            data["high_ratio"] = known > 0 ? static_cast<double>(high_cycles) / static_cast<double>(known) : 0.0;
            data["activity"] = {
                {"high_burst_count", high_bursts},
                {"first_high_time", has_first_high ? Json(format_time(first_high_time)) : Json(nullptr)},
                {"last_high_time", has_last_high ? Json(format_time(last_high_time)) : Json(nullptr)},
                {"last_fall_time", has_last_fall ? Json(format_time(last_fall_time)) : Json(nullptr)},
                {"max_high_cycles", max_high_cycles}
            };
        }
    }
    return data;
}

Json ai_counter_statistics(const Json& args, std::string& error) {
    ClockSampleSpec clock_sample;
    if (!clock_sample_from_args(args, clock_sample, error)) return Json();
    std::string clock = clock_sample.clock;
    if (clock.empty()) {
        error = "MISSING_FIELD: counter.statistics requires args.clock";
        return Json();
    }
    if (!args.contains("time_range") && !args.contains("begin") && !args.contains("end") &&
        !args.contains("from") && !args.contains("to") && !args.contains("around")) {
        error = "MISSING_FIELD: counter.statistics requires args.time_range";
        return Json();
    }

    npiFsdbTime begin = 0, end = 0;
    if (!json_time_range(args, begin, end, error)) return Json();

    Json signal_union = Json::object();
    std::string valid_expr;
    CounterInput counter;
    if (!build_counter_inputs(args, signal_union, valid_expr, counter, error)) return Json();

    std::vector<std::string> aliases, paths;
    fsdbSigVec_t handles;
    if (!build_signal_alias_handles(signal_union, aliases, paths, handles, error)) return Json();
    std::vector<ClockSampleSignal> sample_signals;
    for (size_t i = 0; i < aliases.size(); ++i) {
        sample_signals.push_back({aliases[i], paths[i], handles[i]});
    }
    int counter_width = 0;
    bool counter_width_reliable = true;
    for (const std::string& counter_alias : counter.aliases) {
        auto alias = std::find(aliases.begin(), aliases.end(), counter_alias);
        if (alias == aliases.end()) {
            counter_width_reliable = false;
            break;
        }
        const size_t index = static_cast<size_t>(alias - aliases.begin());
        const FsdbSignalWidth width = fsdb_signal_width(handles[index]);
        if (!width.reliable || width.width <= 0) {
            counter_width_reliable = false;
            break;
        }
        counter_width += width.width;
    }
    auto counter_value_json = [&](const std::string& bits) {
        return xdebug_core::logic_value_json(
            xdebug_core::logic_value_from_fsdb_raw(
                bits, 'b', counter_width_reliable ? counter_width : 0));
    };

    const int evidence_limit = args.value("line_limit", 100);
    const int max_samples = args.value("max_samples", -1);
    int samples = 0;
    bool truncated = false;
    int valid_count = 0, valid_false_count = 0, unknown_count = 0;
    bool have_value = false;
    uint64_t min_value = 0, max_value = 0;
    std::string min_bits, max_bits;
    int min_count = 0, max_count = 0;
    npiFsdbTime min_first_time = 0, max_first_time = 0;
    long double sum = 0.0;
    Json evidence = Json::array();
    int evidence_count = 0;
    bool have_previous_value = false;
    uint64_t previous_value = 0;
    auto add_evidence = [&](npiFsdbTime time, const std::string& kind, const Json& value) {
        ++evidence_count;
        if (evidence_limit < 0 || static_cast<int>(evidence.size()) < evidence_limit)
            evidence.push_back({{"time", format_time(time)}, {"kind", kind}, {"value", value}});
    };

    Expression compiled_valid_expr;
    if (!compiled_valid_expr.parse(valid_expr, error)) return Json();

    ClockSampleScanner scanner(g_fsdb_file, clock_sample);
    if (!scanner.scan(sample_signals, begin, end, npiFsdbBinStrVal, 'b', max_samples,
        [&](const ClockSample& sample) -> bool {
            npiFsdbTime t = sample.time;
            std::map<std::string, std::string> values = clock_sample_value_map(sample_signals, sample.values);
            ExpressionResult eval_res =
                compiled_valid_expr.evaluate(expression_stream_values_from_raw(values));
            if (!eval_res.ok) {
                error = eval_res.message;
                return false;
            }
            ExprTri valid = expression_tri_from_value(eval_res.value);
            if (valid == ExprTri::False) {
                valid_false_count++;
                return true;
            }
            if (valid == ExprTri::Unknown) {
                unknown_count++;
                add_evidence(t, "unknown_valid", nullptr);
                return true;
            }

            std::string bits = counter_bits_from_values(counter, values);
            uint64_t value = 0;
            std::string parse_error;
            if (!bits_to_u64(bits, value, parse_error)) {
                if (!parse_error.empty()) {
                    error = parse_error;
                    return false;
                }
                unknown_count++;
                add_evidence(t, "unknown_counter", nullptr);
                return true;
            }

            if (!have_previous_value || value != previous_value) {
                add_evidence(t, have_previous_value ? "value_change" : "initial",
                             counter_value_json(bits));
                previous_value = value;
                have_previous_value = true;
            }

            valid_count++;
            sum += static_cast<long double>(value);
            if (!have_value) {
                have_value = true;
                min_value = max_value = value;
                min_bits = max_bits = bits;
                min_count = max_count = 1;
                min_first_time = max_first_time = t;
                return true;
            }
            if (value < min_value) {
                min_value = value;
                min_bits = bits;
                min_count = 1;
                min_first_time = t;
            } else if (value == min_value) {
                min_count++;
            }
            if (value > max_value) {
                max_value = value;
                max_bits = bits;
                max_count = 1;
                max_first_time = t;
            } else if (value == max_value) {
                max_count++;
            }
            return true;
        }, error, samples, truncated)) return Json();

    Json data;
    data["summary"] = {
        {"sample_count", samples},
        {"valid_count", valid_count},
        {"clock", clock},
        {"begin", format_time(begin)},
        {"end", format_time(end)},
        {"valid_false_count", valid_false_count},
        {"unknown_count", unknown_count}
    };
    const bool response_truncated = evidence_limit >= 0 && evidence_count > evidence_limit;
    std::vector<std::string> truncation_scopes;
    if (truncated) truncation_scopes.push_back("analysis_samples");
    if (response_truncated) truncation_scopes.push_back("response_evidence");
    xdebug_core::set_completeness(
        data["summary"],
        !truncated,
        !truncated,
        response_truncated,
        static_cast<std::size_t>(evidence_count),
        evidence.size(),
        truncation_scopes);
    data["evidence"] = evidence;
    data["sampling"] = clock_sampling_contract_json(clock_sample);
    data["cnt"] = args["cnt"];
    data["vld"] = args["vld"];
    if (have_value) {
        data["summary"]["min_value"] = counter_value_json(min_bits);
        data["summary"]["max_value"] = counter_value_json(max_bits);
        data["summary"]["average_value"] =
            long_double_to_decimal(sum / static_cast<long double>(valid_count));
        data["min_count"] = min_count;
        data["max_count"] = max_count;
        data["min_first_time"] = format_time(min_first_time);
        data["max_first_time"] = format_time(max_first_time);
    }
    return data;
}


}  // namespace xdebug_waveform
