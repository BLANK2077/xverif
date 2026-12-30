#pragma once

#include "offset.h"

#include "npi_fsdb.h"
#include "npi_L1.h"

#include <cstddef>
#include <deque>
#include <map>
#include <memory>
#include <string>

namespace xdebug_waveform {

// Edge detection semantics.
//  Strict : only 0->1 / 1->0 transitions count; x/z transitions never match.
//  Level1 : NPI level semantics (a value change into 1 is posedge and into 0 is
//           negedge); this is the legacy ClockEdgeCursor behavior.
enum class EdgeSemantics {
    Strict = 0,
    Level1 = 1
};

const char* edge_semantics_text(EdgeSemantics semantics);

// Shared transition classifier for point queries, cursor offsets and range
// scanners.  Returns true when `previous` -> `current` matches `requested`.
bool edge_transition_matches(const std::string& previous,
                             const std::string& current, WaveEdge requested,
                             EdgeSemantics semantics,
                             WaveEdge* actual = nullptr);
bool parse_edge_semantics(const std::string& text, EdgeSemantics& semantics,
                          std::string& error);

// Sorted edge-time storage with binary search.  Times are strictly ascending;
// duplicate timestamps are dropped because a single signal cannot produce two
// edges at the same FSDB timestamp.
class EdgeIndex {
public:
    bool empty() const { return edges_.empty(); }
    std::size_t size() const { return edges_.size(); }
    npiFsdbTime at(std::size_t index) const { return edges_[index]; }

    // Largest index with time <= target.  Returns false when target is before
    // the first materialized edge.
    bool index_at_or_before(npiFsdbTime time, std::size_t& index) const;
    // First index with time >= target.  Returns false when target is after the
    // last materialized edge.
    bool lower_bound(npiFsdbTime time, std::size_t& index) const;
    // First index with time > target.
    bool upper_bound(npiFsdbTime time, std::size_t& index) const;
    bool contains(npiFsdbTime time) const;

    void append(npiFsdbTime time);
    void prepend(npiFsdbTime time);
    void clear();

private:
    std::deque<npiFsdbTime> edges_;
};

// Pure @+/-Kcycle rank arithmetic.  `target` is relative to the materialized
// front of `index` and may be negative (meaning "before the materialized
// window"); the caller extends the window until the rank is reachable or the
// waveform end is reached.
struct CycleTarget {
    bool valid = false;          // false when `base` is before the first edge
    bool before_first = false;   // base is before the first materialized edge
    long long index = -1;        // target rank relative to materialized front
};

CycleTarget resolve_cycle_target(const EdgeIndex& index, npiFsdbTime base,
                                 long long cycles);

// NPI-backed materializer for one edge kind.  The index is extended lazily in
// both directions; callers only pay for the window they actually query.
class EdgeIndexSource {
public:
    EdgeIndexSource(npiFsdbFileHandle file, npiFsdbSigHandle clock,
                    WaveEdge edge, EdgeSemantics semantics);
    ~EdgeIndexSource();

    EdgeIndexSource(const EdgeIndexSource&) = delete;
    EdgeIndexSource& operator=(const EdgeIndexSource&) = delete;

    bool valid() const { return clock_handle_ != nullptr; }
    WaveEdge edge() const { return edge_; }
    const EdgeIndex& index() const { return index_; }

    // Largest edge strictly before `time`.
    bool previous(npiFsdbTime time, npiFsdbTime& out, bool& found,
                  std::string& error);
    // Smallest edge at or after `time`.
    bool next(npiFsdbTime time, npiFsdbTime& out, bool& found,
              std::string& error);
    // True when `time` is exactly an edge.
    bool is_edge(npiFsdbTime time, bool& found, std::string& error);
    // @+/-Kcycle: edge at rank (index_of(base) + cycles).
    bool resolve_cycle(npiFsdbTime base, long long cycles, npiFsdbTime& out,
                       bool& out_of_range, std::string& error);

private:
    npiFsdbL1Edge_e npi_edge() const;
    bool anchor_at(npiFsdbTime anchor, std::string& error);
    bool ensure_started(npiFsdbTime anchor, std::string& error);
    bool extend_forward(std::string& error);
    bool extend_backward(std::string& error);
    bool ensure_forward_until(npiFsdbTime time, std::string& error);
    bool ensure_backward_until(npiFsdbTime time, std::string& error);
    bool read_node(npiFsdbVctHandle vct, npiFsdbTime& time, std::string& value);
    bool node_is_edge(const std::string& previous,
                      const std::string& current) const;

    npiFsdbFileHandle file_ = nullptr;
    npiFsdbSigHandle clock_handle_ = nullptr;
    WaveEdge edge_ = WaveEdge::Posedge;
    EdgeSemantics semantics_ = EdgeSemantics::Strict;

    EdgeIndex index_;
    npiFsdbVctHandle right_vct_ = nullptr;
    npiFsdbVctHandle left_vct_ = nullptr;

    bool started_ = false;
    bool empty_ = false;
    bool at_file_start_ = false;
    bool at_file_end_ = false;

    // Strict materialization scan state.
    npiFsdbTime right_time_ = 0;
    std::string right_value_;
    bool right_value_valid_ = false;
    npiFsdbTime left_time_ = 0;
    std::string left_value_;
    bool left_value_valid_ = false;
};

// Uniform view over one or two edge sources.  Dual is the merge of posedge and
// negedge ranks; rank arithmetic is only defined for a single edge kind.
class EdgeCursorView {
public:
    static std::unique_ptr<EdgeCursorView> create(
        npiFsdbFileHandle file, npiFsdbSigHandle clock, WaveEdge edge,
        EdgeSemantics semantics, std::string& error);

    bool previous(npiFsdbTime time, npiFsdbTime& out, bool& found,
                  std::string& error);
    bool next(npiFsdbTime time, npiFsdbTime& out, bool& found,
              std::string& error);
    bool is_edge(npiFsdbTime time, bool& found, WaveEdge* actual,
                 std::string& error);
    bool resolve_cycle(npiFsdbTime base, long long cycles, npiFsdbTime& out,
                       bool& out_of_range, std::string& error);
    EdgeIndexSource* single() const { return pos_.get(); }

private:
    EdgeCursorView(std::unique_ptr<EdgeIndexSource> pos,
                   std::unique_ptr<EdgeIndexSource> neg);
    std::unique_ptr<EdgeIndexSource> pos_;
    std::unique_ptr<EdgeIndexSource> neg_;
};

// Per-request cache keyed by (clock path, edge kind, semantics).  The cache
// owns the materializers; entries die with the reader.
class EdgeIndexCache {
public:
    EdgeCursorView* get(npiFsdbFileHandle file, npiFsdbSigHandle clock,
                        const std::string& clock_path, WaveEdge edge,
                        EdgeSemantics semantics, std::string& error);

private:
    struct Key {
        std::string clock;
        int edge = 0;
        int semantics = 0;
        bool operator<(const Key& other) const;
    };
    std::map<Key, std::unique_ptr<EdgeCursorView>> views_;
};

} // namespace xdebug_waveform
