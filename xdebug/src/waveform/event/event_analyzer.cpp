#include "event_analyzer.h"
#include "event_expr.h"
#include "core/session/request_deadline.h"
#include "../common/clock_sampling.h"
#include "../common/clock_interval_scanner.h"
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

static bool has_unknown_bit(const std::string& value) {
    for (char c : value) {
        if (c == 'x' || c == 'X' || c == 'z' || c == 'Z') return true;
    }
    return false;
}

static std::string extract_slice_from_bits(const std::string& bits, int left, int right) {
    if (bits.empty()) return "";
    int hi = std::max(left, right);
    int lo = std::min(left, right);
    if (hi < 0 || lo < 0 || static_cast<size_t>(hi) >= bits.size()) return "";
    size_t start = bits.size() - 1 - static_cast<size_t>(hi);
    size_t end = bits.size() - 1 - static_cast<size_t>(lo);
    if (start > end || end >= bits.size()) return "";
    return bits.substr(start, end - start + 1);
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
    struct BoundField {
        std::string name;
        size_t signal_slot = 0;
        int left = 0;
        int right = 0;
    };
    std::map<std::string, size_t> alias_to_slot;
    std::vector<std::string> slot_names;
    slot_names.reserve(aliases.size() + config.fields.size());
    for (size_t i = 0; i < aliases.size(); ++i) {
        alias_to_slot[aliases[i]] = i;
        slot_names.push_back(aliases[i]);
    }
    std::vector<BoundField> bound_fields;
    bound_fields.reserve(config.fields.size());
    for (const auto& kv : config.fields) {
        auto it = alias_to_slot.find(kv.second.signal_alias);
        if (it == alias_to_slot.end()) continue;
        BoundField bf;
        bf.name = kv.first;
        bf.signal_slot = it->second;
        bf.left = kv.second.left;
        bf.right = kv.second.right;
        bound_fields.push_back(bf);
        slot_names.push_back(kv.first);
    }
    compiled_expr.bind_slots(slot_names);

    // Precompute minimal signal/field sets referenced by compiled_expr so
    // non-matching intervals skip converting and slicing unused aliases.
    const std::set<std::string>& expr_aliases = compiled_expr.aliases();
    std::vector<std::uint8_t> signal_needed(aliases.size(), 0);
    std::vector<std::uint8_t> field_needed(bound_fields.size(), 0);
    for (size_t i = 0; i < aliases.size(); ++i) {
        if (expr_aliases.find(aliases[i]) != expr_aliases.end()) {
            signal_needed[i] = 1;
        }
    }
    for (size_t f = 0; f < bound_fields.size(); ++f) {
        if (expr_aliases.find(bound_fields[f].name) != expr_aliases.end()) {
            field_needed[f] = 1;
            signal_needed[bound_fields[f].signal_slot] = 1;
        }
    }
    std::vector<size_t> used_signal_slots;
    used_signal_slots.reserve(aliases.size());
    for (size_t i = 0; i < aliases.size(); ++i) {
        if (signal_needed[i]) used_signal_slots.push_back(i);
    }
    std::vector<size_t> used_field_indices;
    std::vector<size_t> unused_field_indices;
    used_field_indices.reserve(bound_fields.size());
    for (size_t f = 0; f < bound_fields.size(); ++f) {
        if (field_needed[f]) used_field_indices.push_back(f);
        else unused_field_indices.push_back(f);
    }
    bool validated_unused_fields = unused_field_indices.empty();

    std::vector<ClockSampleSignal> sample_signals;
    if (rst) sample_signals.push_back({"__reset", config.reset.signal, rst});
    for (size_t i = 0; i < aliases.size(); ++i) {
        sample_signals.push_back({aliases[i], paths[i], signal_handles[i]});
    }

    std::uint64_t matched_count = 0;
    npiFsdbTime first_match_time = 0;
    npiFsdbTime last_match_time = 0;
    std::vector<ExpressionValue> slot_values(slot_names.size());
    bool has_cached_eval = false;
    bool cached_in_reset = false;
    ExprTri cached_matched = ExprTri::False;
    std::map<std::string, std::string> cached_value_map;
    std::map<std::string, std::string> cached_field_map;
    bool cached_maps_ready = false;

    auto load_signal_slot = [&](size_t slot_idx,
                                const std::vector<std::string>& raw_values,
                                size_t val_offset) {
        if (val_offset + slot_idx < raw_values.size()) {
            expression_value_from_binary_raw(raw_values[val_offset + slot_idx],
                                             slot_values[slot_idx]);
        } else {
            slot_values[slot_idx].bits = "0";
            slot_values[slot_idx].known = true;
        }
    };

    auto slice_field_into_slot = [&](size_t f, std::string& slice_err) -> bool {
        const BoundField& bf = bound_fields[f];
        std::string sliced = extract_slice_from_bits(
            slot_values[bf.signal_slot].bits, bf.left, bf.right);
        if (sliced.empty()) {
            slice_err = "Failed to slice field " + bf.name;
            return false;
        }
        ExpressionValue& fv = slot_values[aliases.size() + f];
        fv.known = !has_unknown_bit(sliced);
        fv.bits = std::move(sliced);
        return true;
    };

    auto prepare_eval_slots = [&](const std::vector<std::string>& raw_values,
                                  size_t val_offset,
                                  std::string& prep_err) -> bool {
        for (size_t i : used_signal_slots) {
            load_signal_slot(i, raw_values, val_offset);
        }
        for (size_t f : used_field_indices) {
            if (!slice_field_into_slot(f, prep_err)) return false;
        }
        if (!validated_unused_fields) {
            for (size_t f : unused_field_indices) {
                const BoundField& bf = bound_fields[f];
                if (!signal_needed[bf.signal_slot]) {
                    load_signal_slot(bf.signal_slot, raw_values, val_offset);
                }
                if (!slice_field_into_slot(f, prep_err)) return false;
            }
            validated_unused_fields = true;
        }
        return true;
    };

    auto build_cached_maps = [&](const std::vector<std::string>& raw_values,
                                 size_t val_offset,
                                 std::string& map_err) -> bool {
        if (cached_maps_ready) return true;
        cached_value_map.clear();
        for (size_t i = 0; i < aliases.size(); ++i) {
            const std::string& raw =
                (val_offset + i < raw_values.size()) ? raw_values[val_offset + i]
                                                     : std::string("0");
            cached_value_map[aliases[i]] = value_with_prefix(raw, 'b');
        }
        cached_field_map.clear();
        for (size_t f : unused_field_indices) {
            const BoundField& bf = bound_fields[f];
            if (!signal_needed[bf.signal_slot]) {
                load_signal_slot(bf.signal_slot, raw_values, val_offset);
            }
            if (!slice_field_into_slot(f, map_err)) {
                return false;
            }
        }
        for (size_t f = 0; f < bound_fields.size(); ++f) {
            cached_field_map[bound_fields[f].name] =
                "'b" + slot_values[aliases.size() + f].bits;
        }
        cached_maps_ready = true;
        return true;
    };

    auto need_record_store = [&]() -> bool {
        if (query.retain_last_only) return true;
        if (query.record_cap >= 0 &&
            static_cast<int>(records.size()) >= query.record_cap) {
            return false;
        }
        return true;
    };

    auto emit_match = [&](npiFsdbTime t,
                          const std::vector<std::string>& raw_values,
                          size_t val_offset,
                          std::string& emit_err) -> bool {
        ++matched_count;
        if (matched_count == 1) first_match_time = t;
        last_match_time = t;
        if (!need_record_store()) return true;
        if (!build_cached_maps(raw_values, val_offset, emit_err)) return false;
        EventRecord rec;
        rec.time = t;
        rec.signals = cached_value_map;
        rec.fields = cached_field_map;
        rec.signal_widths = precomputed_signal_widths;
        rec.field_widths = precomputed_field_widths;
        if (query.retain_last_only && !records.empty()) records[0] = std::move(rec);
        else records.push_back(std::move(rec));
        return true;
    };

    std::uint64_t sample_count = 0;
    bool truncated = false;
    const size_t val_offset = rst ? 1 : 0;

    // L2 fast path: interval-driven scan over non-clock signal changes backed
    // by the session ClockEdgeCache.
    bool used_interval_path = false;
    ClockIntervalScanner interval_scanner(file, clock_sample);
    if (!interval_scanner.try_scan(
            sample_signals, query.begin, query.end, npiFsdbBinStrVal,
            query.max_samples,
            [&](const ClockIntervalBatch& batch, std::size_t& consumed,
                std::string& cb_error) -> bool {
                const std::vector<std::string>& raw_vals = *batch.values;
                const std::vector<npiFsdbTime>& edge_times = batch.edges->times;
                const std::size_t seg_cnt = batch.seg_hi - batch.seg_lo;
                consumed = seg_cnt;
                if (rst && raw_vals.empty()) {
                    cb_error = "Failed to sample reset signal";
                    return false;
                }
                if (config.has_reset && reset_is_active(config.reset, raw_vals[0])) {
                    return true;
                }
                if (!prepare_eval_slots(raw_vals, val_offset, cb_error)) {
                    return false;
                }
                ExpressionResult evaluated = compiled_expr.evaluate_slots(slot_values);
                if (!evaluated.ok) {
                    cb_error = evaluated.message;
                    return false;
                }
                if (expression_tri_from_value(evaluated.value) != ExprTri::True) {
                    return true;
                }

                cached_maps_ready = false;
                if (query.limit > 0) {
                    const int already = static_cast<int>(records.size());
                    const int need = query.limit - already;
                    if (need <= 0) {
                        consumed = 0;
                        return false;
                    }
                    const std::size_t take =
                        std::min<std::size_t>(seg_cnt, static_cast<std::size_t>(need));
                    for (std::size_t k = 0; k < take; ++k) {
                        if ((k & 1023U) == 0) {
                            xdebug_core::request_deadline_checkpoint();
                        }
                        if (!emit_match(edge_times[batch.seg_lo + k], raw_vals,
                                        val_offset, cb_error)) {
                            return false;
                        }
                    }
                    consumed = take;
                    return static_cast<int>(records.size()) < query.limit;
                }
                if (query.retain_last_only) {
                    if (matched_count == 0) first_match_time = edge_times[batch.seg_lo];
                    matched_count += static_cast<std::uint64_t>(seg_cnt);
                    last_match_time = edge_times[batch.seg_hi - 1];
                    if (!build_cached_maps(raw_vals, val_offset, cb_error)) {
                        return false;
                    }
                    EventRecord rec;
                    rec.time = last_match_time;
                    rec.signals = cached_value_map;
                    rec.fields = cached_field_map;
                    rec.signal_widths = precomputed_signal_widths;
                    rec.field_widths = precomputed_field_widths;
                    if (!records.empty()) records[0] = std::move(rec);
                    else records.push_back(std::move(rec));
                    return true;
                }
                if (query.record_cap >= 0) {
                    const int already = static_cast<int>(records.size());
                    const std::size_t room =
                        already < query.record_cap
                            ? static_cast<std::size_t>(query.record_cap - already)
                            : 0;
                    const std::size_t store = std::min(seg_cnt, room);
                    if (matched_count == 0) first_match_time = edge_times[batch.seg_lo];
                    matched_count += static_cast<std::uint64_t>(seg_cnt);
                    last_match_time = edge_times[batch.seg_hi - 1];
                    if (store > 0) {
                        if (!build_cached_maps(raw_vals, val_offset, cb_error)) {
                            return false;
                        }
                        for (std::size_t k = 0; k < store; ++k) {
                            if ((k & 1023U) == 0) {
                                xdebug_core::request_deadline_checkpoint();
                            }
                            EventRecord rec;
                            rec.time = edge_times[batch.seg_lo + k];
                            rec.signals = cached_value_map;
                            rec.fields = cached_field_map;
                            rec.signal_widths = precomputed_signal_widths;
                            rec.field_widths = precomputed_field_widths;
                            records.push_back(std::move(rec));
                        }
                    }
                    return true;
                }
                for (std::size_t k = 0; k < seg_cnt; ++k) {
                    if ((k & 1023U) == 0) {
                        xdebug_core::request_deadline_checkpoint();
                    }
                    if (!emit_match(edge_times[batch.seg_lo + k], raw_vals,
                                    val_offset, cb_error)) {
                        return false;
                    }
                }
                return true;
            },
            error, sample_count, truncated, used_interval_path)) {
        return false;
    }

    if (!used_interval_path) {
    int l1_sample_count = 0;
    ClockSampleScanner scanner(file, clock_sample);
    if (!scanner.scan(sample_signals, query.begin, query.end, npiFsdbBinStrVal, '\0', query.max_samples,
        [&](const ClockSample& sample) -> bool {
            if (sample.time < query.begin || sample.time > query.end) return true;
            if (rst && sample.values.empty()) {
                error = "Failed to sample reset signal";
                return false;
            }
            if (!sample.values_changed && has_cached_eval) {
                if (!cached_in_reset && cached_matched == ExprTri::True) {
                    if (!emit_match(sample.time, sample.values, val_offset, error)) {
                        return false;
                    }
                }
                return query.limit <= 0 || static_cast<int>(records.size()) < query.limit;
            }

            has_cached_eval = true;
            cached_maps_ready = false;
            if (config.has_reset && reset_is_active(config.reset, sample.values[0])) {
                cached_in_reset = true;
                cached_matched = ExprTri::False;
                return true;
            }
            cached_in_reset = false;

            if (!prepare_eval_slots(sample.values, val_offset, error)) {
                return false;
            }

            ExpressionResult evaluated = compiled_expr.evaluate_slots(slot_values);
            if (!evaluated.ok) {
                error = evaluated.message;
                return false;
            }
            cached_matched = expression_tri_from_value(evaluated.value);
            if (cached_matched == ExprTri::True) {
                if (!emit_match(sample.time, sample.values, val_offset, error)) {
                    return false;
                }
            }
            return query.limit <= 0 || static_cast<int>(records.size()) < query.limit;
        }, error, l1_sample_count, truncated)) {
        return false;
    }
    sample_count = static_cast<std::uint64_t>(l1_sample_count);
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
