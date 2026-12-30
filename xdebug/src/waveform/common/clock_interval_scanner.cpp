#include "clock_interval_scanner.h"

#include "core/session/request_deadline.h"
#include "waveform/io/fsdb_scan_utils.h"
#include "waveform/io/value_reader.h"

#include "npi_L1.h"

#include <algorithm>
#include <functional>
#include <queue>
#include <unordered_map>
#include <utility>

namespace xdebug_waveform {

namespace {

constexpr std::size_t kVctMergeSignalThreshold = 64;

struct SignalVctCursor {
    npiFsdbVctHandle vct = nullptr;
    npiFsdbTime cur_time = 0;
    bool active = false;
    npiFsdbValType format = npiFsdbBinStrVal;

    SignalVctCursor() = default;
    ~SignalVctCursor() {
        if (vct) {
            npi_fsdb_release_vct(vct);
            vct = nullptr;
        }
    }
    SignalVctCursor(const SignalVctCursor&) = delete;
    SignalVctCursor& operator=(const SignalVctCursor&) = delete;

    // Single-VCT initialization: reads initial value settled at `init_time`
    // (where init_time = begin > 0 ? begin - 1 : begin) and positions the same
    // VCT at the first change in [begin, end]. Avoids creating a second VCT or
    // re-seeking via SignalValueReader for N <= 64.
    bool init_with_initial(npiFsdbSigHandle sig,
                           npiFsdbTime init_time,
                           npiFsdbTime begin,
                           npiFsdbTime end,
                           npiFsdbValType fmt,
                           std::string& initial_out) {
        format = fmt;
        initial_out.clear();
        vct = npi_fsdb_create_vct(sig);
        if (!vct) return false;
        npiFsdbValue val;
        val.format = format;
        npiFsdbTime t = 0;

        if (npi_fsdb_goto_time(vct, init_time)) {
            if (!npi_fsdb_vct_time(vct, &t)) return true;
            if (t <= init_time) {
                if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                    initial_out.assign(val.value.str);
                }
                // Absorb any delta VCs at <= init_time; when begin == 0
                // (init_time == begin == 0), a change at t == 0 must still be
                // seen as an active event at begin=0 (for sample_after_edge),
                // matching SignalValueReader::read_initial_values(0) + scan.
                if (begin == 0) {
                    while (npi_fsdb_goto_next(vct) && npi_fsdb_vct_time(vct, &t)) {
                        if (t == 0) {
                            if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                                initial_out.assign(val.value.str);
                            }
                            continue;
                        }
                        if (t <= end) {
                            cur_time = t;
                            active = true;
                        }
                        return true;
                    }
                    return true;
                }
                while (npi_fsdb_goto_next(vct) && npi_fsdb_vct_time(vct, &t)) {
                    if (t <= init_time) {
                        if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                            initial_out.assign(val.value.str);
                        }
                        continue;
                    }
                    if (t < begin) continue;
                    if (t <= end) {
                        cur_time = t;
                        active = true;
                    }
                    return true;
                }
                return true;
            }
            // t > init_time: signal starts strictly after init_time.
            while (t < begin && npi_fsdb_goto_next(vct)) {
                if (!npi_fsdb_vct_time(vct, &t)) return true;
            }
            if (t >= begin && t <= end) {
                cur_time = t;
                active = true;
            }
            return true;
        }

        if (npi_fsdb_goto_first(vct) && npi_fsdb_vct_time(vct, &t)) {
            if (t <= init_time) {
                if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                    initial_out.assign(val.value.str);
                }
                while (npi_fsdb_goto_next(vct) && npi_fsdb_vct_time(vct, &t)) {
                    if (t <= init_time) {
                        if (npi_fsdb_vct_value(vct, &val) && val.value.str) {
                            initial_out.assign(val.value.str);
                        }
                        continue;
                    }
                    if (t < begin) continue;
                    if (t <= end) {
                        cur_time = t;
                        active = true;
                    }
                    return true;
                }
                return true;
            }
            while (t < begin && npi_fsdb_goto_next(vct)) {
                if (!npi_fsdb_vct_time(vct, &t)) return true;
            }
            if (t >= begin && t <= end) {
                cur_time = t;
                active = true;
            }
        }
        return true;
    }

    bool read_current(std::string& out) const {
        npiFsdbValue val;
        val.format = format;
        if (!npi_fsdb_vct_value(vct, &val) || !val.value.str) return false;
        out.assign(val.value.str);
        return true;
    }

    void advance(npiFsdbTime end) {
        npiFsdbTime t = 0;
        if (npi_fsdb_goto_next(vct) && npi_fsdb_vct_time(vct, &t) && t <= end) {
            cur_time = t;
            active = true;
        } else {
            active = false;
        }
    }
};

struct MergeHeapNode {
    npiFsdbTime time = 0;
    std::size_t unique_idx = 0;
    bool operator>(const MergeHeapNode& other) const {
        if (time != other.time) return time > other.time;
        return unique_idx > other.unique_idx;
    }
};

} // namespace

std::size_t clock_interval_slice_end(const std::vector<npiFsdbTime>& edges,
                                     std::size_t cursor,
                                     std::size_t win_hi,
                                     npiFsdbTime change_time,
                                     bool sample_before_edge) {
    if (cursor >= win_hi) return win_hi;
    auto begin_it = edges.begin() + static_cast<std::ptrdiff_t>(cursor);
    auto end_it = edges.begin() + static_cast<std::ptrdiff_t>(win_hi);
    auto it = sample_before_edge
                  ? std::upper_bound(begin_it, end_it, change_time)
                  : std::lower_bound(begin_it, end_it, change_time);
    return static_cast<std::size_t>(it - edges.begin());
}

ClockIntervalScanner::ClockIntervalScanner(npiFsdbFileHandle fsdb,
                                           const ClockSampleSpec& spec)
    : fsdb_(fsdb), spec_(spec) {}

bool ClockIntervalScanner::try_scan(const std::vector<ClockSampleSignal>& signals,
                                    npiFsdbTime begin,
                                    npiFsdbTime end,
                                    npiFsdbValType format,
                                    std::int64_t max_samples,
                                    const ClockIntervalCallback& callback,
                                    std::string& error,
                                    std::uint64_t& sample_count,
                                    bool& truncated,
                                    bool& used_fast_path) const {
    xdebug_core::request_deadline_checkpoint();
    sample_count = 0;
    truncated = false;
    used_fast_path = false;

    ClockSampleSpec spec = spec_;
    if (!normalize_clock_sample_spec(fsdb_, spec, error)) return false;

    npiFsdbSigHandle clock_handle =
        npi_fsdb_sig_by_name(fsdb_, spec.clock.c_str(), nullptr);
    if (!clock_handle) {
        error = "Clock signal not found: " + spec.clock;
        return false;
    }

    // Resolve each signal handle once and deduplicate; if any sampled signal IS
    // the clock signal itself, fall back to L1 to avoid same-timestamp aliasing.
    std::vector<npiFsdbSigHandle> unique_handles;
    std::vector<std::vector<std::size_t> > output_positions;
    std::unordered_map<npiFsdbSigHandle, std::size_t> handle_to_unique;
    handle_to_unique.reserve(signals.size() * 2 + 1);
    unique_handles.reserve(signals.size());
    output_positions.reserve(signals.size());

    for (std::size_t pos = 0; pos < signals.size(); ++pos) {
        npiFsdbSigHandle h = signals[pos].handle
                                 ? signals[pos].handle
                                 : npi_fsdb_sig_by_name(fsdb_, signals[pos].path.c_str(), nullptr);
        if (!h || h == clock_handle) {
            return true;
        }
        auto it = handle_to_unique.find(h);
        if (it == handle_to_unique.end()) {
            const std::size_t uidx = unique_handles.size();
            handle_to_unique[h] = uidx;
            unique_handles.push_back(h);
            output_positions.push_back(std::vector<std::size_t>(1, pos));
        } else {
            output_positions[it->second].push_back(pos);
        }
    }

    std::shared_ptr<const CachedClockEdges> cached =
        global_clock_edge_cache().get_or_build_for_window(
            fsdb_, clock_handle, spec.clock, spec.edge, begin, end, max_samples);
    if (!cached) {
        return true;
    }

    used_fast_path = true;
    if (begin > end) return true;

    const std::vector<npiFsdbTime>& edges = cached->times;
    const std::size_t win_lo = static_cast<std::size_t>(
        std::lower_bound(edges.begin(), edges.end(), begin) - edges.begin());
    const std::size_t win_hi = static_cast<std::size_t>(
        std::upper_bound(edges.begin(), edges.end(), end) - edges.begin());
    if (win_lo >= win_hi) {
        return true;
    }

    std::vector<std::string> current_values(signals.size());
    const npiFsdbTime init_time = begin > 0 ? begin - 1 : begin;

    const bool sample_before_edge =
        spec.edge != ClockEdgeKind::Negedge &&
        spec.sample_point == ClockSamplePointKind::Before;

    std::size_t cursor = win_lo;
    bool keep = true;

    auto dispatch_segment = [&](std::size_t seg_hi) -> bool {
        if (seg_hi <= cursor) return true;
        if (max_samples >= 0 &&
            sample_count >= static_cast<std::uint64_t>(max_samples)) {
            truncated = true;
            keep = false;
            return false;
        }
        std::size_t eff_hi = seg_hi;
        bool hit_budget_after_seg = false;
        if (max_samples >= 0) {
            const std::uint64_t remaining =
                static_cast<std::uint64_t>(max_samples) - sample_count;
            if (static_cast<std::uint64_t>(seg_hi - cursor) > remaining) {
                eff_hi = cursor + static_cast<std::size_t>(remaining);
                hit_budget_after_seg = true;
            }
        }
        ClockIntervalBatch batch;
        batch.edges = cached.get();
        batch.seg_lo = cursor;
        batch.seg_hi = eff_hi;
        batch.values = &current_values;
        std::size_t consumed = eff_hi - cursor;
        const bool cont = callback(batch, consumed, error);
        if (!error.empty()) {
            keep = false;
            return false;
        }
        sample_count += static_cast<std::uint64_t>(consumed);
        cursor += consumed;
        if (!cont) {
            keep = false;
            return false;
        }
        if (hit_budget_after_seg) {
            truncated = true;
            keep = false;
            return false;
        }
        return true;
    };

    if (unique_handles.empty()) {
        dispatch_segment(win_hi);
        return error.empty();
    }

    const npiFsdbTime scan_end = std::min(end, edges[win_hi - 1]);

    if (unique_handles.size() == 1) {
        SignalVctCursor cursor_vct;
        std::string init_tmp;
        if (!cursor_vct.init_with_initial(unique_handles[0], init_time, begin,
                                          scan_end, format, init_tmp)) {
            error = "Failed to initialize VCT cursor for signal scan";
            return false;
        }
        const std::vector<std::size_t>& positions = output_positions[0];
        for (std::size_t pos : positions) {
            current_values[pos] = init_tmp;
        }
        std::size_t vc_steps = 0;
        std::string tmp_val;
        const bool single_pos = (positions.size() == 1);
        const std::size_t single_idx = single_pos ? positions[0] : 0;
        while (keep && cursor < win_hi && cursor_vct.active) {
            if ((++vc_steps & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            const npiFsdbTime t = cursor_vct.cur_time;
            const std::size_t seg_hi = clock_interval_slice_end(
                edges, cursor, win_hi, t, sample_before_edge);
            if (!dispatch_segment(seg_hi)) break;

            if (single_pos) {
                cursor_vct.read_current(current_values[single_idx]);
            } else if (cursor_vct.read_current(tmp_val)) {
                for (std::size_t pos : positions) {
                    current_values[pos] = tmp_val;
                }
            }
            cursor_vct.advance(scan_end);
        }
    } else if (unique_handles.size() <= kVctMergeSignalThreshold) {
        std::vector<std::unique_ptr<SignalVctCursor> > cursors;
        cursors.reserve(unique_handles.size());
        std::priority_queue<MergeHeapNode, std::vector<MergeHeapNode>,
                            std::greater<MergeHeapNode> >
            pq;
        std::string init_tmp;
        for (std::size_t u = 0; u < unique_handles.size(); ++u) {
            std::unique_ptr<SignalVctCursor> c(new SignalVctCursor());
            if (!c->init_with_initial(unique_handles[u], init_time, begin,
                                      scan_end, format, init_tmp)) {
                error = "Failed to initialize VCT cursor for signal scan";
                return false;
            }
            for (std::size_t pos : output_positions[u]) {
                current_values[pos] = init_tmp;
            }
            if (c->active) {
                MergeHeapNode node;
                node.time = c->cur_time;
                node.unique_idx = u;
                pq.push(node);
            }
            cursors.push_back(std::move(c));
        }

        std::size_t vc_steps = 0;
        std::string tmp_val;
        while (keep && cursor < win_hi && !pq.empty()) {
            if ((++vc_steps & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            const npiFsdbTime t = pq.top().time;
            const std::size_t seg_hi = clock_interval_slice_end(
                edges, cursor, win_hi, t, sample_before_edge);
            if (!dispatch_segment(seg_hi)) break;

            while (!pq.empty() && pq.top().time == t) {
                const std::size_t u = pq.top().unique_idx;
                pq.pop();
                if (cursors[u]->read_current(tmp_val)) {
                    for (std::size_t pos : output_positions[u]) {
                        current_values[pos] = tmp_val;
                    }
                }
                cursors[u]->advance(scan_end);
                if (cursors[u]->active) {
                    MergeHeapNode next_node;
                    next_node.time = cursors[u]->cur_time;
                    next_node.unique_idx = u;
                    pq.push(next_node);
                }
            }
        }
    } else {
        // N > 64: read initial values directly via resolved handles (no duplicate
        // name lookups), and keep TimeBasedVcIterGuard range full when end >= file_max
        // so restore_full_vc_window() hits its zero-cost short-circuit.
        const std::size_t n_uniq = unique_handles.size();
        for (std::size_t u = 0; u < n_uniq; ++u) {
            if ((u & 63U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            VctHandle vct(unique_handles[u]);
            if (!vct.get()) {
                error = "Failed to initialize VCT cursor for signal scan";
                return false;
            }
            npiFsdbTime t = 0;
            npiFsdbValue val;
            val.format = format;
            std::string init_str;
            if (npi_fsdb_goto_time(vct.get(), init_time) &&
                npi_fsdb_vct_time(vct.get(), &t) && t <= init_time) {
                if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
                    init_str.assign(val.value.str);
                }
                while (npi_fsdb_goto_next(vct.get()) && npi_fsdb_vct_time(vct.get(), &t) &&
                       t <= init_time) {
                    if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
                        init_str.assign(val.value.str);
                    }
                }
            } else if (npi_fsdb_goto_first(vct.get()) &&
                       npi_fsdb_vct_time(vct.get(), &t) && t <= init_time) {
                if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
                    init_str.assign(val.value.str);
                }
                while (npi_fsdb_goto_next(vct.get()) && npi_fsdb_vct_time(vct.get(), &t) &&
                       t <= init_time) {
                    if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
                        init_str.assign(val.value.str);
                    }
                }
            }
            if (!init_str.empty()) {
                for (std::size_t pos : output_positions[u]) {
                    current_values[pos] = init_str;
                }
            }
        }

        TimeBasedVcIterGuard guard(fsdb_);
        npiFsdbTimeBasedVcIter& iter = guard.iter();
        for (auto h : unique_handles) iter.add(h);
        const npiFsdbTime guard_end =
            end >= cached->file_max ? end : scan_end;
        guard.start(begin, guard_end);

        bool have_group = false;
        npiFsdbTime group_time = 0;
        npiFsdbTime curr_time = 0;
        npiFsdbSigHandle changed = nullptr;
        // Pre-allocated reusable staging buffers (zero per-VC heap alloc/free).
        std::vector<std::string> pending_vals(n_uniq);
        std::vector<std::uint8_t> pending_dirty(n_uniq, 0);
        std::vector<std::size_t> pending_indices;
        pending_indices.reserve(n_uniq);
        std::size_t vc_steps = 0;

        auto flush_group = [&]() -> bool {
            const std::size_t seg_hi = clock_interval_slice_end(
                edges, cursor, win_hi, group_time, sample_before_edge);
            if (!dispatch_segment(seg_hi)) {
                for (std::size_t u : pending_indices) pending_dirty[u] = 0;
                pending_indices.clear();
                return false;
            }
            for (std::size_t u : pending_indices) {
                const auto& positions = output_positions[u];
                if (positions.size() == 1) {
                    current_values[positions[0]].swap(pending_vals[u]);
                } else {
                    for (std::size_t pos : positions) {
                        current_values[pos] = pending_vals[u];
                    }
                }
                pending_dirty[u] = 0;
            }
            pending_indices.clear();
            return keep && cursor < win_hi;
        };

        while (keep && cursor < win_hi && iter.iter_next(curr_time, changed) > 0) {
            if ((++vc_steps & 4095U) == 0) {
                xdebug_core::request_deadline_checkpoint();
            }
            if (curr_time > scan_end) break;
            if (!have_group) {
                have_group = true;
                group_time = curr_time;
            } else if (curr_time != group_time) {
                if (!flush_group()) break;
                group_time = curr_time;
            }
            npiFsdbValue val;
            val.format = format;
            if (!iter.get_value(val) || !val.value.str) continue;
            auto it = handle_to_unique.find(changed);
            if (it == handle_to_unique.end()) continue;
            const std::size_t u = it->second;
            pending_vals[u].assign(val.value.str);
            if (!pending_dirty[u]) {
                pending_dirty[u] = 1;
                pending_indices.push_back(u);
            }
        }
        if (keep && cursor < win_hi && have_group) {
            flush_group();
        }
        if (!guard.stop()) {
            error = "failed to restore the FSDB value-change window after interval scan";
            return false;
        }
    }

    if (keep && cursor < win_hi) {
        dispatch_segment(win_hi);
    }
    return error.empty();
}

} // namespace xdebug_waveform
