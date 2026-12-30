#include "waveform/io/edge_index.h"
#include "waveform/io/offset.h"
#include "waveform/io/value_reader.h"

#include <cassert>
#include <string>

using namespace xdebug_waveform;

namespace {

EdgeIndex make_index(std::initializer_list<npiFsdbTime> times) {
    EdgeIndex index;
    for (npiFsdbTime time : times) index.append(time);
    return index;
}

void check_target(const EdgeIndex& index, npiFsdbTime base, long long cycles,
                  bool valid, bool before_first, long long target) {
    const CycleTarget result = resolve_cycle_target(index, base, cycles);
    assert(result.valid == valid);
    assert(result.before_first == before_first);
    if (valid) assert(result.index == target);
}

} // namespace

int main() {
    // Offset identity / canonical key.
    Offset none;
    assert(offset_is_identity(none));
    assert(offset_key(none) == "none");

    Offset cycle;
    cycle.clock = "top.clk";
    cycle.cycles = 2;
    assert(!offset_is_identity(cycle));
    assert(offset_key(cycle) == "cycle:top.clk:posedge:2");

    Offset negative = cycle;
    negative.cycles = -2;
    assert(offset_key(negative) == "cycle:top.clk:posedge:-2");

    Offset negative_edge = cycle;
    negative_edge.edge = WaveEdge::Negedge;
    assert(offset_key(negative_edge) == "cycle:top.clk:negedge:2");

    Offset time_offset;
    time_offset.unit = OffsetUnit::Time;
    time_offset.ticks = -5;
    assert(!offset_is_identity(time_offset));
    assert(offset_key(time_offset) == "time:-5");

    Offset zero_cycle;
    zero_cycle.cycles = 0;
    assert(offset_is_identity(zero_cycle));

    // Edge / semantics parsing.
    WaveEdge edge = WaveEdge::Dual;
    std::string error;
    assert(parse_wave_edge("POSEDGE", edge, error));
    assert(edge == WaveEdge::Posedge);
    assert(!parse_wave_edge("both", edge, error));
    error.clear();
    EdgeSemantics semantics = EdgeSemantics::Strict;
    assert(parse_edge_semantics("level1", semantics, error));
    assert(semantics == EdgeSemantics::Level1);
    assert(std::string(edge_semantics_text(semantics)) == "level1");
    assert(parse_edge_semantics("strict", semantics, error));
    assert(semantics == EdgeSemantics::Strict);

    // EdgeIndex binary search.
    EdgeIndex index = make_index({10, 20, 30});
    std::size_t position = 0;
    assert(index.index_at_or_before(25, position) && position == 1);
    assert(index.index_at_or_before(20, position) && position == 1);
    assert(index.index_at_or_before(10, position) && position == 0);
    assert(!index.index_at_or_before(5, position));
    assert(index.lower_bound(20, position) && position == 1);
    assert(index.lower_bound(11, position) && position == 1);
    assert(index.lower_bound(21, position) && position == 2);
    assert(!index.lower_bound(31, position));
    assert(index.upper_bound(20, position) && position == 2);
    assert(!index.upper_bound(30, position));
    assert(index.contains(20));
    assert(!index.contains(21));

    // Duplicate timestamps are dropped; prepend keeps ascending order.
    EdgeIndex duplicate = make_index({10, 10, 20});
    assert(duplicate.size() == 2);
    duplicate.prepend(20);
    assert(duplicate.size() == 2);
    duplicate.prepend(5);
    assert(duplicate.at(0) == 5);
    assert(duplicate.at(2) == 20);
    duplicate.clear();
    assert(duplicate.empty());
    assert(duplicate.size() == 0);
    duplicate.append(100);
    assert(duplicate.size() == 1 && duplicate.at(0) == 100);

    // @+/-Kcycle rank arithmetic.
    EdgeIndex edges = make_index({10, 20, 30, 40});
    check_target(edges, 30, 0, true, false, 2);
    check_target(edges, 30, 1, true, false, 3);
    check_target(edges, 30, -1, true, false, 1);
    check_target(edges, 25, 1, true, false, 2);
    check_target(edges, 25, -1, true, false, 1);
    check_target(edges, 25, -2, true, false, 0);
    check_target(edges, 5, 1, true, true, 0);
    check_target(edges, 5, -1, false, true, 0);
    check_target(edges, 45, -1, true, false, 3);
    check_target(edges, 45, 1, true, false, 4);

    EdgeIndex empty;
    CycleTarget empty_target = resolve_cycle_target(empty, 0, 1);
    assert(empty_target.valid);
    assert(empty_target.before_first);
    assert(empty_target.index == 0);
    empty_target = resolve_cycle_target(empty, 0, -1);
    assert(!empty_target.valid);
    assert(empty_target.before_first);

    // Cell status vocabulary is stable (it becomes a public response field).
    assert(std::string(SignalValueReader::status_text(CellStatus::Ok)) == "ok");
    assert(std::string(SignalValueReader::status_text(
               CellStatus::BeforeFirst)) == "before_first");
    assert(std::string(SignalValueReader::status_text(
               CellStatus::CycleOutOfRange)) == "cycle_out_of_range");

    return 0;
}
