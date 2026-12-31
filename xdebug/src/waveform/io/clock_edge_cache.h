#pragma once

#include "waveform/cache/analysis_repository.h"
#include "waveform/common/clock_sampling.h"
#include "npi_fsdb.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace xdebug_waveform {

// Materialized sorted strict clock-edge timestamps for one (FSDB, clock, edge).
// Stored outside AnalysisRepository canonical stores so protocol cache entry
// budgets and canonical entry count contracts remain completely isolated.
struct CachedClockEdges {
    std::vector<npiFsdbTime> times;
    // Populated only for ClockEdgeKind::Dual: 1 = Posedge, 0 = Negedge.
    std::vector<std::uint8_t> kinds;
    ClockEdgeKind edge = ClockEdgeKind::Posedge;
    npiFsdbTime file_min = 0;
    npiFsdbTime file_max = 0;

    std::size_t estimated_bytes() const {
        return times.capacity() * sizeof(npiFsdbTime) +
               kinds.capacity() * sizeof(std::uint8_t) + sizeof(*this);
    }

    ClockEdgeKind edge_kind_at(std::size_t index) const {
        if (edge != ClockEdgeKind::Dual || index >= kinds.size()) return edge;
        return kinds[index] ? ClockEdgeKind::Posedge : ClockEdgeKind::Negedge;
    }
};

// Pure helpers exposed for unit testing strict env override parsing and
// multi-bit clock value classification (must match L1 is_zero_value/is_one_value).
bool parse_clock_edge_cache_max_bytes_env(const char* raw, std::size_t& out);
int classify_clock_value_for_edge(const char* raw);

class ClockEdgeCache {
public:
    static constexpr std::size_t kDefaultMaxBytes = 64ULL * 1024ULL * 1024ULL;
    static constexpr std::size_t kHardMaxBytes =
        256ULL * 1024ULL * 1024ULL * 1024ULL;
    static constexpr std::size_t kMaxColdSkipEntries = 1024U;
    static constexpr std::size_t kMaxOversizedEntries = 256U;

    explicit ClockEdgeCache(std::size_t max_bytes = kDefaultMaxBytes);

    // Bind cache to an open FSDB handle and identity. Changing file or identity
    // invalidates all cached entries immediately.
    void configure(npiFsdbFileHandle file, const FsdbIdentity& identity);
    void clear();

    void set_max_bytes(std::size_t max_bytes);
    std::size_t max_bytes() const { return max_bytes_; }
    std::size_t resident_bytes() const { return resident_bytes_; }
    std::size_t entry_count() const { return entries_.size(); }

    // Return cached strict clock edges for (file, clock_path, edge).
    // Returns nullptr if caching is disabled (max_bytes == 0), if the clock
    // exceeds the cache byte budget (negative-cached to avoid repeated full
    // scans), or if building encounters an error (callers fall back to L1).
    std::shared_ptr<const CachedClockEdges> get_or_build(
        npiFsdbFileHandle file,
        npiFsdbSigHandle clock_handle,
        const std::string& clock_path,
        ClockEdgeKind edge);

    // Window-aware lookup: returns immediately on cache hit; on cold miss,
    // skips full-file edge build on the very first small-window or small-budget
    // probe so one-off tiny scans do not pay full-waveform cache build cost,
    // and promotes to a full-file build on the second query for the same clock.
    std::shared_ptr<const CachedClockEdges> get_or_build_for_window(
        npiFsdbFileHandle file,
        npiFsdbSigHandle clock_handle,
        const std::string& clock_path,
        ClockEdgeKind edge,
        npiFsdbTime begin,
        npiFsdbTime end,
        std::int64_t max_samples);

private:
    struct CacheKey {
        npiFsdbFileHandle file = nullptr;
        FsdbIdentity identity;
        std::string clock_path;
        int edge = 0;

        bool operator<(const CacheKey& o) const {
            if (file != o.file) return file < o.file;
            if (!(identity == o.identity)) return identity < o.identity;
            if (edge != o.edge) return edge < o.edge;
            return clock_path < o.clock_path;
        }
    };

    struct Entry;
    using EntryMap = std::map<CacheKey, Entry>;
    using LruList = std::list<EntryMap::iterator>;

    struct Entry {
        std::shared_ptr<const CachedClockEdges> value;
        std::size_t bytes = 0;
        LruList::iterator lru_it;
    };

    bool evict_until_fits(std::size_t incoming_bytes, std::size_t limit);
    std::size_t effective_max_bytes() const;
    static std::size_t entry_metadata_bytes(const CacheKey& key);
    void record_oversized(const CacheKey& key, std::size_t limit);
    bool is_known_oversized(const CacheKey& key, std::size_t limit) const;
    std::shared_ptr<const CachedClockEdges> build_and_insert(
        const CacheKey& key,
        npiFsdbFileHandle file,
        npiFsdbSigHandle clock_handle,
        ClockEdgeKind edge,
        std::size_t limit,
        npiFsdbTime file_min,
        npiFsdbTime file_max);

    npiFsdbFileHandle configured_file_ = nullptr;
    FsdbIdentity configured_identity_;
    bool has_configured_identity_ = false;
    std::size_t max_bytes_ = kDefaultMaxBytes;
    bool max_bytes_explicitly_set_ = false;
    std::size_t resident_bytes_ = 0;
    LruList lru_;
    EntryMap entries_;
    std::map<CacheKey, std::size_t> cold_skips_;
    std::map<CacheKey, std::size_t> oversized_limits_;
};

// Session-scoped global clock edge cache owned by the unified engine process.
ClockEdgeCache& global_clock_edge_cache();

} // namespace xdebug_waveform
