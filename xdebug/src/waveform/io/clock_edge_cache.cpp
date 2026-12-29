#include "clock_edge_cache.h"

#include "core/session/request_deadline.h"
#include "waveform/io/edge_index.h"
#include "waveform/io/fsdb_scan_utils.h"

#include "npi_L1.h"

#include <cstdlib>
#include <utility>

namespace xdebug_waveform {

namespace {

bool env_max_bytes_override(std::size_t& out) {
    const char* raw = std::getenv("XDEBUG_CLOCK_EDGE_CACHE_MAX_BYTES");
    if (!raw || raw[0] == '\0') return false;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(raw, &end, 10);
    if (end == raw || *end != '\0') return false;
    out = static_cast<std::size_t>(parsed);
    return true;
}

WaveEdge to_wave_edge(ClockEdgeKind kind) {
    if (kind == ClockEdgeKind::Posedge) return WaveEdge::Posedge;
    if (kind == ClockEdgeKind::Dual) return WaveEdge::Dual;
    return WaveEdge::Negedge;
}

bool fast_is_zero_bit(const char* s) {
    if (!s) return false;
    bool saw_zero = false;
    for (const char* p = s; *p; ++p) {
        const char c = *p;
        if (c == 'x' || c == 'X' || c == 'z' || c == 'Z' || c == '1') return false;
        if (c == '0') saw_zero = true;
    }
    return saw_zero;
}

bool fast_is_one_bit(const char* s) {
    if (!s) return false;
    bool saw_one = false;
    for (const char* p = s; *p; ++p) {
        const char c = *p;
        if (c == 'x' || c == 'X' || c == 'z' || c == 'Z') return false;
        if (c == '1') saw_one = true;
    }
    return saw_one;
}

} // namespace

ClockEdgeCache::ClockEdgeCache(std::size_t max_bytes) : max_bytes_(max_bytes) {}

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
    resident_bytes_ = 0;
}

void ClockEdgeCache::set_max_bytes(std::size_t max_bytes) {
    max_bytes_ = max_bytes;
    if (max_bytes_ == 0) {
        clear();
    } else {
        evict_until_fits(0);
    }
}

std::size_t ClockEdgeCache::effective_max_bytes() const {
    std::size_t override_bytes = 0;
    if (env_max_bytes_override(override_bytes)) {
        return override_bytes;
    }
    return max_bytes_;
}

void ClockEdgeCache::evict_until_fits(std::size_t incoming_bytes) {
    const std::size_t limit = effective_max_bytes();
    while (!lru_.empty() && resident_bytes_ + incoming_bytes > limit) {
        const CacheKey oldest = lru_.back();
        lru_.pop_back();
        auto it = entries_.find(oldest);
        if (it != entries_.end()) {
            if (resident_bytes_ >= it->second.bytes) {
                resident_bytes_ -= it->second.bytes;
            } else {
                resident_bytes_ = 0;
            }
            entries_.erase(it);
        }
    }
}

std::shared_ptr<const CachedClockEdges> ClockEdgeCache::get_or_build(
    npiFsdbFileHandle file,
    npiFsdbSigHandle clock_handle,
    const std::string& clock_path,
    ClockEdgeKind edge) {
    if (!file || !clock_handle || clock_path.empty()) return nullptr;
    const std::size_t limit = effective_max_bytes();
    if (limit == 0) return nullptr;

    // If the file handle changed outside configure(), invalidate stale entries.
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
        lru_.splice(lru_.begin(), lru_, found->second.lru_it);
        return found->second.value;
    }

    npiFsdbTime file_min = 0;
    npiFsdbTime file_max = 0;
    if (!npi_fsdb_min_time(file, &file_min) || !npi_fsdb_max_time(file, &file_max)) {
        return nullptr;
    }
    if (file_max < file_min) file_max = file_min;

    VctHandle vct(clock_handle);
    if (!vct.get()) return nullptr;

    std::shared_ptr<CachedClockEdges> built(new CachedClockEdges());
    built->edge = edge;
    built->file_min = file_min;
    built->file_max = file_max;

    const std::size_t elem_bytes =
        sizeof(npiFsdbTime) +
        (edge == ClockEdgeKind::Dual ? sizeof(std::uint8_t) : 0);
    const std::size_t max_edges =
        limit > sizeof(CachedClockEdges)
            ? (limit - sizeof(CachedClockEdges)) / elem_bytes
            : 0;
    if (max_edges == 0) return nullptr;

    const WaveEdge requested = to_wave_edge(edge);
    npiFsdbValue val;
    val.format = npiFsdbBinStrVal;

    // Initialize previous clock state from file_min (matches ClockSampleScanner
    // strict semantics: an initial '1' at file_min is never treated as a 0->1
    // edge; edges start from actual transitions strictly after the first node).
    bool prev_zero = false;
    bool prev_one = false;
    bool has_prev = false;
    npiFsdbTime prev_time = 0;

    if (npi_fsdb_goto_time(vct.get(), file_min)) {
        if (npi_fsdb_vct_time(vct.get(), &prev_time) &&
            npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
            prev_zero = fast_is_zero_bit(val.value.str);
            prev_one = fast_is_one_bit(val.value.str);
            has_prev = true;
        }
    } else if (npi_fsdb_goto_first(vct.get())) {
        if (npi_fsdb_vct_time(vct.get(), &prev_time) &&
            npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
            prev_zero = fast_is_zero_bit(val.value.str);
            prev_one = fast_is_one_bit(val.value.str);
            has_prev = true;
        }
    }

    if (has_prev) {
        std::size_t steps = 0;
        while (npi_fsdb_goto_next(vct.get())) {
            if ((++steps & 16383U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            npiFsdbTime ct = 0;
            if (!npi_fsdb_vct_time(vct.get(), &ct)) break;
            if (!npi_fsdb_vct_value(vct.get(), &val) || !val.value.str) continue;
            const bool cur_zero = fast_is_zero_bit(val.value.str);
            const bool cur_one = fast_is_one_bit(val.value.str);

            bool matched = false;
            bool is_pos = false;
            if ((requested == WaveEdge::Posedge || requested == WaveEdge::Dual) &&
                prev_zero && cur_one) {
                matched = true;
                is_pos = true;
            } else if ((requested == WaveEdge::Negedge || requested == WaveEdge::Dual) &&
                       prev_one && cur_zero) {
                matched = true;
                is_pos = false;
            }

            if (matched) {
                if (built->times.size() >= max_edges) {
                    // Exceeds cache budget: abandon caching and let caller fall back to L1.
                    return nullptr;
                }
                built->times.push_back(ct);
                if (edge == ClockEdgeKind::Dual) {
                    built->kinds.push_back(is_pos ? 1U : 0U);
                }
            }

            prev_zero = cur_zero;
            prev_one = cur_one;
        }
    }

    built->times.shrink_to_fit();
    built->kinds.shrink_to_fit();
    const std::size_t bytes = built->estimated_bytes();
    if (bytes > limit) return nullptr;

    evict_until_fits(bytes);
    lru_.push_front(key);
    Entry entry;
    entry.value = built;
    entry.bytes = bytes;
    entry.lru_it = lru_.begin();
    entries_[key] = entry;
    cold_skips_.erase(key);
    resident_bytes_ += bytes;
    return built;
}

std::shared_ptr<const CachedClockEdges> ClockEdgeCache::get_or_build_for_window(
    npiFsdbFileHandle file,
    npiFsdbSigHandle clock_handle,
    const std::string& clock_path,
    ClockEdgeKind edge,
    npiFsdbTime begin,
    npiFsdbTime end,
    int max_samples) {
    if (!file || !clock_handle || clock_path.empty()) return nullptr;
    if (effective_max_bytes() == 0) return nullptr;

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
        lru_.splice(lru_.begin(), lru_, found->second.lru_it);
        return found->second.value;
    }

    npiFsdbTime file_min = 0;
    npiFsdbTime file_max = 0;
    bool small_window = false;
    if (npi_fsdb_min_time(file, &file_min) && npi_fsdb_max_time(file, &file_max) &&
        file_max > file_min && end >= begin) {
        const npiFsdbTime total_span = file_max - file_min;
        const npiFsdbTime req_span = end - begin;
        if (req_span < total_span / 8ULL) {
            small_window = true;
        }
    }
    const bool tiny_budget = (max_samples >= 0 && max_samples <= 5000);
    if (small_window || tiny_budget) {
        std::size_t& skips = cold_skips_[key];
        if (skips == 0) {
            skips = 1;
            return nullptr;
        }
    }

    return get_or_build(file, clock_handle, clock_path, edge);
}

ClockEdgeCache& global_clock_edge_cache() {
    static ClockEdgeCache instance;
    return instance;
}

} // namespace xdebug_waveform
