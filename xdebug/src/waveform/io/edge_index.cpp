#include "edge_index.h"

#include "core/session/request_deadline.h"

#include "npi_L1.h"

#include <algorithm>
#include <cctype>
#include <limits>

namespace xdebug_waveform {
namespace {

// Maximum linear transition steps before re-anchoring VCT cursors directly to
// a distant query timestamp.  Prevents multi-timestamp point queries (e.g.
// value.at with clock across distant times) from scanning and storing hundreds
// of thousands of intervening clock edges.
constexpr std::size_t kMaxLinearEdgeScanSteps = 64;

bool is_one_value(const std::string& value) {
    bool saw_one = false;
    for (char c : value) {
        if (c == 'x' || c == 'X' || c == 'z' || c == 'Z') return false;
        if (c == '1') saw_one = true;
    }
    return saw_one;
}

bool is_zero_value(const std::string& value) {
    bool saw_zero = false;
    for (char c : value) {
        if (c == 'x' || c == 'X' || c == 'z' || c == 'Z') return false;
        if (c == '1') return false;
        if (c == '0') saw_zero = true;
    }
    return saw_zero;
}

} // namespace

bool edge_transition_matches(const std::string& previous,
                             const std::string& current, WaveEdge requested,
                             EdgeSemantics semantics, WaveEdge* actual) {
    if (semantics == EdgeSemantics::Level1) {
        if (requested == WaveEdge::Posedge || requested == WaveEdge::Dual) {
            if (is_one_value(current) && !is_one_value(previous)) {
                if (actual) *actual = WaveEdge::Posedge;
                return requested == WaveEdge::Posedge ||
                       requested == WaveEdge::Dual;
            }
        }
        if (requested == WaveEdge::Negedge || requested == WaveEdge::Dual) {
            if (is_zero_value(current) && !is_zero_value(previous)) {
                if (actual) *actual = WaveEdge::Negedge;
                return requested == WaveEdge::Negedge ||
                       requested == WaveEdge::Dual;
            }
        }
        return false;
    }
    if (requested == WaveEdge::Posedge || requested == WaveEdge::Dual) {
        if (is_zero_value(previous) && is_one_value(current)) {
            if (actual) *actual = WaveEdge::Posedge;
            return true;
        }
    }
    if (requested == WaveEdge::Negedge || requested == WaveEdge::Dual) {
        if (is_one_value(previous) && is_zero_value(current)) {
            if (actual) *actual = WaveEdge::Negedge;
            return true;
        }
    }
    return false;
}

const char* edge_semantics_text(EdgeSemantics semantics) {
    switch (semantics) {
    case EdgeSemantics::Strict: return "strict";
    case EdgeSemantics::Level1: return "level1";
    }
    return "strict";
}

bool parse_edge_semantics(const std::string& text, EdgeSemantics& semantics,
                          std::string& error) {
    std::string value;
    value.reserve(text.size());
    for (char c : text) {
        value.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    if (value.empty() || value == "strict") {
        semantics = EdgeSemantics::Strict;
        return true;
    }
    if (value == "level1") {
        semantics = EdgeSemantics::Level1;
        return true;
    }
    error = "invalid edge_semantics: " + text + "; expected strict or level1";
    return false;
}

bool EdgeIndex::index_at_or_before(npiFsdbTime time, std::size_t& index) const {
    if (edges_.empty() || edges_.front() > time) return false;
    std::size_t lo = 0;
    std::size_t hi = edges_.size();
    while (lo + 1 < hi) {
        std::size_t mid = lo + (hi - lo) / 2;
        if (edges_[mid] <= time) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    index = lo;
    return true;
}

bool EdgeIndex::lower_bound(npiFsdbTime time, std::size_t& index) const {
    if (edges_.empty() || edges_.back() < time) return false;
    std::size_t lo = 0;
    std::size_t hi = edges_.size();
    while (lo < hi) {
        std::size_t mid = lo + (hi - lo) / 2;
        if (edges_[mid] < time) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    index = lo;
    return index < edges_.size();
}

bool EdgeIndex::upper_bound(npiFsdbTime time, std::size_t& index) const {
    if (edges_.empty() || edges_.back() <= time) return false;
    std::size_t lo = 0;
    std::size_t hi = edges_.size();
    while (lo < hi) {
        std::size_t mid = lo + (hi - lo) / 2;
        if (edges_[mid] <= time) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    index = lo;
    return index < edges_.size();
}

bool EdgeIndex::contains(npiFsdbTime time) const {
    std::size_t index = 0;
    return lower_bound(time, index) && edges_[index] == time;
}

void EdgeIndex::append(npiFsdbTime time) {
    if (!edges_.empty() && edges_.back() >= time) return;
    edges_.push_back(time);
}

void EdgeIndex::prepend(npiFsdbTime time) {
    if (!edges_.empty() && edges_.front() <= time) return;
    edges_.push_front(time);
}

void EdgeIndex::clear() {
    std::deque<npiFsdbTime>().swap(edges_);
}

CycleTarget resolve_cycle_target(const EdgeIndex& index, npiFsdbTime base,
                                 long long cycles) {
    CycleTarget target;
    target.valid = true;
    std::size_t base_index = 0;
    if (!index.index_at_or_before(base, base_index)) {
        target.before_first = true;
        if (cycles > 0) {
            target.index = cycles - 1;
        } else {
            target.valid = false;
        }
        return target;
    }
    const bool on_edge = index.at(base_index) == base;
    if (cycles > 0) {
        target.index = static_cast<long long>(base_index) + cycles;
    } else {
        target.index = static_cast<long long>(base_index) + cycles +
                       (on_edge ? 0 : 1);
    }
    return target;
}

EdgeIndexSource::EdgeIndexSource(npiFsdbFileHandle file,
                                 npiFsdbSigHandle clock, WaveEdge edge,
                                 EdgeSemantics semantics)
    : file_(file), clock_handle_(clock), edge_(edge), semantics_(semantics) {}

EdgeIndexSource::~EdgeIndexSource() {
    if (right_vct_) {
        npi_fsdb_release_vct(right_vct_);
        right_vct_ = nullptr;
    }
    if (left_vct_) {
        npi_fsdb_release_vct(left_vct_);
        left_vct_ = nullptr;
    }
}

npiFsdbL1Edge_e EdgeIndexSource::npi_edge() const {
    return edge_ == WaveEdge::Negedge ? npiFsdbL1NegativeEdge
                                      : npiFsdbL1PositiveEdge;
}

bool EdgeIndexSource::read_node(npiFsdbVctHandle vct, npiFsdbTime& time,
                                std::string& value) {
    if (!npi_fsdb_vct_time(vct, &time)) return false;
    npiFsdbValue raw;
    raw.format = npiFsdbBinStrVal;
    if (!npi_fsdb_vct_value(vct, &raw) || !raw.value.str) return false;
    value = raw.value.str;
    return true;
}

bool EdgeIndexSource::node_is_edge(const std::string& previous,
                                   const std::string& current) const {
    return edge_transition_matches(previous, current, edge_, semantics_);
}

bool EdgeIndexSource::anchor_at(npiFsdbTime anchor, std::string& error) {
    (void)error;
    index_.clear();
    empty_ = false;
    at_file_start_ = false;
    at_file_end_ = false;
    right_time_ = 0;
    right_value_.clear();
    right_value_valid_ = false;
    left_time_ = 0;
    left_value_.clear();
    left_value_valid_ = false;

    if (!file_ || !clock_handle_) {
        empty_ = true;
        at_file_start_ = true;
        at_file_end_ = true;
        return true;
    }
    if (!right_vct_) right_vct_ = npi_fsdb_create_vct(clock_handle_);
    if (!left_vct_) left_vct_ = npi_fsdb_create_vct(clock_handle_);
    if (!right_vct_ || !left_vct_) {
        empty_ = true;
        at_file_start_ = true;
        at_file_end_ = true;
        return true;
    }

    xdebug_core::request_deadline_checkpoint();
    if (semantics_ == EdgeSemantics::Level1) {
        if (!npi_fsdb_goto_time_edge(right_vct_, anchor, npi_edge())) {
            if (!npi_fsdb_goto_first_edge(right_vct_, npi_edge())) {
                empty_ = true;
                at_file_start_ = true;
                at_file_end_ = true;
                return true;
            }
            at_file_start_ = true;
        }
        npiFsdbTime time = 0;
        if (!npi_fsdb_vct_time(right_vct_, &time)) {
            empty_ = true;
            at_file_start_ = true;
            at_file_end_ = true;
            return true;
        }
        index_.append(time);
        right_time_ = time;
        left_time_ = time;
        if (!at_file_start_) {
            if (!npi_fsdb_goto_time_edge(left_vct_, time, npi_edge()) &&
                !npi_fsdb_goto_first_edge(left_vct_, npi_edge())) {
                at_file_start_ = true;
            }
        }
        return true;
    }

    bool jumped_to_first = false;
    if (!npi_fsdb_goto_time(right_vct_, anchor)) {
        if (!npi_fsdb_goto_first(right_vct_)) {
            empty_ = true;
            at_file_start_ = true;
            at_file_end_ = true;
            return true;
        }
        jumped_to_first = true;
    }
    npiFsdbTime right_time = 0;
    std::string right_value;
    if (!read_node(right_vct_, right_time, right_value)) {
        empty_ = true;
        at_file_start_ = true;
        at_file_end_ = true;
        return true;
    }
    right_time_ = right_time;
    right_value_ = right_value;
    right_value_valid_ = true;

    if (jumped_to_first) {
        left_time_ = right_time;
        left_value_ = right_value;
        left_value_valid_ = true;
        at_file_start_ = true;
        return true;
    }

    if (!npi_fsdb_goto_time(left_vct_, anchor)) {
        empty_ = true;
        at_file_start_ = true;
        at_file_end_ = true;
        return true;
    }
    npiFsdbTime left_time = 0;
    std::string left_value;
    if (!read_node(left_vct_, left_time, left_value)) {
        empty_ = true;
        at_file_start_ = true;
        at_file_end_ = true;
        return true;
    }

    npiFsdbTime previous_time = 0;
    std::string previous_value;
    if (npi_fsdb_goto_prev(left_vct_) &&
        read_node(left_vct_, previous_time, previous_value)) {
        left_time_ = previous_time;
        left_value_ = previous_value;
        left_value_valid_ = true;
        if (node_is_edge(previous_value, left_value)) {
            index_.append(left_time);
        }
    } else {
        left_time_ = left_time;
        left_value_ = left_value;
        left_value_valid_ = true;
        at_file_start_ = true;
    }
    return true;
}

bool EdgeIndexSource::ensure_started(npiFsdbTime anchor, std::string& error) {
    if (started_) return true;
    started_ = true;
    return anchor_at(anchor, error);
}

bool EdgeIndexSource::extend_forward(std::string& error) {
    (void)error;
    if (empty_ || at_file_end_) return false;
    xdebug_core::request_deadline_checkpoint();
    if (semantics_ == EdgeSemantics::Level1) {
        if (!npi_fsdb_goto_next_edge(right_vct_, npi_edge())) {
            at_file_end_ = true;
            return false;
        }
        npiFsdbTime time = 0;
        if (!npi_fsdb_vct_time(right_vct_, &time)) {
            at_file_end_ = true;
            return false;
        }
        index_.append(time);
        right_time_ = time;
        return true;
    }
    if (!npi_fsdb_goto_next(right_vct_)) {
        at_file_end_ = true;
        return false;
    }
    npiFsdbTime time = 0;
    std::string value;
    if (!read_node(right_vct_, time, value)) {
        at_file_end_ = true;
        return false;
    }
    if (right_value_valid_ && node_is_edge(right_value_, value)) {
        index_.append(time);
    }
    right_time_ = time;
    right_value_ = value;
    right_value_valid_ = true;
    return true;
}

bool EdgeIndexSource::extend_backward(std::string& error) {
    (void)error;
    if (empty_ || at_file_start_) return false;
    xdebug_core::request_deadline_checkpoint();
    if (semantics_ == EdgeSemantics::Level1) {
        if (!npi_fsdb_goto_prev_edge(left_vct_, npi_edge())) {
            at_file_start_ = true;
            return false;
        }
        npiFsdbTime time = 0;
        if (!npi_fsdb_vct_time(left_vct_, &time)) {
            at_file_start_ = true;
            return false;
        }
        index_.prepend(time);
        left_time_ = time;
        return true;
    }
    if (!npi_fsdb_goto_prev(left_vct_)) {
        at_file_start_ = true;
        return false;
    }
    npiFsdbTime time = 0;
    std::string value;
    if (!read_node(left_vct_, time, value)) {
        at_file_start_ = true;
        return false;
    }
    if (left_value_valid_ && node_is_edge(value, left_value_)) {
        index_.prepend(left_time_);
    }
    left_time_ = time;
    left_value_ = value;
    left_value_valid_ = true;
    return true;
}

bool EdgeIndexSource::ensure_forward_until(npiFsdbTime time,
                                           std::string& error) {
    if (empty_) return true;
    std::size_t steps = 0;
    bool reanchored = false;
    while (!at_file_end_ && right_time_ < time) {
        if (!reanchored && steps >= kMaxLinearEdgeScanSteps) {
            reanchored = true;
            if (!anchor_at(time, error)) return false;
            if (empty_) return true;
            continue;
        }
        if (!extend_forward(error)) break;
        ++steps;
    }
    return true;
}

bool EdgeIndexSource::ensure_backward_until(npiFsdbTime time,
                                            std::string& error) {
    if (empty_) return true;
    std::size_t steps = 0;
    bool reanchored = false;
    while (!at_file_start_ &&
           (index_.empty() || index_.at(0) > time)) {
        if (!reanchored && left_time_ > time &&
            steps >= kMaxLinearEdgeScanSteps) {
            reanchored = true;
            if (!anchor_at(time, error)) return false;
            if (empty_) return true;
            continue;
        }
        if (!extend_backward(error)) break;
        ++steps;
    }
    return true;
}

bool EdgeIndexSource::previous(npiFsdbTime time, npiFsdbTime& out, bool& found,
                               std::string& error) {
    found = false;
    if (!ensure_started(time, error)) return false;
    if (empty_ || time == 0) return true;
    if (!ensure_forward_until(time, error)) return false;
    if (!ensure_backward_until(time - 1, error)) return false;
    std::size_t index = 0;
    if (!index_.lower_bound(time, index)) {
        if (!index_.empty() && index_.at(index_.size() - 1) < time) {
            out = index_.at(index_.size() - 1);
            found = true;
        }
        return true;
    }
    if (index > 0) {
        out = index_.at(index - 1);
        found = true;
    }
    return true;
}

bool EdgeIndexSource::next(npiFsdbTime time, npiFsdbTime& out, bool& found,
                           std::string& error) {
    found = false;
    if (!ensure_started(time, error)) return false;
    if (empty_) return true;
    if (!at_file_start_ && left_time_ >= time) {
        if (!ensure_backward_until(time, error)) return false;
    }
    if (!ensure_forward_until(time, error)) return false;
    // The answer is the first edge at or after `time`; keep scanning until such
    // an edge is materialized or the waveform ends.  Merely passing `time` with
    // the scan frontier is not enough (there may be no value change between the
    // last scanned node and `time`).
    while (true) {
        std::size_t index = 0;
        if (index_.lower_bound(time, index)) {
            out = index_.at(index);
            found = true;
            return true;
        }
        if (at_file_end_) return true;
        if (!extend_forward(error)) return true;
    }
}

bool EdgeIndexSource::is_edge(npiFsdbTime time, bool& found,
                              std::string& error) {
    found = false;
    if (!ensure_started(time, error)) return false;
    if (empty_) return true;
    if (!ensure_forward_until(time, error)) return false;
    if (!at_file_start_ && left_time_ >= time) {
        if (!ensure_backward_until(time, error)) return false;
    }
    while (true) {
        std::size_t index = 0;
        if (index_.lower_bound(time, index)) {
            found = index_.at(index) == time;
            return true;
        }
        if (at_file_end_) return true;
        if (!extend_forward(error)) return true;
    }
}

bool EdgeIndexSource::resolve_cycle(npiFsdbTime base, long long cycles,
                                    npiFsdbTime& out, bool& out_of_range,
                                    std::string& error) {
    out_of_range = false;
    if (!ensure_started(base, error)) return false;
    if (empty_) {
        out_of_range = true;
        return true;
    }
    if (!ensure_forward_until(base, error)) return false;
    if (!ensure_backward_until(base, error)) return false;

    std::size_t base_index = 0;
    long long base_rank = -1;
    bool on_edge = false;
    if (index_.index_at_or_before(base, base_index)) {
        base_rank = static_cast<long long>(base_index);
        on_edge = index_.at(base_index) == base;
    } else {
        // base is before every materialized edge; only the file start proves
        // there is no earlier edge.
        if (!at_file_start_) {
            ensure_backward_until(0, error);
        }
        if (index_.index_at_or_before(base, base_index)) {
            base_rank = static_cast<long long>(base_index);
            on_edge = index_.at(base_index) == base;
        }
    }

    long long target = 0;
    if (base_rank < 0) {
        if (cycles <= 0) {
            out_of_range = true;
            return true;
        }
        target = cycles - 1;
    } else if (cycles > 0) {
        target = base_rank + cycles;
    } else {
        target = base_rank + cycles + (on_edge ? 0 : 1);
    }

    if (target >= 0) {
        while (static_cast<long long>(index_.size()) <= target &&
               !at_file_end_) {
            if (!extend_forward(error)) break;
        }
        if (static_cast<long long>(index_.size()) <= target) {
            out_of_range = true;
            return true;
        }
        out = index_.at(static_cast<std::size_t>(target));
        return true;
    }

    const std::size_t baseline = index_.size();
    const std::size_t need = static_cast<std::size_t>(-target);
    while (index_.size() - baseline < need && !at_file_start_) {
        if (!extend_backward(error)) break;
    }
    if (index_.size() - baseline < need) {
        out_of_range = true;
        return true;
    }
    const long long answer_index =
        target + static_cast<long long>(index_.size() - baseline);
    if (answer_index < 0) {
        out_of_range = true;
        return true;
    }
    out = index_.at(static_cast<std::size_t>(answer_index));
    return true;
}

EdgeCursorView::EdgeCursorView(std::unique_ptr<EdgeIndexSource> pos,
                               std::unique_ptr<EdgeIndexSource> neg)
    : pos_(std::move(pos)), neg_(std::move(neg)) {}

std::unique_ptr<EdgeCursorView> EdgeCursorView::create(
    npiFsdbFileHandle file, npiFsdbSigHandle clock, WaveEdge edge,
    EdgeSemantics semantics, std::string& error) {
    (void)error;
    if (edge == WaveEdge::Dual) {
        std::unique_ptr<EdgeIndexSource> pos(new EdgeIndexSource(
            file, clock, WaveEdge::Posedge, semantics));
        std::unique_ptr<EdgeIndexSource> neg(new EdgeIndexSource(
            file, clock, WaveEdge::Negedge, semantics));
        return std::unique_ptr<EdgeCursorView>(
            new EdgeCursorView(std::move(pos), std::move(neg)));
    }
    std::unique_ptr<EdgeIndexSource> single(
        new EdgeIndexSource(file, clock, edge, semantics));
    return std::unique_ptr<EdgeCursorView>(
        new EdgeCursorView(std::move(single), nullptr));
}

bool EdgeCursorView::previous(npiFsdbTime time, npiFsdbTime& out, bool& found,
                              std::string& error) {
    if (pos_ && !neg_) return pos_->previous(time, out, found, error);
    if (neg_ && !pos_) return neg_->previous(time, out, found, error);
    bool pos_found = false;
    bool neg_found = false;
    npiFsdbTime pos_time = 0;
    npiFsdbTime neg_time = 0;
    if (!pos_->previous(time, pos_time, pos_found, error)) return false;
    if (!neg_->previous(time, neg_time, neg_found, error)) return false;
    if (pos_found && (!neg_found || pos_time >= neg_time)) {
        out = pos_time;
        found = true;
    } else if (neg_found) {
        out = neg_time;
        found = true;
    } else {
        found = false;
    }
    return true;
}

bool EdgeCursorView::next(npiFsdbTime time, npiFsdbTime& out, bool& found,
                          std::string& error) {
    if (pos_ && !neg_) return pos_->next(time, out, found, error);
    if (neg_ && !pos_) return neg_->next(time, out, found, error);
    bool pos_found = false;
    bool neg_found = false;
    npiFsdbTime pos_time = 0;
    npiFsdbTime neg_time = 0;
    if (!pos_->next(time, pos_time, pos_found, error)) return false;
    if (!neg_->next(time, neg_time, neg_found, error)) return false;
    if (pos_found && (!neg_found || pos_time <= neg_time)) {
        out = pos_time;
        found = true;
    } else if (neg_found) {
        out = neg_time;
        found = true;
    } else {
        found = false;
    }
    return true;
}

bool EdgeCursorView::is_edge(npiFsdbTime time, bool& found, WaveEdge* actual,
                             std::string& error) {
    bool pos_found = false;
    bool neg_found = false;
    if (pos_ && !pos_->is_edge(time, pos_found, error)) return false;
    if (neg_ && !neg_->is_edge(time, neg_found, error)) return false;
    found = pos_found || neg_found;
    if (actual && found) {
        *actual = pos_found ? pos_->edge()
                            : (neg_ ? neg_->edge() : WaveEdge::Negedge);
    }
    return true;
}

bool EdgeCursorView::resolve_cycle(npiFsdbTime base, long long cycles,
                                   npiFsdbTime& out, bool& out_of_range,
                                   std::string& error) {
    out_of_range = false;
    if (pos_ && !neg_) {
        return pos_->resolve_cycle(base, cycles, out, out_of_range, error);
    }
    if (neg_ && !pos_) {
        return neg_->resolve_cycle(base, cycles, out, out_of_range, error);
    }
    if (!pos_ && !neg_) {
        out_of_range = true;
        return true;
    }
    if (cycles == 0) {
        bool on_edge = false;
        if (!is_edge(base, on_edge, nullptr, error)) return false;
        if (on_edge) {
            out = base;
            return true;
        }
        bool has_prev = false;
        npiFsdbTime prev_time = 0;
        if (!previous(base, prev_time, has_prev, error)) return false;
        if (!has_prev) {
            out_of_range = true;
            return true;
        }
        bool has_next = false;
        if (!next(base, out, has_next, error)) return false;
        if (!has_next) out_of_range = true;
        return true;
    }
    if (cycles > 0) {
        npiFsdbTime cursor = base;
        for (long long step = 0; step < cycles; ++step) {
            xdebug_core::request_deadline_checkpoint();
            if (cursor == std::numeric_limits<npiFsdbTime>::max()) {
                out_of_range = true;
                return true;
            }
            bool found = false;
            npiFsdbTime next_edge = 0;
            if (!next(cursor + 1, next_edge, found, error)) return false;
            if (!found) {
                out_of_range = true;
                return true;
            }
            cursor = next_edge;
        }
        out = cursor;
        return true;
    }
    npiFsdbTime cursor = base;
    for (long long step = 0; step > cycles; --step) {
        xdebug_core::request_deadline_checkpoint();
        bool found = false;
        npiFsdbTime prev_edge = 0;
        if (!previous(cursor, prev_edge, found, error)) return false;
        if (!found) {
            out_of_range = true;
            return true;
        }
        cursor = prev_edge;
    }
    out = cursor;
    return true;
}

bool EdgeIndexCache::Key::operator<(const Key& other) const {
    if (clock != other.clock) return clock < other.clock;
    if (edge != other.edge) return edge < other.edge;
    return semantics < other.semantics;
}

EdgeCursorView* EdgeIndexCache::get(npiFsdbFileHandle file,
                                    npiFsdbSigHandle clock,
                                    const std::string& clock_path,
                                    WaveEdge edge, EdgeSemantics semantics,
                                    std::string& error) {
    Key key;
    key.clock = clock_path;
    key.edge = static_cast<int>(edge);
    key.semantics = static_cast<int>(semantics);
    auto found = views_.find(key);
    if (found != views_.end()) return found->second.get();
    std::unique_ptr<EdgeCursorView> view =
        EdgeCursorView::create(file, clock, edge, semantics, error);
    EdgeCursorView* raw = view.get();
    views_[key] = std::move(view);
    return raw;
}

} // namespace xdebug_waveform
