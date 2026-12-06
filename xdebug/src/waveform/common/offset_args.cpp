#include "offset_args.h"

#include "time_spec.h"

#include "core/npi/time_contract.h"

#include <cmath>
#include <cstddef>
#include <limits>
#include <set>

namespace xdebug_waveform {
namespace {

constexpr long long kMaxCycleOffset = 512;

bool reject_unknown_keys(const OffsetJson& raw,
                         const std::set<std::string>& allowed,
                         std::string& error) {
    for (auto it = raw.begin(); it != raw.end(); ++it) {
        if (allowed.count(it.key()) != 0) continue;
        error = "unknown offset field: " + it.key() +
                "; expected one of unit, cycles, duration, clock, edge";
        return false;
    }
    return true;
}

bool json_nonempty_string(const OffsetJson& raw, const char* key,
                          std::string& out) {
    auto it = raw.find(key);
    if (it == raw.end() || !it->is_string()) return false;
    out = it->get<std::string>();
    return !out.empty();
}

} // namespace

bool parse_offset_object(npiFsdbFileHandle fsdb, const OffsetJson& raw,
                         Offset& out, std::string& error) {
    if (!raw.is_object()) {
        error = "offset must be an object";
        return false;
    }
    if (!reject_unknown_keys(
            raw, {"unit", "cycles", "duration", "clock", "edge"}, error)) {
        return false;
    }

    out = Offset();
    std::string unit = "cycle";
    if (raw.contains("unit")) {
        if (!raw["unit"].is_string() ||
            raw["unit"].get<std::string>().empty()) {
            error = "offset.unit must be cycle or time";
            return false;
        }
        unit = raw["unit"].get<std::string>();
    }

    if (unit == "cycle") {
        if (raw.contains("duration")) {
            error = "unit=cycle must not carry duration; "
                    "expected cycles + clock + edge";
            return false;
        }
        if (!raw.contains("cycles") || !raw["cycles"].is_number_integer()) {
            error = "unit=cycle requires integer cycles within [-512, 512]";
            return false;
        }
        const long long cycles = raw["cycles"].get<long long>();
        if (cycles > kMaxCycleOffset || cycles < -kMaxCycleOffset) {
            error = "cycle offset exceeds the supported guard; "
                    "expected integer cycles within [-512, 512]";
            return false;
        }
        if (!json_nonempty_string(raw, "clock", out.clock)) {
            error = "unit=cycle requires a non-empty clock path";
            return false;
        }
        out.unit = OffsetUnit::Cycle;
        out.cycles = cycles;
        std::string edge_text = "posedge";
        if (raw.contains("edge")) {
            if (!raw["edge"].is_string() ||
                raw["edge"].get<std::string>().empty()) {
                error = "offset.edge must be posedge, negedge, or dual";
                return false;
            }
            edge_text = raw["edge"].get<std::string>();
        }
        std::string edge_error;
        if (!parse_wave_edge(edge_text, out.edge, edge_error)) {
            error = edge_error;
            return false;
        }
        return true;
    }

    if (unit != "time") {
        error = "offset.unit must be cycle or time";
        return false;
    }
    if (raw.contains("cycles") || raw.contains("clock") ||
        raw.contains("edge")) {
        error = "unit=time must not carry cycles, clock, or edge; "
                "expected duration only";
        return false;
    }
    std::string duration;
    if (!json_nonempty_string(raw, "duration", duration)) {
        error = "unit=time requires a non-empty duration string";
        return false;
    }
    DurationSpec parsed;
    std::string duration_error;
    if (!parse_duration_spec(duration, parsed, duration_error)) {
        error = duration_error;
        return false;
    }
    if (parsed.cycle) {
        error = "offset.duration must be an absolute time duration; "
                "use unit=cycle with clock for cycle offsets";
        return false;
    }
    if (!std::isfinite(parsed.value)) {
        error = "offset duration is not finite";
        return false;
    }
    const bool negative = parsed.value < 0;
    npiFsdbTime converted = 0;
    std::string convert_error;
    if (!xdebug_core::convert_time(fsdb, std::fabs(parsed.value), parsed.unit,
                                   converted, convert_error)) {
        error = convert_error;
        return false;
    }
    const unsigned long long max_ticks = static_cast<unsigned long long>(
        std::numeric_limits<long long>::max() / 2);
    if (converted > max_ticks) {
        error = "offset duration is out of range";
        return false;
    }
    out.unit = OffsetUnit::Time;
    out.ticks = negative ? -static_cast<long long>(converted)
                         : static_cast<long long>(converted);
    out.duration_text = duration;
    return true;
}

OffsetJson offset_echo_json(const Offset& offset, bool has_clock_context) {
    if (offset.unit == OffsetUnit::Cycle) {
        return OffsetJson{{"unit", "cycle"},
                          {"cycles", offset.cycles},
                          {"clock", offset.clock},
                          {"edge", wave_edge_text(offset.edge)}};
    }
    OffsetJson out = {{"unit", "time"},
                      {"duration", offset.duration_text}};
    if (has_clock_context) {
        out["discouraged"] = true;
        out["suggestion"] = "prefer cycle offset with an explicit clock";
    }
    return out;
}

} // namespace xdebug_waveform
