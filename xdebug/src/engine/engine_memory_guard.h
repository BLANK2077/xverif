#pragma once

#include <cstdint>
#include <functional>
#include <limits>
#include <string>

namespace xdebug_design {

struct EngineMemoryMaintenanceResult {
    bool trimmed_heap = false;
    bool unloaded_vc = false;
    std::uint64_t anon_before_bytes = 0;
    std::uint64_t anon_after_bytes = 0;
    std::uint64_t baseline_adjusted_anon_bytes = 0;
};

// Parse `RssAnon:` (in kB) from Linux `/proc/self/status` text into bytes.
bool parse_rss_anon_bytes_from_status_text(const std::string& status_text,
                                           std::uint64_t& rss_anon_bytes);

// Stream-read `RssAnon:` from an open file descriptor without heap allocation.
bool read_rss_anon_bytes_from_fd(int fd, std::uint64_t& rss_anon_bytes);

// Read current process `RssAnon` in bytes from `/proc/self/status`.
bool read_process_rss_anon_bytes(std::uint64_t& rss_anon_bytes);

// Tracks process anonymous RSS growth above the post-open/post-unload baseline,
// subtracting known resident C++ cache bytes (AnalysisRepository +
// ClockEdgeCache), and triggers glibc heap trimming and/or NPI VC unloading
// (`npi_fsdb_unload_vc`) when growth crosses configured watermarks.
class EngineMemoryController {
public:
    static constexpr std::uint64_t kDefaultVcCacheMaxBytes =
        64ULL * 1024ULL * 1024ULL;
    static constexpr std::uint64_t kDefaultHeapTrimThresholdBytes =
        16ULL * 1024ULL * 1024ULL;

    explicit EngineMemoryController(
        std::uint64_t vc_cache_max_bytes = kDefaultVcCacheMaxBytes,
        std::uint64_t heap_trim_threshold_bytes = kDefaultHeapTrimThresholdBytes);

    void configure(std::uint64_t vc_cache_max_bytes,
                   std::uint64_t heap_trim_threshold_bytes = kDefaultHeapTrimThresholdBytes);

    void reset_baseline(std::uint64_t rss_anon_bytes,
                        std::uint64_t non_vc_resident_bytes);

    EngineMemoryMaintenanceResult maintain_after_action(
        bool can_unload_vc,
        std::uint64_t non_vc_resident_bytes,
        const std::function<bool(std::uint64_t&)>& read_anon,
        const std::function<void()>& trim_heap,
        const std::function<void()>& unload_vc);

    std::uint64_t vc_cache_max_bytes() const { return vc_cache_max_bytes_; }
    std::uint64_t heap_trim_threshold_bytes() const { return heap_trim_threshold_bytes_; }
    std::uint64_t baseline_adjusted_anon_bytes() const {
        return baseline_adjusted_anon_bytes_;
    }
    bool has_baseline() const { return has_baseline_; }

private:
    static std::uint64_t saturating_sub(std::uint64_t a, std::uint64_t b) {
        return a > b ? (a - b) : 0ULL;
    }
    static std::uint64_t saturating_add(std::uint64_t a, std::uint64_t b) {
        const std::uint64_t kMax = std::numeric_limits<std::uint64_t>::max();
        return (kMax - a < b) ? kMax : (a + b);
    }

    std::uint64_t vc_cache_max_bytes_ = kDefaultVcCacheMaxBytes;
    std::uint64_t heap_trim_threshold_bytes_ = kDefaultHeapTrimThresholdBytes;
    std::uint64_t baseline_adjusted_anon_bytes_ = 0;
    std::uint64_t next_trim_adjusted_anon_bytes_ = 0;
    bool has_baseline_ = false;
    bool has_trim_watermark_ = false;
};

} // namespace xdebug_design
