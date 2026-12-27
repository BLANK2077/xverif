#include "event_analyzer.h"
#include "event_expr.h"
#include "../common/clock_sampling.h"
#include "../common/expression.h"
#include "../io/fsdb_value_reader.h"
#include "../io/fsdb_scan_utils.h"

#include "npi_L1.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <cstdlib>
#include <sstream>

namespace xdebug_waveform {

static std::string strip_value_prefix(const std::string& value) {
    if (value.size() >= 2 && value[0] == '\'' &&
        (value[1] == 'b' || value[1] == 'B' || value[1] == 'h' || value[1] == 'H' ||
         value[1] == 'd' || value[1] == 'D')) {
        return value.substr(2);
    }
    return value;
}

static std::string bits_only(const std::string& value) {
    std::string raw = strip_value_prefix(value);
    std::string out;
    for (char c : raw) {
        if (c == '0' || c == '1' || c == 'x' || c == 'X' || c == 'z' || c == 'Z') {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    return out;
}

static bool has_unknown_bit(const std::string& value) {
    for (char c : value) {
        if (c == 'x' || c == 'X' || c == 'z' || c == 'Z') return true;
    }
    return false;
}

static std::string extract_slice_value(const std::string& value, int left, int right) {
    std::string bits = bits_only(value);
    if (bits.empty()) return "";
    int hi = std::max(left, right);
    int lo = std::min(left, right);
    if (hi < 0 || lo < 0 || static_cast<size_t>(hi) >= bits.size()) return "";
    size_t start = bits.size() - 1 - static_cast<size_t>(hi);
    size_t end = bits.size() - 1 - static_cast<size_t>(lo);
    if (start > end || end >= bits.size()) return "";
    return "'b" + bits.substr(start, end - start + 1);
}

static ExpressionValue expr_value_from_binary_sample(const std::string& value) {
    std::string bits = bits_only(value);
    if (bits.empty()) return ExpressionValue{"x", false};
    return ExpressionValue{bits, !has_unknown_bit(bits)};
}

bool EventAnalyzer::validate_config(npiFsdbFileHandle file,
                                    const EventConfig& config,
                                    std::vector<std::string>& ordered_aliases,
                                    std::vector<std::string>& ordered_paths,
                                    std::string& error) {
    ordered_aliases.clear();
    ordered_paths.clear();
    if (config.clock_sample.clock.empty()) {
        error = "Event config requires clock";
        return false;
    }
    if (config.signals.empty()) {
        error = "Event config requires at least one signal alias";
        return false;
    }
    if (!npi_fsdb_sig_by_name(file, config.clock_sample.clock.c_str(), NULL)) {
        error = "Clock signal not found: " + config.clock_sample.clock;
        return false;
    }
    if (fsdb_signal_is_aggregate_root(
            npi_fsdb_sig_by_name(
                file, config.clock_sample.clock.c_str(), NULL))) {
        error = aggregate_signal_error_message(config.clock_sample.clock);
        return false;
    }
    if (config.has_reset) {
        npiFsdbSigHandle reset_sig =
            npi_fsdb_sig_by_name(file, config.reset.signal.c_str(), NULL);
        if (!reset_sig) {
            error = "Reset signal not found: " + config.reset.signal;
            return false;
        }
        if (fsdb_signal_is_aggregate_root(reset_sig)) {
            error = aggregate_signal_error_message(config.reset.signal);
            return false;
        }
    }
    for (const auto& kv : config.signals) {
        npiFsdbSigHandle sig =
            npi_fsdb_sig_by_name(file, kv.second.c_str(), NULL);
        if (!sig) {
            error = "Signal not found for alias " + kv.first + ": " + kv.second;
            return false;
        }
        if (fsdb_signal_is_aggregate_root(sig)) {
            error = aggregate_signal_error_message(kv.second);
            return false;
        }
        ordered_aliases.push_back(kv.first);
        ordered_paths.push_back(kv.second);
    }
    for (const auto& kv : config.fields) {
        if (config.signals.find(kv.second.signal_alias) == config.signals.end()) {
            error = "Field " + kv.first + " references unknown signal alias: " + kv.second.signal_alias;
            return false;
        }
        if (kv.second.left < 0 || kv.second.right < 0) {
            error = "Field " + kv.first + " has negative bit index";
            return false;
        }
    }
    return true;
}

bool EventAnalyzer::analyze(npiFsdbFileHandle file,
                            const EventConfig& config,
                            const EventQuery& query,
                            std::vector<EventRecord>& records,
                            std::string& error) {
    records.clear();
    ClockSampleSpec clock_sample = config.clock_sample;
    if (!normalize_clock_sample_spec(file, clock_sample, error)) return false;
    std::vector<std::string> aliases;
    std::vector<std::string> paths;
    if (!validate_config(file, config, aliases, paths, error)) return false;

    Expression compiled_expr;
    if (!compiled_expr.parse(query.expr, error)) return false;
    std::set<std::string> known_aliases(aliases.begin(), aliases.end());
    for (const auto& kv : config.fields) known_aliases.insert(kv.first);
    for (const auto& alias : compiled_expr.aliases()) {
        if (known_aliases.find(alias) == known_aliases.end()) {
            error = "Unknown alias in expression: " + alias;
            return false;
        }
    }

    npiFsdbSigHandle rst = nullptr;
    if (config.has_reset) {
        rst = npi_fsdb_sig_by_name(file, config.reset.signal.c_str(), NULL);
        if (!rst) {
            error = "Reset signal not found: " + config.reset.signal;
            return false;
        }
        NPI_INT32 reset_width = 0;
        if (!npi_fsdb_sig_property(npiFsdbSigRangeSize, rst, &reset_width) || reset_width != 1) {
            error = "Reset signal must be one bit: " + config.reset.signal;
            return false;
        }
    }

    fsdbSigVec_t signal_handles;
    std::map<std::string, int> precomputed_signal_widths;
    for (size_t i = 0; i < paths.size(); ++i) {
        npiFsdbSigHandle sig = npi_fsdb_sig_by_name(file, paths[i].c_str(), NULL);
        if (!sig) {
            error = "Signal not found: " + paths[i];
            return false;
        }
        signal_handles.push_back(sig);
        FsdbSignalWidth width = fsdb_signal_width(sig);
        precomputed_signal_widths[aliases[i]] = width.reliable ? width.width : 0;
    }
    std::map<std::string, int> precomputed_field_widths;
    for (const auto& kv : config.fields) {
        precomputed_field_widths[kv.first] =
            std::abs(kv.second.left - kv.second.right) + 1;
    }
    std::vector<ClockSampleSignal> sample_signals;
    if (rst) sample_signals.push_back({"__reset", config.reset.signal, rst});
    for (size_t i = 0; i < aliases.size(); ++i) {
        sample_signals.push_back({aliases[i], paths[i], signal_handles[i]});
    }

    int matched_count = 0;
    npiFsdbTime first_match_time = 0;
    npiFsdbTime last_match_time = 0;
    auto process_edge = [&](npiFsdbTime t,
                            const std::string& sampled_rst_value,
                            const std::vector<std::string>& sampled_values,
                            std::string& process_error) -> bool {
        if (t < query.begin || t > query.end) return true;

        if (config.has_reset) {
            if (reset_is_active(config.reset, sampled_rst_value)) return true;
        }

        std::map<std::string, std::string> value_map;
        std::map<std::string, ExpressionValue> expr_values;
        for (size_t i = 0; i < aliases.size(); ++i) {
            value_map[aliases[i]] = sampled_values[i];
            expr_values[aliases[i]] = expr_value_from_binary_sample(sampled_values[i]);
        }

        std::map<std::string, std::string> field_map;
        for (const auto& kv : config.fields) {
            auto sig_it = value_map.find(kv.second.signal_alias);
            if (sig_it == value_map.end()) continue;
            std::string sliced = extract_slice_value(sig_it->second, kv.second.left, kv.second.right);
            if (sliced.empty()) {
                process_error = "Failed to slice field " + kv.first;
                return false;
            }
            field_map[kv.first] = sliced;
            expr_values[kv.first] = expr_value_from_binary_sample(sliced);
        }

        ExpressionResult evaluated = compiled_expr.evaluate(expr_values);
        if (!evaluated.ok) {
            process_error = evaluated.message;
            return false;
        }
        ExprTri matched = expression_tri_from_value(evaluated.value);
        if (matched == ExprTri::True) {
            ++matched_count;
            if (matched_count == 1) first_match_time = t;
            last_match_time = t;
            EventRecord rec;
            rec.time = t;
            rec.signals = std::move(value_map);
            rec.fields = std::move(field_map);
            rec.signal_widths = precomputed_signal_widths;
            rec.field_widths = precomputed_field_widths;
            if (query.retain_last_only && !records.empty()) records[0] = std::move(rec);
            else records.push_back(std::move(rec));
        }
        return true;
    };

    ClockSampleScanner scanner(file, clock_sample);
    int sample_count = 0;
    bool truncated = false;
    if (!scanner.scan(sample_signals, query.begin, query.end, npiFsdbBinStrVal, 'b', query.max_samples,
        [&](const ClockSample& sample) -> bool {
            size_t offset = 0;
            std::string sampled_rst_value = "'b1";
            if (rst) {
                if (sample.values.empty()) {
                    error = "Failed to sample reset signal";
                    return false;
                }
                sampled_rst_value = sample.values[0];
                offset = 1;
            }
            std::vector<std::string> sampled_values(aliases.size(), "'b0");
            for (size_t i = 0; i < aliases.size() && offset + i < sample.values.size(); ++i) {
                sampled_values[i] = sample.values[offset + i];
            }
            if (!process_edge(sample.time, sampled_rst_value, sampled_values, error)) return false;
            return query.limit <= 0 || static_cast<int>(records.size()) < query.limit;
        }, error, sample_count, truncated)) {
        return false;
    }

    if (!error.empty()) {
        return false;
    }

    if (query.stats) {
        query.stats->sample_count = sample_count;
        query.stats->matched_count = matched_count;
        query.stats->first_match_time = first_match_time;
        query.stats->last_match_time = last_match_time;
        query.stats->sample_budget_exhausted = truncated;
    }

    return true;
}

} // namespace xdebug_waveform
