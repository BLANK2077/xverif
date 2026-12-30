#include "clock_edge_cache.h"

#include "core/session/request_deadline.h"
#include "waveform/io/edge_index.h"
#include "waveform/io/fsdb_scan_utils.h"

#include "npi_L1.h"

#include <cerrno>
#include <cstdlib>
#include <limits>
#include <utility>

namespace xdebug_waveform {

namespace {

WaveEdge to_wave_edge(ClockEdgeKind kind) {
    if (kind == ClockEdgeKind::Posedge) return WaveEdge::Posedge;
    if (kind == ClockEdgeKind::Dual) return WaveEdge::Dual;
    return WaveEdge::Negedge;
}

// Single-pass clock value classifier matching L1 edge_index semantics
// (is_zero_value / is_one_value):
//   - any 'x'/'X'/'z'/'Z' -> -1 (unknown)
//   - no X/Z and at least one '1' -> 1 (non-zero, including multi-bit e.g. "0001")
//   - no X/Z, no '1', and at least one '0' -> 0 (all zeros)
//   - otherwise (empty / null / no binary digits) -> -1
inline int fast_classify_clock_bit(const char* s) {
    if (!s) return -1;
    bool saw_zero = false;
    bool saw_one = false;
    for (const char* p = s; *p; ++p) {
        const char c = *p;
        if (c == 'x' || c == 'X' || c == 'z' || c == 'Z') return -1;
        if (c == '1') {
            saw_one = true;
        } else if (c == '0') {
            saw_zero = true;
        }
    }
    if (saw_one) return 1;
    return saw_zero ? 0 : -1;
}

} // namespace

// Out-of-line C++11 definitions for ODR-use safety.
constexpr std::size_t ClockEdgeCache::kDefaultMaxBytes;
constexpr std::size_t ClockEdgeCache::kHardMaxBytes;
constexpr std::size_t ClockEdgeCache::kMaxColdSkipEntries;
constexpr std::size_t ClockEdgeCache::kMaxOversizedEntries;

int classify_clock_value_for_edge(const char* raw) {
    return fast_classify_clock_bit(raw);
}

bool parse_clock_edge_cache_max_bytes_env(const char* raw, std::size_t& out) {
    if (!raw) return false;
    const char* p = raw;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    // Require first non-whitespace byte to be an ASCII digit so negative or
    // signed inputs like "-1", " -1", "+64" can never wrap via strtoull.
    if (*p < '0' || *p > '9') return false;
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(p, &end, 10);
    if (errno == ERANGE || end == p) return false;
    while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') ++end;
    if (*end != '\0') return false;
    if (parsed > static_cast<unsigned long long>(ClockEdgeCache::kHardMaxBytes)) {
        return false;
    }
    out = static_cast<std::size_t>(parsed);
    return true;
}

ClockEdgeCache::ClockEdgeCache(std::size_t max_bytes)
    : max_bytes_(max_bytes > kHardMaxBytes ? kHardMaxBytes : max_bytes) {}

void ClockEdgeCache::configure(npiFsdbFileHandle file,
                               const FsdbIdentity& identity) {
    if (configured_file_ != file || !has_configured_identity_ ||
        !(configured_identity_ == identity)) {
        clear();
    }
    configured_file_ = file;
    configured_identity_ = identity;
    has_configured_identity_ = (file != nullptr);
}

void ClockEdgeCache::clear() {
    entries_.clear();
    lru_.clear();
    cold_skips_.clear();
    oversized_limits_.clear();
    resident_bytes_ = 0;
}

void ClockEdgeCache::set_max_bytes(std::size_t max_bytes) {
    const std::size_t clamped =
        max_bytes > kHardMaxBytes ? kHardMaxBytes : max_bytes;
    if (clamped > max_bytes_) {
        oversized_limits_.clear();
    }
    max_bytes_ = clamped;
    if (max_bytes_ == 0) {
        clear();
    } else {
        evict_until_fits(0, effective_max_bytes());
    }
}

std::size_t ClockEdgeCache::effective_max_bytes() const {
    std::size_t override_bytes = 0;
    if (parse_clock_edge_cache_max_bytes_env(
            std::getenv("XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES"), override_bytes)) {
        return override_bytes;
    }
    return max_bytes_;
}

std::size_t ClockEdgeCache::entry_metadata_bytes(const CacheKey& key) {
    // Approximate map node + list node + CacheKey + shared_ptr control block.
    return sizeof(CacheKey) + key.clock_path.capacity() + sizeof(Entry) + 128U;
}

bool ClockEdgeCache::evict_until_fits(std::size_t incoming_bytes,
                                      std::size_t limit) {
    if (incoming_bytes > limit) return false;
    const std::size_t target_resident = limit - incoming_bytes;
    while (!lru_.empty() && resident_bytes_ > target_resident) {
        EntryMap::iterator oldest = lru_.back();
        lru_.pop_back();
        if (resident_bytes_ >= oldest->second.bytes) {
            resident_bytes_ -= oldest->second.bytes;
        } else {
            resident_bytes_ = 0;
        }
        entries_.erase(oldest);
    }
    return resident_bytes_ <= target_resident;
}

void ClockEdgeCache::record_oversized(const CacheKey& key, std::size_t limit) {
    auto it = oversized_limits_.find(key);
    if (it != oversized_limits_.end()) {
        if (limit > it->second) it->second = limit;
        return;
    }
    if (oversized_limits_.size() >= kMaxOversizedEntries) {
        oversized_limits_.clear();
    }
    oversized_limits_[key] = limit;
}

bool ClockEdgeCache::is_known_oversized(const CacheKey& key,
                                        std::size_t limit) const {
    auto it = oversized_limits_.find(key);
    return it != oversized_limits_.end() && limit <= it->second;
}

std::shared_ptr<const CachedClockEdges> ClockEdgeCache::build_and_insert(
    const CacheKey& key,
    npiFsdbFileHandle file,
    npiFsdbSigHandle clock_handle,
    ClockEdgeKind edge,
    std::size_t limit,
    npiFsdbTime file_min,
    npiFsdbTime file_max) {
    if (is_known_oversized(key, limit)) {
        return nullptr;
    }
    if (file_max < file_min) file_max = file_min;

    const std::size_t meta_bytes = entry_metadata_bytes(key) + sizeof(CachedClockEdges);
    if (limit <= meta_bytes) {
        record_oversized(key, limit);
        return nullptr;
    }

    const std::size_t elem_bytes =
        sizeof(npiFsdbTime) +
        (edge == ClockEdgeKind::Dual ? sizeof(std::uint8_t) : 0);
    const std::size_t max_edges = (limit - meta_bytes) / elem_bytes;
    if (max_edges == 0) {
        record_oversized(key, limit);
        return nullptr;
    }

    VctHandle vct(clock_handle);
    if (!vct.get()) return nullptr;

    std::shared_ptr<CachedClockEdges> built(new CachedClockEdges());
    built->edge = edge;
    built->file_min = file_min;
    built->file_max = file_max;

    const WaveEdge requested = to_wave_edge(edge);
    npiFsdbValue val;
    val.format = npiFsdbBinStrVal;

    // Initialize previous clock state from file_min, coalescing all delta VCs
    // at the initial timestamp (matches SignalValueReader::scan_changes strict
    // semantics: edges are only detected between distinct timestamps after the
    // initial timestamp's settled value).
    int prev_state = -1;
    bool has_prev = false;
    npiFsdbTime prev_time = 0;

    if (npi_fsdb_goto_time(vct.get(), file_min)) {
        if (npi_fsdb_vct_time(vct.get(), &prev_time) &&
            npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
            prev_state = fast_classify_clock_bit(val.value.str);
            has_prev = true;
        }
    } else if (npi_fsdb_goto_first(vct.get())) {
        if (npi_fsdb_vct_time(vct.get(), &prev_time) &&
            npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
            prev_state = fast_classify_clock_bit(val.value.str);
            has_prev = true;
        }
    }

    if (has_prev) {
        bool have_group = false;
        npiFsdbTime group_time = 0;
        int group_state = -1;
        bool budget_exceeded = false;

        auto commit_group = [&]() -> bool {
            bool matched = false;
            bool is_pos = false;
            if ((requested == WaveEdge::Posedge || requested == WaveEdge::Dual) &&
                prev_state == 0 && group_state == 1) {
                matched = true;
                is_pos = true;
            } else if ((requested == WaveEdge::Negedge || requested == WaveEdge::Dual) &&
                       prev_state == 1 && group_state == 0) {
                matched = true;
                is_pos = false;
            }
            if (matched) {
                if (built->times.size() >= max_edges) {
                    budget_exceeded = true;
                    return false;
                }
                built->times.push_back(group_time);
                if (edge == ClockEdgeKind::Dual) {
                    built->kinds.push_back(is_pos ? 1U : 0U);
                }
            }
            prev_state = group_state;
            return true;
        };

        std::size_t steps = 0;
        while (npi_fsdb_goto_next(vct.get())) {
            if ((++steps & 16383U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            npiFsdbTime ct = 0;
            if (!npi_fsdb_vct_time(vct.get(), &ct)) break;
            if (!npi_fsdb_vct_value(vct.get(), &val) || !val.value.str) continue;
            const int cur_state = fast_classify_clock_bit(val.value.str);

            // Coalesce any delta transitions sharing the initial timestamp.
            if (!have_group && ct <= prev_time) {
                prev_state = cur_state;
                continue;
            }
            if (!have_group) {
                have_group = true;
                group_time = ct;
                group_state = cur_state;
            } else if (ct == group_time) {
                group_state = cur_state;
            } else {
                if (!commit_group()) break;
                group_time = ct;
                group_state = cur_state;
            }
        }
        if (!budget_exceeded && have_group) {
            commit_group();
        }
        if (budget_exceeded) {
            record_oversized(key, limit);
            return nullptr;
        }
    }

    // Only shrink if slack exceeds 25% to avoid unnecessary full-vector memcpy.
    if (built->times.capacity() > built->times.size() + built->times.size() / 4U) {
        built->times.shrink_to_fit();
    }
    if (built->kinds.capacity() > built->kinds.size() + built->kinds.size() / 4U) {
        built->kinds.shrink_to_fit();
    }
    const std::size_t bytes = built->estimated_bytes() + entry_metadata_bytes(key);
    if (bytes > limit) {
        // Retry once after tightening exact capacity if slack pushed over limit.
        built->times.shrink_to_fit();
        built->kinds.shrink_to_fit();
        const std::size_t tight_bytes =
            built->estimated_bytes() + entry_metadata_bytes(key);
        if (tight_bytes > limit) {
            record_oversized(key, limit);
            return nullptr;
        }
    }
    const std::size_t final_bytes =
        built->estimated_bytes() + entry_metadata_bytes(key);
    if (!evict_until_fits(final_bytes, limit)) {
        record_oversized(key, limit);
        return nullptr;
    }

    Entry entry;
    entry.value = built;
    entry.bytes = final_bytes;
    auto inserted = entries_.insert(std::make_pair(key, entry));
    lru_.push_front(inserted.first);
    inserted.first->second.lru_it = lru_.begin();
    cold_skips_.erase(key);
    oversized_limits_.erase(key);
    resident_bytes_ += final_bytes;
    return built;
}

std::shared_ptr<const CachedClockEdges> ClockEdgeCache::get_or_build(
    npiFsdbFileHandle file,
    npiFsdbSigHandle clock_handle,
    const std::string& clock_path,
    ClockEdgeKind edge) {
    if (!file || !clock_handle || clock_path.empty()) return nullptr;
    const std::size_t limit = effective_max_bytes();
    if (limit == 0) {
        if (!entries_.empty() || !cold_skips_.empty() || !oversized_limits_.empty()) {
            clear();
        }
        return nullptr;
    }

    if (configured_file_ != nullptr && configured_file_ != file) {
        clear();
        configured_file_ = file;
        has_configured_identity_ = false;
    }

    CacheKey key;
    key.file = file;
    key.identity = has_configured_identity_ ? configured_identity_ : FsdbIdentity();
    key.clock_path = clock_path;
    key.edge = static_cast<int>(edge);

    auto found = entries_.find(key);
    if (found != entries_.end()) {
        std::shared_ptr<const CachedClockEdges> hit = found->second.value;
        lru_.splice(lru_.begin(), lru_, found->second.lru_it);
        if (resident_bytes_ > limit) {
            evict_until_fits(0, limit);
        }
        return hit;
    }
    if (resident_bytes_ > limit) {
        evict_until_fits(0, limit);
    }
    if (is_known_oversized(key, limit)) {
        return nullptr;
    }

    npiFsdbTime file_min = 0;
    npiFsdbTime file_max = 0;
    if (!npi_fsdb_min_time(file, &file_min) || !npi_fsdb_max_time(file, &file_max)) {
        return nullptr;
    }
    return build_and_insert(key, file, clock_handle, edge, limit, file_min, file_max);
}

std::shared_ptr<const CachedClockEdges> ClockEdgeCache::get_or_build_for_window(
    npiFsdbFileHandle file,
    npiFsdbSigHandle clock_handle,
    const std::string& clock_path,
    ClockEdgeKind edge,
    npiFsdbTime begin,
    npiFsdbTime end,
    std::int64_t max_samples) {
    if (!file || !clock_handle || clock_path.empty()) return nullptr;
    const std::size_t limit = effective_max_bytes();
    if (limit == 0) {
        if (!entries_.empty() || !cold_skips_.empty() || !oversized_limits_.empty()) {
            clear();
        }
        return nullptr;
    }

    if (configured_file_ != nullptr && configured_file_ != file) {
        clear();
        configured_file_ = file;
        has_configured_identity_ = false;
    }

    CacheKey key;
    key.file = file;
    key.identity = has_configured_identity_ ? configured_identity_ : FsdbIdentity();
    key.clock_path = clock_path;
    key.edge = static_cast<int>(edge);

    auto found = entries_.find(key);
    if (found != entries_.end()) {
        std::shared_ptr<const CachedClockEdges> hit = found->second.value;
        lru_.splice(lru_.begin(), lru_, found->second.lru_it);
        if (resident_bytes_ > limit) {
            evict_until_fits(0, limit);
        }
        return hit;
    }
    if (resident_bytes_ > limit) {
        evict_until_fits(0, limit);
    }
    if (is_known_oversized(key, limit)) {
        return nullptr;
    }

    npiFsdbTime file_min = 0;
    npiFsdbTime file_max = 0;
    if (!npi_fsdb_min_time(file, &file_min) || !npi_fsdb_max_time(file, &file_max)) {
        return nullptr;
    }
    bool small_window = false;
    if (file_max > file_min && end >= begin) {
        const npiFsdbTime total_span = file_max - file_min;
        const npiFsdbTime req_span = end - begin;
        if (req_span < total_span / 8ULL) {
            small_window = true;
        }
    }
    const bool tiny_budget = (max_samples >= 0 && max_samples <= 5000);
    if (small_window || tiny_budget) {
        auto it = cold_skips_.find(key);
        if (it == cold_skips_.end()) {
            if (cold_skips_.size() >= kMaxColdSkipEntries) {
                cold_skips_.clear();
            }
            cold_skips_[key] = 1U;
            return nullptr;
        }
    }

    return build_and_insert(key, file, clock_handle, edge, limit, file_min, file_max);
}

ClockEdgeCache& global_clock_edge_cache() {
    static ClockEdgeCache instance;
    return instance;
}

} // namespace xdebug_waveform
