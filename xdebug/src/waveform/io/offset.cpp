#include "offset.h"

#include <cctype>

namespace xdebug_waveform {

const char* wave_edge_text(WaveEdge edge) {
    switch (edge) {
    case WaveEdge::Posedge: return "posedge";
    case WaveEdge::Negedge: return "negedge";
    case WaveEdge::Dual: return "dual";
    }
    return "posedge";
}

bool parse_wave_edge(const std::string& text, WaveEdge& edge, std::string& error) {
    std::string value;
    value.reserve(text.size());
    for (char c : text) {
        value.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    if (value.empty() || value == "posedge") {
        edge = WaveEdge::Posedge;
        return true;
    }
    if (value == "negedge") {
        edge = WaveEdge::Negedge;
        return true;
    }
    if (value == "dual") {
        edge = WaveEdge::Dual;
        return true;
    }
    error = "invalid edge: " + text + "; expected posedge, negedge, or dual";
    return false;
}

bool offset_is_identity(const Offset& offset) {
    if (offset.unit == OffsetUnit::Cycle) return offset.cycles == 0;
    return offset.ticks == 0;
}

std::string offset_key(const Offset& offset) {
    if (offset_is_identity(offset)) return "none";
    if (offset.unit == OffsetUnit::Cycle) {
        std::string key = "cycle:";
        key += offset.clock;
        key += ':';
        key += wave_edge_text(offset.edge);
        key += ':';
        key += std::to_string(offset.cycles);
        return key;
    }
    std::string key = "time:";
    key += std::to_string(offset.ticks);
    return key;
}

} // namespace xdebug_waveform
