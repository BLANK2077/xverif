#include "engine/engine_memory_guard.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>

namespace xdebug_design {

constexpr std::uint64_t EngineMemoryController::kDefaultVcCacheMaxBytes;
constexpr std::uint64_t EngineMemoryController::kDefaultHeapTrimThresholdBytes;

bool parse_rss_anon_bytes_from_status_text(const std::string& status_text,
                                           std::uint64_t& rss_anon_bytes) {
    std::istringstream iss(status_text);
    std::string line;
    static const char kPrefix[] = "RssAnon:";
    static constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1;
    while (std::getline(iss, line)) {
        if (line.size() < kPrefixLen ||
            line.compare(0, kPrefixLen, kPrefix) != 0) {
            continue;
        }
        const char* p = line.c_str() + kPrefixLen;
        while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (*p < '0' || *p > '9') return false;
        errno = 0;
        char* end = nullptr;
        const unsigned long long kb = std::strtoull(p, &end, 10);
        if (errno == ERANGE || end == p) return false;
        if (kb > std::numeric_limits<std::uint64_t>::max() / 1024ULL) {
            return false;
        }
        rss_anon_bytes = static_cast<std::uint64_t>(kb) * 1024ULL;
        return true;
    }
    return false;
}

bool read_process_rss_anon_bytes(std::uint64_t& rss_anon_bytes) {
    std::ifstream status("/proc/self/status");
    if (!status.is_open()) return false;
    std::string line;
    static const char kPrefix[] = "RssAnon:";
    static constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1;
    while (std::getline(status, line)) {
        if (line.size() >= kPrefixLen &&
            line.compare(0, kPrefixLen, kPrefix) == 0) {
            return parse_rss_anon_bytes_from_status_text(line, rss_anon_bytes);
        }
    }
    return false;
}

EngineMemoryController::EngineMemoryController(
    std::uint64_t vc_cache_max_bytes,
    std::uint64_t heap_trim_threshold_bytes)
    : vc_cache_max_bytes_(vc_cache_max_bytes),
      heap_trim_threshold_bytes_(heap_trim_threshold_bytes) {}

void EngineMemoryController::configure(std::uint64_t vc_cache_max_bytes,
                                       std::uint64_t heap_trim_threshold_bytes) {
    vc_cache_max_bytes_ = vc_cache_max_bytes;
    heap_trim_threshold_bytes_ = heap_trim_threshold_bytes;
}

void EngineMemoryController::reset_baseline(std::uint64_t rss_anon_bytes,
                                            std::uint64_t non_vc_resident_bytes) {
    baseline_adjusted_anon_bytes_ =
        saturating_sub(rss_anon_bytes, non_vc_resident_bytes);
    has_baseline_ = true;
}

EngineMemoryMaintenanceResult EngineMemoryController::maintain_after_action(
    bool can_unload_vc,
    std::uint64_t non_vc_resident_bytes,
    const std::function<bool(std::uint64_t&)>& read_anon,
    const std::function<void()>& trim_heap,
    const std::function<void()>& unload_vc) {
    EngineMemoryMaintenanceResult result;

    std::uint64_t anon = 0;
    const bool have_anon = read_anon && read_anon(anon);
    if (!have_anon) {
        if (can_unload_vc && vc_cache_max_bytes_ == 0ULL) {
            if (unload_vc) {
                unload_vc();
                result.unloaded_vc = true;
            }
            if (trim_heap) {
                trim_heap();
                result.trimmed_heap = true;
            }
        }
        result.baseline_adjusted_anon_bytes = baseline_adjusted_anon_bytes_;
        return result;
    }

    result.anon_before_bytes = anon;
    result.anon_after_bytes = anon;

    std::uint64_t adjusted = saturating_sub(anon, non_vc_resident_bytes);
    if (!has_baseline_) {
        baseline_adjusted_anon_bytes_ = adjusted;
        has_baseline_ = true;
    } else if (adjusted < baseline_adjusted_anon_bytes_) {
        baseline_adjusted_anon_bytes_ = adjusted;
    }

    // Budget == 0 means keep no NPI VC blocks resident across waveform actions.
    if (can_unload_vc && vc_cache_max_bytes_ == 0ULL) {
        if (unload_vc) {
            unload_vc();
            result.unloaded_vc = true;
        }
        if (trim_heap) {
            trim_heap();
            result.trimmed_heap = true;
        }
        std::uint64_t post_anon = anon;
        if (read_anon && read_anon(post_anon)) {
            result.anon_after_bytes = post_anon;
            baseline_adjusted_anon_bytes_ =
                saturating_sub(post_anon, non_vc_resident_bytes);
        }
        result.baseline_adjusted_anon_bytes = baseline_adjusted_anon_bytes_;
        return result;
    }

    std::uint64_t delta = saturating_sub(adjusted, baseline_adjusted_anon_bytes_);
    const std::uint64_t effective_trim_threshold =
        vc_cache_max_bytes_ > 0ULL
            ? std::min(heap_trim_threshold_bytes_, vc_cache_max_bytes_)
            : heap_trim_threshold_bytes_;

    // Trim freed glibc heap first so temporary C++ allocations or evicted
    // caches return to the OS without unnecessarily evicting warm NPI VC blocks.
    if (effective_trim_threshold > 0ULL && delta >= effective_trim_threshold &&
        trim_heap) {
        trim_heap();
        result.trimmed_heap = true;
        std::uint64_t post_trim_anon = anon;
        if (read_anon && read_anon(post_trim_anon)) {
            anon = post_trim_anon;
            result.anon_after_bytes = anon;
            adjusted = saturating_sub(anon, non_vc_resident_bytes);
            if (adjusted < baseline_adjusted_anon_bytes_) {
                baseline_adjusted_anon_bytes_ = adjusted;
            }
            delta = saturating_sub(adjusted, baseline_adjusted_anon_bytes_);
        }
    }

    if (can_unload_vc && vc_cache_max_bytes_ > 0ULL &&
        delta >= vc_cache_max_bytes_ && unload_vc) {
        unload_vc();
        result.unloaded_vc = true;
        if (trim_heap) {
            trim_heap();
            result.trimmed_heap = true;
        }
        std::uint64_t post_unload_anon = anon;
        if (read_anon && read_anon(post_unload_anon)) {
            result.anon_after_bytes = post_unload_anon;
            baseline_adjusted_anon_bytes_ =
                saturating_sub(post_unload_anon, non_vc_resident_bytes);
        }
    }

    result.baseline_adjusted_anon_bytes = baseline_adjusted_anon_bytes_;
    return result;
}

} // namespace xdebug_design
