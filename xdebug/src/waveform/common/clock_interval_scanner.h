#pragma once

#include "waveform/common/clock_sampling.h"
#include "waveform/io/clock_edge_cache.h"
#include "npi_fsdb.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace xdebug_waveform {

// Pure interval-to-edge slicer exposed for deterministic unit testing and
// shared by ClockIntervalScanner.
// Given a sorted edge slice [win_lo, win_hi), current edge cursor in
// [win_lo, win_hi], and the next non-clock signal change time `change_time`:
// - sample_before_edge == true  -> edges <= change_time (upper_bound)
// - sample_before_edge == false -> edges <  change_time (lower_bound)
std::size_t clock_interval_slice_end(const std::vector<npiFsdbTime>& edges,
                                     std::size_t cursor,
                                     std::size_t win_hi,
                                     npiFsdbTime change_time,
                                     bool sample_before_edge);

struct ClockIntervalBatch {
    const CachedClockEdges* edges = nullptr;
    std::size_t seg_lo = 0;
    std::size_t seg_hi = 0;
    const std::vector<std::string>* values = nullptr;
};

// Callback invoked once per constant-value interval that contains at least one
// target clock edge within [begin, end].
// - `consumed`: output parameter; callback sets how many edges in [seg_lo, seg_hi)
//   it processed (typically seg_hi - seg_lo, or fewer on early stop).
// - returns `true` to keep scanning, `false` to stop early (not treated as
//   max_samples truncation).
using ClockIntervalCallback =
    std::function<bool(const ClockIntervalBatch& batch,
                       std::size_t& consumed,
                       std::string& error)>;

// Change-driven interval scanner backed by ClockEdgeCache.
// Scans only non-clock signal changes and slices pre-materialized clock edges
// via binary search, evaluating each steady state once instead of once per
// clock cycle.
class ClockIntervalScanner {
public:
    ClockIntervalScanner(npiFsdbFileHandle fsdb, const ClockSampleSpec& spec);

    // Attempt interval-driven scan.
    // - If `used_fast_path` is set to false (e.g. cache disabled/budget exceeded,
    //   or `signals` includes the clock signal itself), the caller should run
    //   the L1 ClockSampleScanner fallback.
    // - Returns false only on hard errors (missing clock, deadline, callback error).
    bool try_scan(const std::vector<ClockSampleSignal>& signals,
                  npiFsdbTime begin,
                  npiFsdbTime end,
                  npiFsdbValType format,
                  std::int64_t max_samples,
                  const ClockIntervalCallback& callback,
                  std::string& error,
                  std::uint64_t& sample_count,
                  bool& truncated,
                  bool& used_fast_path) const;

private:
    npiFsdbFileHandle fsdb_ = nullptr;
    ClockSampleSpec spec_;
};

} // namespace xdebug_waveform
