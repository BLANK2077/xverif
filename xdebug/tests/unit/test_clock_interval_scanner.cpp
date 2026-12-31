#include "waveform/common/clock_interval_scanner.h"
#include "waveform/io/clock_edge_cache.h"
#include "waveform/io/edge_index.h"

#include <cassert>
#include <string>
#include <vector>

using namespace xdebug_waveform;

int main() {
    // Edge timestamps: 10, 20, 30, 40, 50
    const std::vector<npiFsdbTime> edges = {10, 20, 30, 40, 50};
    const std::size_t win_hi = edges.size();

    // sample_before_edge == true (posedge/dual default):
    // A signal change at t=20 must leave the OLD value visible at edge t=20,
    // so slice end is upper_bound(20) == index 2 (covers edges[0]=10, edges[1]=20).
    assert(clock_interval_slice_end(edges, 0, win_hi, 20, true) == 2);
    // Next change at t=35 covers edges (20, 35] -> edges[2]=30 (index 3).
    assert(clock_interval_slice_end(edges, 2, win_hi, 35, true) == 3);
    // Change strictly before first edge (t=5) covers no edges.
    assert(clock_interval_slice_end(edges, 0, win_hi, 5, true) == 0);
    // Change at exact first edge (t=10) covers edge 10 (index 1).
    assert(clock_interval_slice_end(edges, 0, win_hi, 10, true) == 1);
    // Change at or after last edge covers up to win_hi.
    assert(clock_interval_slice_end(edges, 3, win_hi, 50, true) == 5);
    assert(clock_interval_slice_end(edges, 3, win_hi, 99, true) == 5);

    // sample_before_edge == false (after / negedge current semantics):
    // A signal change at t=20 must make the NEW value visible at edge t=20,
    // so OLD value covers strictly < 20 -> lower_bound(20) == index 1 (edge 10 only).
    assert(clock_interval_slice_end(edges, 0, win_hi, 20, false) == 1);
    // Change at exact first edge (t=10) leaves 0 edges with OLD value.
    assert(clock_interval_slice_end(edges, 0, win_hi, 10, false) == 0);
    // Next change at t=35 covers edges [20, 35) -> edges[1]=20, edges[2]=30 (index 3).
    assert(clock_interval_slice_end(edges, 1, win_hi, 35, false) == 3);
    // Change at exact last edge (t=50) leaves edge 50 for NEW value (index 4).
    assert(clock_interval_slice_end(edges, 3, win_hi, 50, false) == 4);
    // Change strictly after last edge (t=51) covers all remaining edges.
    assert(clock_interval_slice_end(edges, 3, win_hi, 51, false) == 5);

    // Cursor already at win_hi stays clamped.
    assert(clock_interval_slice_end(edges, win_hi, win_hi, 100, true) == win_hi);
    assert(clock_interval_slice_end(edges, win_hi, win_hi, 100, false) == win_hi);

    // ClockEdgeCache basic lifecycle & budget guardrails (no live FSDB needed).
    ClockEdgeCache cache(1024);
    assert(cache.max_bytes() == 1024);
    assert(cache.resident_bytes() == 0);
    assert(cache.entry_count() == 0);
    assert(cache.get_or_build(nullptr, nullptr, "top.clk", ClockEdgeKind::Posedge) == nullptr);
    cache.set_max_bytes(0);
    assert(cache.max_bytes() == 0);
    assert(cache.entry_count() == 0);

    // CachedClockEdges Dual edge kind lookup.
    CachedClockEdges dual;
    dual.edge = ClockEdgeKind::Dual;
    dual.times = {10, 15, 20};
    dual.kinds = {1, 0, 1};
    assert(dual.edge_kind_at(0) == ClockEdgeKind::Posedge);
    assert(dual.edge_kind_at(1) == ClockEdgeKind::Negedge);
    assert(dual.edge_kind_at(2) == ClockEdgeKind::Posedge);

    // Round 2 regression (P0-1): strict env parser rejects negatives, signs,
    // trailing junk, overflow, and values above kHardMaxBytes.
    std::size_t parsed = 12345;
    assert(!parse_clock_edge_cache_max_bytes_env(nullptr, parsed));
    assert(!parse_clock_edge_cache_max_bytes_env("", parsed));
    assert(!parse_clock_edge_cache_max_bytes_env("   ", parsed));
    assert(!parse_clock_edge_cache_max_bytes_env("-1", parsed));
    assert(!parse_clock_edge_cache_max_bytes_env(" -1", parsed));
    assert(!parse_clock_edge_cache_max_bytes_env("+64", parsed));
    assert(!parse_clock_edge_cache_max_bytes_env("64MB", parsed));
    assert(!parse_clock_edge_cache_max_bytes_env("64 32", parsed));
    assert(!parse_clock_edge_cache_max_bytes_env("99999999999999999999999999", parsed));
    assert(!parse_clock_edge_cache_max_bytes_env("274877906945", parsed)); // > 256 GiB
    assert(!parse_clock_edge_cache_max_bytes_env(" 67108864 ", parsed));
    assert(!parse_clock_edge_cache_max_bytes_env("67108864 ", parsed));
    assert(parse_clock_edge_cache_max_bytes_env("0", parsed) && parsed == 0);
    assert(parse_clock_edge_cache_max_bytes_env("67108864", parsed) &&
           parsed == 67108864ULL);
    assert(parse_clock_edge_cache_max_bytes_env("274877906944", parsed) &&
           parsed == ClockEdgeCache::kHardMaxBytes);

    // Round 3 regression (P0-1): single-pass clock value classifier must match
    // L1 edge_index (is_zero_value / is_one_value) for 1-bit, multi-bit, X/Z,
    // and empty values across all strict edge transition pairs.
    const std::vector<std::string> clk_vals = {
        "0", "1", "x", "X", "z", "Z", "",
        "0000", "0001", "1010", "1111", "01x0", "01X0", "01z0", "00Z0",
    };
    assert(classify_clock_value_for_edge(nullptr) == -1);
    assert(classify_clock_value_for_edge("") == -1);
    assert(classify_clock_value_for_edge("0") == 0);
    assert(classify_clock_value_for_edge("1") == 1);
    assert(classify_clock_value_for_edge("0000") == 0);
    assert(classify_clock_value_for_edge("0001") == 1);
    assert(classify_clock_value_for_edge("1010") == 1);
    assert(classify_clock_value_for_edge("01x0") == -1);
    assert(classify_clock_value_for_edge("01z0") == -1);
    for (const std::string& prev : clk_vals) {
        for (const std::string& curr : clk_vals) {
            const int p = classify_clock_value_for_edge(prev.c_str());
            const int c = classify_clock_value_for_edge(curr.c_str());
            const bool fast_pos = (p == 0 && c == 1);
            const bool fast_neg = (p == 1 && c == 0);
            const bool fast_dual = fast_pos || fast_neg;
            assert(fast_pos == edge_transition_matches(
                prev, curr, WaveEdge::Posedge, EdgeSemantics::Strict));
            assert(fast_neg == edge_transition_matches(
                prev, curr, WaveEdge::Negedge, EdgeSemantics::Strict));
            assert(fast_dual == edge_transition_matches(
                prev, curr, WaveEdge::Dual, EdgeSemantics::Strict));
        }
    }

    return 0;
}
