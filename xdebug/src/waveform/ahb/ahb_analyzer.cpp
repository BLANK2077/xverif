#include "ahb_analyzer.h"

#include "../cache/analysis_probe.h"
#include "../cache/analysis_size_estimator.h"
#include "../common/clock_sampling.h"
#include "../common/reset_config.h"
#include "../server/fsdb_value_reader.h"

#include "json.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace xdebug_waveform {

namespace {

constexpr std::uint32_t kAhbFingerprintVersion = 1;
const char* kAhbResultTypeTag = "ahb_result.v1";

// The cache key must change whenever the interface mapping or sampling spec
// changes, otherwise a query could observe another interface's canonical
// result.
std::string normalized_ahb_config_semantics(const AhbConfig& config) {
    nlohmann::ordered_json value;
    value["haddr"] = config.haddr;
    value["htrans"] = config.htrans;
    value["hwrite"] = config.hwrite;
    value["hready"] = config.hready;
    value["hresp"] = config.hresp;
    value["hwdata"] = config.hwdata;
    value["hrdata"] = config.hrdata;
    value["hburst"] = config.hburst;
    value["hsize"] = config.hsize;
    value["hprot"] = config.hprot;
    value["hnonsec"] = config.hnonsec;
    value["clock"] = config.clock_sample.clock;
    value["edge"] = clock_edge_kind_text(config.clock_sample.edge);
    if (config.clock_sample.edge != ClockEdgeKind::Negedge) {
        value["sample_point"] =
            clock_sample_point_text(config.clock_sample.sample_point);
    }
    value["reset"] = reset_config_json(config.reset);
    return value.dump();
}

}  // namespace

void AhbAnalyzer::configure_repository(AnalysisRepository* repository,
                                       const std::string& session_id,
                                       const FsdbIdentity& fsdb_identity) {
    repository_ = repository;
    session_id_ = session_id;
    fsdb_identity_ = fsdb_identity;
    keys_.clear();
    last_cache_error_ = AnalysisCacheError();
}

AnalysisCacheKey AhbAnalyzer::cache_key(const AhbConfig& config) const {
    return make_analysis_cache_key(
        "ahb", session_id_, fsdb_identity_, kAhbFingerprintVersion,
        normalized_ahb_config_semantics(config), AnalysisCacheScope::Full);
}

const AhbResult* AhbAnalyzer::get_result_internal(
    const std::string& name, std::uint64_t* generation) const {
    if (repository_ == nullptr) return nullptr;
    auto found = keys_.find(name);
    if (found == keys_.end()) return nullptr;
    return repository_->peek_canonical<AhbResult>(
        found->second, kAhbResultTypeTag, generation).get();
}

const AhbResult* AhbAnalyzer::get_result(const std::string& name) const {
    return get_result_internal(name, nullptr);
}

bool AhbAnalyzer::analyze(const std::string& name, npiFsdbFileHandle file,
                          const AhbConfig& config,
                          AnalysisCacheError* cache_error) {
    last_cache_error_ = AnalysisCacheError();
    if (repository_ == nullptr) {
        last_cache_error_.code = "ANALYSIS_REPOSITORY_UNAVAILABLE";
        last_cache_error_.message = "AHB analysis repository is not configured";
        if (cache_error != nullptr) *cache_error = last_cache_error_;
        return false;
    }
    const AnalysisCacheKey key = cache_key(config);
    auto previous_key = keys_.find(name);
    if (previous_key != keys_.end() && !(previous_key->second == key)) {
        for (int filter = 0; filter < 3; ++filter)
            repository_->erase_cursor(cursor_id(name, filter));
    }
    keys_[name] = key;

    const AnalysisAcquireStatus acquire = repository_->begin_canonical(
        key, kAhbResultTypeTag, sizeof(AhbResult), last_cache_error_);
    if (acquire == AnalysisAcquireStatus::Hit) return true;
    if (acquire != AnalysisAcquireStatus::BuildStarted) {
        if (cache_error != nullptr) *cache_error = last_cache_error_;
        return false;
    }

    auto fail_build = [&](const std::string& reason) {
        repository_->fail_canonical(key, reason);
        if (last_cache_error_.message.empty())
            last_cache_error_.message = "failed to build AHB analysis";
        if (cache_error != nullptr) *cache_error = last_cache_error_;
        return false;
    };

    try {
        ClockSampleSpec clock_sample = config.clock_sample;
        std::string normalize_error;
        if (!normalize_clock_sample_spec(file, clock_sample, normalize_error)) {
            last_cache_error_.message = normalize_error;
            return fail_build("clock_normalization_failed");
        }

        // Required signals first so their slot indices are stable.
        std::vector<std::string> signals = {
            config.reset.signal, config.haddr, config.htrans, config.hwrite,
            config.hready, config.hresp, config.hwdata, config.hrdata
        };
        AhbSignalSlots slots;
        slots.reset = 0;
        slots.haddr = 1;
        slots.htrans = 2;
        slots.hwrite = 3;
        slots.hready = 4;
        slots.hresp = 5;
        slots.hwdata = 6;
        slots.hrdata = 7;

        auto add_optional = [&](const std::string& path, int& slot) {
            if (path.empty()) return;
            slot = static_cast<int>(signals.size());
            signals.push_back(path);
        };
        add_optional(config.hburst, slots.hburst);
        add_optional(config.hsize, slots.hsize);
        add_optional(config.hprot, slots.hprot);
        add_optional(config.hnonsec, slots.hnonsec);

        std::vector<npiFsdbSigHandle> handles;
        handles.reserve(signals.size());
        for (const auto& signal : signals) {
            npiFsdbSigHandle handle =
                npi_fsdb_sig_by_name(file, signal.c_str(), NULL);
            if (!handle) {
                last_cache_error_.message = "AHB signal not found: " + signal;
                return fail_build("signal_not_found");
            }
            handles.push_back(handle);
        }
        std::vector<ClockSampleSignal> sample_signals;
        sample_signals.reserve(signals.size());
        for (std::size_t i = 0; i < signals.size(); ++i)
            sample_signals.push_back({signals[i], signals[i], handles[i]});

        AhbSignalWidths widths;
        widths.addr = fsdb_signal_width(handles[slots.haddr]).width;
        widths.data_write = fsdb_signal_width(handles[slots.hwdata]).width;
        widths.data_read = fsdb_signal_width(handles[slots.hrdata]).width;
        if (slots.hburst >= 0)
            widths.burst = fsdb_signal_width(handles[slots.hburst]).width;
        if (slots.hsize >= 0)
            widths.size = fsdb_signal_width(handles[slots.hsize]).width;
        if (slots.hprot >= 0)
            widths.prot = fsdb_signal_width(handles[slots.hprot]).width;
        if (slots.hnonsec >= 0)
            widths.nonsec = fsdb_signal_width(handles[slots.hnonsec]).width;

        npiFsdbTime min_time = 0;
        npiFsdbTime max_time = 0;
        npi_fsdb_min_time(file, &min_time);
        npi_fsdb_max_time(file, &max_time);

        AhbResult result;
        AhbPhaseDecoder decoder(config, slots, widths);

        ClockSampleScanner scanner(file, clock_sample);
        std::string scan_error;
        int sample_count = 0;
        bool truncated = false;
        std::size_t observed_samples = 0;
        bool budget_failed = false;

        analysis_probe().record(
            "scan", "ahb", name,
            AnalysisProbeMetrics{repository_->stats().canonical_entry_count,
                                 repository_->stats().index_count, 0, 0, 1});

        const bool scan_ok = scanner.scan(
            sample_signals, min_time, max_time, npiFsdbHexStrVal, '\0', -1,
            [&](const ClockSample& sample) -> bool {
                AhbTransfer transfer;
                if (decoder.on_edge(sample.time, sample.values, transfer)) {
                    if (transfer.is_write) result.writes.push_back(transfer);
                    else result.reads.push_back(transfer);
                }
                ++observed_samples;
                if ((observed_samples & (observed_samples - 1)) == 0 &&
                    !repository_->update_canonical_build_bytes(
                        key, estimate_ahb_result_bytes(result),
                        last_cache_error_)) {
                    budget_failed = true;
                    return false;
                }
                return true;
            },
            scan_error, sample_count, truncated);

        if (budget_failed) {
            if (cache_error != nullptr) *cache_error = last_cache_error_;
            return false;
        }
        if (!scan_ok) {
            last_cache_error_.message = scan_error;
            return fail_build("scan_failed");
        }

        result.diagnostics.sample_count = static_cast<std::size_t>(sample_count);
        result.diagnostics.full_scan_count = 1;
        result.diagnostics.analysis_complete = !truncated;
        result.diagnostics.dropped_pending = decoder.dropped_pending();
        result.diagnostics.scan_begin = min_time;
        result.diagnostics.scan_end = max_time;

        // Data phases complete in time order, but sort explicitly so the
        // canonical ordering never depends on scanner behaviour.
        auto cmp = [](const AhbTransfer& a, const AhbTransfer& b) {
            return a.time < b.time;
        };
        std::sort(result.writes.begin(), result.writes.end(), cmp);
        std::sort(result.reads.begin(), result.reads.end(), cmp);
        result.all.reserve(result.writes.size() + result.reads.size());
        std::size_t write_index = 0;
        std::size_t read_index = 0;
        while (write_index < result.writes.size() ||
               read_index < result.reads.size()) {
            if (read_index >= result.reads.size() ||
                (write_index < result.writes.size() &&
                 result.writes[write_index].time <=
                     result.reads[read_index].time)) {
                result.all.push_back(&result.writes[write_index++]);
            } else {
                result.all.push_back(&result.reads[read_index++]);
            }
        }

        std::shared_ptr<AhbResult> stored(new AhbResult(std::move(result)));
        const std::uint64_t resident_bytes = estimate_ahb_result_bytes(*stored);
        if (!repository_->update_canonical_build_bytes(
                key, resident_bytes, last_cache_error_)) {
            if (cache_error != nullptr) *cache_error = last_cache_error_;
            return false;
        }
        if (!repository_->publish_canonical<AhbResult>(
                key, kAhbResultTypeTag,
                std::static_pointer_cast<const AhbResult>(stored),
                resident_bytes, last_cache_error_)) {
            if (cache_error != nullptr) *cache_error = last_cache_error_;
            return false;
        }
        return true;
    } catch (const std::bad_alloc&) {
        repository_->fail_canonical_bad_alloc(key, last_cache_error_);
        if (cache_error != nullptr) *cache_error = last_cache_error_;
        return false;
    }
}

std::size_t AhbAnalyzer::get_write_count(const std::string& name) const {
    const AhbResult* result = get_result(name);
    return result ? result->writes.size() : 0;
}

std::size_t AhbAnalyzer::get_read_count(const std::string& name) const {
    const AhbResult* result = get_result(name);
    return result ? result->reads.size() : 0;
}

std::size_t AhbAnalyzer::get_count(const std::string& name, int filter) const {
    const AhbResult* result = get_result(name);
    return result ? transaction_count(*result, filter) : 0;
}

std::size_t AhbAnalyzer::transaction_count(const AhbResult& result,
                                           int filter) {
    if (filter == 1) return result.writes.size();
    if (filter == 2) return result.reads.size();
    return result.all.size();
}

const AhbTransfer* AhbAnalyzer::transaction_at(const AhbResult& result,
                                               int filter,
                                               std::size_t index) {
    if (index >= transaction_count(result, filter)) return nullptr;
    if (filter == 1) return &result.writes[index];
    if (filter == 2) return &result.reads[index];
    return result.all[index];
}

bool AhbAnalyzer::cursor_begin(const std::string& name, int filter,
                               const AhbTransfer*& out) {
    std::uint64_t generation = 0;
    const AhbResult* result = get_result_internal(name, &generation);
    auto key = keys_.find(name);
    if (!result || key == keys_.end() || repository_ == nullptr ||
        transaction_count(*result, filter) == 0)
        return false;
    GenerationCursor cursor;
    cursor.cursor_id = cursor_id(name, filter);
    cursor.key = key->second;
    cursor.generation = generation;
    cursor.direction = filter == 1 ? "write" : filter == 2 ? "read" : "all";
    cursor.position = 0;
    repository_->put_cursor(cursor);
    out = transaction_at(*result, filter, 0);
    return out != nullptr;
}

bool AhbAnalyzer::cursor_next(const std::string& name, int filter,
                              const AhbTransfer*& out) {
    std::uint64_t generation = 0;
    const AhbResult* result = get_result_internal(name, &generation);
    auto key = keys_.find(name);
    if (!result || key == keys_.end() || repository_ == nullptr) return false;
    GenerationCursor cursor;
    if (!repository_->get_cursor(cursor_id(name, filter), cursor)) {
        cursor.cursor_id = cursor_id(name, filter);
        cursor.key = key->second;
        cursor.generation = generation;
        cursor.direction = filter == 1 ? "write" : filter == 2 ? "read" : "all";
        cursor.position = 0;
    } else if (cursor.generation != generation &&
               !repository_->resume_cursor(cursor.cursor_id, key->second,
                                           generation, cursor)) {
        return false;
    }
    if (cursor.position + 1 >= transaction_count(*result, filter)) return false;
    ++cursor.position;
    repository_->put_cursor(cursor);
    out = transaction_at(*result, filter, cursor.position);
    return out != nullptr;
}

bool AhbAnalyzer::cursor_prev(const std::string& name, int filter,
                              const AhbTransfer*& out) {
    std::uint64_t generation = 0;
    const AhbResult* result = get_result_internal(name, &generation);
    auto key = keys_.find(name);
    GenerationCursor cursor;
    if (!result || key == keys_.end() || repository_ == nullptr ||
        !repository_->get_cursor(cursor_id(name, filter), cursor))
        return false;
    if (cursor.generation != generation &&
        !repository_->resume_cursor(cursor.cursor_id, key->second, generation,
                                    cursor))
        return false;
    if (cursor.position == 0) return false;
    --cursor.position;
    repository_->put_cursor(cursor);
    out = transaction_at(*result, filter, cursor.position);
    return out != nullptr;
}

bool AhbAnalyzer::cursor_last(const std::string& name, int filter,
                              const AhbTransfer*& out) {
    std::uint64_t generation = 0;
    const AhbResult* result = get_result_internal(name, &generation);
    auto key = keys_.find(name);
    const std::size_t count = result ? transaction_count(*result, filter) : 0;
    if (!result || key == keys_.end() || repository_ == nullptr || count == 0)
        return false;
    GenerationCursor cursor;
    cursor.cursor_id = cursor_id(name, filter);
    cursor.key = key->second;
    cursor.generation = generation;
    cursor.direction = filter == 1 ? "write" : filter == 2 ? "read" : "all";
    cursor.position = count - 1;
    repository_->put_cursor(cursor);
    out = transaction_at(*result, filter, cursor.position);
    return out != nullptr;
}

bool AhbAnalyzer::cursor_state(const std::string& name, int filter,
                               std::size_t& one_based_index,
                               std::size_t& total_count) const {
    std::uint64_t generation = 0;
    const AhbResult* result = get_result_internal(name, &generation);
    auto key = keys_.find(name);
    if (!result || key == keys_.end() || repository_ == nullptr) return false;
    total_count = transaction_count(*result, filter);
    GenerationCursor cursor;
    if (!repository_->get_cursor(cursor_id(name, filter), cursor)) {
        one_based_index = total_count == 0 ? 0 : 1;
        return true;
    }
    if (cursor.generation != generation &&
        !repository_->resume_cursor(cursor.cursor_id, key->second, generation,
                                    cursor))
        return false;
    one_based_index = total_count == 0 ? 0 : cursor.position + 1;
    return true;
}

std::string AhbAnalyzer::cursor_id(const std::string& name, int filter) {
    return "ahb:" + name + ":" +
           (filter == 1 ? "write" : filter == 2 ? "read" : "all");
}

bool AhbAnalyzer::get_transactions_in_range(
    const std::string& name, npiFsdbTime begin, npiFsdbTime end,
    std::vector<AhbContextTransaction>& out, int max_results) const {
    out.clear();
    const AhbResult* result = get_result(name);
    if (!result) return false;

    auto it = std::lower_bound(
        result->all.begin(), result->all.end(), begin,
        [](const AhbTransfer* txn, npiFsdbTime t) { return txn->time < t; });
    for (; it != result->all.end() && (*it)->time <= end; ++it) {
        if (max_results >= 0 &&
            static_cast<int>(out.size()) >= max_results)
            break;
        AhbContextTransaction item;
        item.txn = *it;
        out.push_back(item);
    }
    return true;
}

}  // namespace xdebug_waveform
