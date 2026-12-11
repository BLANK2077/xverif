#pragma once

#include "ahb_config.h"
#include "ahb_phase_decoder.h"
#include "../cache/analysis_repository.h"
#include "npi_fsdb.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace xdebug_waveform {

struct AhbContextTransaction {
    const AhbTransfer* txn = nullptr;
};

struct AhbDiagnostics {
    std::size_t sample_count = 0;
    std::size_t full_scan_count = 0;
    bool analysis_complete = true;
    // Pending address phases discarded by reset. Published so callers can tell
    // a reset-truncated burst from a clean scan.
    std::size_t dropped_pending = 0;
    npiFsdbTime scan_begin = 0;
    npiFsdbTime scan_end = 0;
};

struct AhbResult {
    std::vector<const AhbTransfer*> all;
    std::vector<AhbTransfer> writes;
    std::vector<AhbTransfer> reads;
    AhbDiagnostics diagnostics;
};

// Canonical AHB analysis with engine-owned caching.
//
// One full FSDB clock scan produces an AhbResult shared by query, statistics,
// cursor, export and transfer_window. An AHB interface has no lazy address
// index: every AHB handler scans the canonical result instead of doing
// per-address lookups, so publishing an index would only cost memory.
class AhbAnalyzer {
public:
    void configure_repository(AnalysisRepository* repository,
                              const std::string& session_id,
                              const FsdbIdentity& fsdb_identity);
    bool analyze(const std::string& name, npiFsdbFileHandle file,
                 const AhbConfig& config,
                 AnalysisCacheError* cache_error = nullptr);
    const AhbResult* get_result(const std::string& name) const;
    const AnalysisCacheError& last_cache_error() const {
        return last_cache_error_;
    }

    // filter: 0 = all, 1 = writes only, 2 = reads only.
    std::size_t get_write_count(const std::string& name) const;
    std::size_t get_read_count(const std::string& name) const;
    std::size_t get_count(const std::string& name, int filter) const;

    bool cursor_begin(const std::string& name, int filter,
                      const AhbTransfer*& out);
    bool cursor_next(const std::string& name, int filter,
                     const AhbTransfer*& out);
    bool cursor_prev(const std::string& name, int filter,
                     const AhbTransfer*& out);
    bool cursor_last(const std::string& name, int filter,
                     const AhbTransfer*& out);
    bool cursor_state(const std::string& name, int filter,
                      std::size_t& one_based_index,
                      std::size_t& total_count) const;

    bool get_transactions_in_range(
        const std::string& name, npiFsdbTime begin, npiFsdbTime end,
        std::vector<AhbContextTransaction>& out,
        int max_results = -1) const;

private:
    AnalysisCacheKey cache_key(const AhbConfig& config) const;
    const AhbResult* get_result_internal(const std::string& name,
                                         std::uint64_t* generation = nullptr) const;
    static std::string cursor_id(const std::string& name, int filter);
    static std::size_t transaction_count(const AhbResult& result, int filter);
    static const AhbTransfer* transaction_at(const AhbResult& result,
                                             int filter, std::size_t index);

    AnalysisRepository* repository_ = nullptr;
    std::string session_id_;
    FsdbIdentity fsdb_identity_;
    std::map<std::string, AnalysisCacheKey> keys_;
    mutable AnalysisCacheError last_cache_error_;
};

}  // namespace xdebug_waveform
