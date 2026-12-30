#include "engine/engine_memory_guard.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <unistd.h>

namespace xdebug_design {
namespace {

bool parse_rss_anon_line(const char* line, std::size_t line_len,
                         std::uint64_t& rss_anon_bytes) {
    static const char kPrefix[] = "RssAnon:";
    static constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1;
    if (line_len < kPrefixLen ||
        std::memcmp(line, kPrefix, kPrefixLen) != 0) {
        return false;
    }
    std::size_t pos = kPrefixLen;
    while (pos < line_len && (line[pos] == ' ' || line[pos] == '\t')) {
        ++pos;
    }
    if (pos >= line_len || line[pos] < '0' || line[pos] > '9') {
        return false;
    }
    constexpr std::uint64_t kMaxKb =
        std::numeric_limits<std::uint64_t>::max() / 1024ULL;
    std::uint64_t kb = 0;
    while (pos < line_len && line[pos] >= '0' && line[pos] <= '9') {
        const std::uint64_t digit = static_cast<std::uint64_t>(line[pos] - '0');
        if (kb > (kMaxKb - digit) / 10ULL) {
            return false;
        }
        kb = kb * 10ULL + digit;
        ++pos;
    }
    const std::size_t unit_ws_start = pos;
    while (pos < line_len && (line[pos] == ' ' || line[pos] == '\t')) {
        ++pos;
    }
    if (pos == unit_ws_start || pos + 2 > line_len ||
        line[pos] != 'k' || line[pos + 1] != 'B') {
        return false;
    }
    pos += 2;
    while (pos < line_len &&
           (line[pos] == ' ' || line[pos] == '\t' || line[pos] == '\r')) {
        ++pos;
    }
    if (pos != line_len) {
        return false;
    }
    rss_anon_bytes = kb * 1024ULL;
    return true;
}

bool parse_rss_anon_buffer(const char* data, std::size_t len,
                           std::uint64_t& rss_anon_bytes) {
    static const char kPrefix[] = "RssAnon:";
    static constexpr std::size_t kPrefixLen = sizeof(kPrefix) - 1;
    std::size_t start = 0;
    while (start < len) {
        std::size_t end = start;
        while (end < len && data[end] != '\n') ++end;
        const std::size_t line_len = end - start;
        if (line_len >= kPrefixLen &&
            std::memcmp(data + start, kPrefix, kPrefixLen) == 0) {
            return parse_rss_anon_line(data + start, line_len, rss_anon_bytes);
        }
        start = end + 1;
    }
    return false;
}

} // namespace

constexpr std::uint64_t EngineMemoryController::kDefaultVcCacheMaxBytes;
constexpr std::uint64_t EngineMemoryController::kDefaultHeapTrimThresholdBytes;

bool parse_rss_anon_bytes_from_status_text(const std::string& status_text,
                                           std::uint64_t& rss_anon_bytes) {
    return parse_rss_anon_buffer(
        status_text.data(), status_text.size(), rss_anon_bytes);
}

bool read_rss_anon_bytes_from_fd(int fd, std::uint64_t& rss_anon_bytes) {
    // Zero-heap streaming line reader so arbitrarily long `/proc/self/status`
    // lines (e.g. `Groups:` with hundreds of supplementary EDA groups) never
    // truncate `RssAnon:` and OOM conditions cannot trigger std::bad_alloc.
    char chunk[1024];
    char line[128];
    std::size_t line_len = 0;
    bool line_overflow = false;
    while (true) {
        const ssize_t n = read(fd, chunk, sizeof(chunk));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) {
            if (!line_overflow && line_len > 0) {
                return parse_rss_anon_line(line, line_len, rss_anon_bytes);
            }
            return false;
        }
        for (ssize_t i = 0; i < n; ++i) {
            const char c = chunk[i];
            if (c == '\n') {
                if (!line_overflow && line_len > 0 &&
                    parse_rss_anon_line(line, line_len, rss_anon_bytes)) {
                    return true;
                }
                line_len = 0;
                line_overflow = false;
            } else if (!line_overflow) {
                if (line_len < sizeof(line)) {
                    line[line_len++] = c;
                } else {
                    line_overflow = true;
                }
            }
        }
    }
}

bool read_process_rss_anon_bytes(std::uint64_t& rss_anon_bytes) {
    const int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    const bool ok = read_rss_anon_bytes_from_fd(fd, rss_anon_bytes);
    close(fd);
    return ok;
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
    has_trim_watermark_ = false;
}

void EngineMemoryController::reset_baseline(std::uint64_t rss_anon_bytes,
                                            std::uint64_t non_vc_resident_bytes) {
    baseline_adjusted_anon_bytes_ =
        saturating_sub(rss_anon_bytes, non_vc_resident_bytes);
    has_baseline_ = true;
    has_trim_watermark_ = false;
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
            has_trim_watermark_ = false;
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
        has_trim_watermark_ = false;
    } else if (adjusted < baseline_adjusted_anon_bytes_) {
        baseline_adjusted_anon_bytes_ = adjusted;
        has_trim_watermark_ = false;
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
        has_trim_watermark_ = false;
        result.baseline_adjusted_anon_bytes = baseline_adjusted_anon_bytes_;
        return result;
    }

    std::uint64_t delta = saturating_sub(adjusted, baseline_adjusted_anon_bytes_);
    const std::uint64_t effective_trim_threshold =
        vc_cache_max_bytes_ > 0ULL
            ? std::min(heap_trim_threshold_bytes_, vc_cache_max_bytes_)
            : heap_trim_threshold_bytes_;

    if (effective_trim_threshold > 0ULL) {
        const std::uint64_t min_watermark =
            saturating_add(baseline_adjusted_anon_bytes_, effective_trim_threshold);
        if (!has_trim_watermark_) {
            next_trim_adjusted_anon_bytes_ = min_watermark;
            has_trim_watermark_ = true;
        } else {
            const std::uint64_t clamped_watermark =
                std::max(min_watermark,
                         saturating_add(adjusted, effective_trim_threshold));
            if (clamped_watermark < next_trim_adjusted_anon_bytes_) {
                next_trim_adjusted_anon_bytes_ = clamped_watermark;
            }
        }
    }

    // Trim freed glibc heap first so temporary C++ allocations or evicted
    // caches return to the OS without unnecessarily evicting warm NPI VC
    // blocks. Hysteresis advances next_trim_adjusted_anon_bytes_ after a trim
    // so persistent NPI VC residency below vc_cache_max_bytes_ does not trigger
    // redundant malloc_trim(0) scans on every subsequent request; reaching
    // vc_cache_max_bytes_ still always attempts one trim before unloading VC.
    const bool hit_trim_watermark =
        effective_trim_threshold > 0ULL &&
        adjusted >= next_trim_adjusted_anon_bytes_;
    const bool hit_vc_budget =
        can_unload_vc && vc_cache_max_bytes_ > 0ULL &&
        delta >= vc_cache_max_bytes_;
    if ((hit_trim_watermark || hit_vc_budget) && trim_heap) {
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
        if (effective_trim_threshold > 0ULL) {
            next_trim_adjusted_anon_bytes_ =
                saturating_add(adjusted, effective_trim_threshold);
            has_trim_watermark_ = true;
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
        has_trim_watermark_ = false;
    }

    result.baseline_adjusted_anon_bytes = baseline_adjusted_anon_bytes_;
    return result;
}

} // namespace xdebug_design
