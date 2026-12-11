#pragma once

#include "npi_fsdb.h"

#include <string>

namespace xdebug_waveform {

// Reference edge used by per-signal time offsets.  This is intentionally
// independent from clock-sampling edges: an offset names the clock edge whose
// rank is counted, and never changes the anchor time axis.
enum class WaveEdge {
    Posedge,
    Negedge,
    Dual
};

const char* wave_edge_text(WaveEdge edge);
bool parse_wave_edge(const std::string& text, WaveEdge& edge, std::string& error);

enum class OffsetUnit {
    Cycle,
    Time
};

// Structured per-signal time offset.  `cycles` is only meaningful for
// OffsetUnit::Cycle; `ticks` is only meaningful for OffsetUnit::Time and is a
// signed delta in the FSDB time unit.
struct Offset {
    OffsetUnit unit = OffsetUnit::Cycle;
    long long cycles = 0;
    long long ticks = 0;
    std::string clock;
    WaveEdge edge = WaveEdge::Posedge;
    std::string duration_text;
};

bool offset_is_identity(const Offset& offset);

// Canonical per-(path, offset) cursor key.  Two offsets that resolve to the
// same read time share the key so a single cursor can be reused.
std::string offset_key(const Offset& offset);

} // namespace xdebug_waveform
