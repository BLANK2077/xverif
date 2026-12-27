#include "time_contract.h"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <sstream>
#include <strings.h>

namespace xdebug_core {
namespace {

constexpr npiFsdbTime kMaxSentinel = 0xFFFFFFFFFFFFFFFFULL;
thread_local TimeRenderOptions g_render_options;

std::string trim(const std::string& s) {
    size_t begin = 0;
    while (begin < s.size() && std::isspace(static_cast<unsigned char>(s[begin]))) ++begin;
    size_t end = s.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(begin, end - begin);
}

// Decimal exponent relative to a picosecond.
bool unit_exponent(const std::string& unit, int& exponent) {
    if (unit == "ms") { exponent = 9; return true; }
    if (unit == "us") { exponent = 6; return true; }
    if (unit == "ns") { exponent = 3; return true; }
    if (unit == "ps") { exponent = 0; return true; }
    if (unit == "fs") { exponent = -3; return true; }
    return false;
}

std::string normalize_unit(std::string unit) {
    unit = trim(unit);
    for (char& c : unit) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (unit == "m") return "ms";
    if (unit == "u") return "us";
    if (unit == "n") return "ns";
    if (unit == "p") return "ps";
    if (unit == "f") return "fs";
    return unit;
}

std::string fsdb_time_scale(npiFsdbFileHandle fsdb) {
    const char* scale = fsdb ? npi_fsdb_time_scale_unit(fsdb) : nullptr;
    return scale ? scale : "unknown";
}

// A nonnegative decimal is digits * 10^exponent. Removing trailing zeroes
// makes unit changes and exact integrality checks independent of floating point.
struct Decimal {
    std::string digits;
    long exponent;

    long point() const { return static_cast<long>(digits.size()) + exponent; }

    bool operator<(const Decimal& other) const {
        if (digits == "0" || other.digits == "0") return digits == "0" && other.digits != "0";
        if (point() != other.point()) return point() < other.point();
        return digits < other.digits;
    }

    void normalize() {
        const size_t first = digits.find_first_not_of('0');
        if (first == std::string::npos) {
            digits = "0";
            exponent = 0;
            return;
        }
        const size_t last = digits.find_last_not_of('0');
        exponent += static_cast<long>(digits.size() - 1 - last);
        if (first != 0 || last + 1 != digits.size()) digits = digits.substr(first, last - first + 1);
    }
};

// strtod has already checked the complete numeric token and its range.
Decimal decimal_token(std::string number, double value) {
    if (value == 0) return {"0", 0};
    if (number[0] == '+') number.erase(0, 1);
    if (number.compare(0, 2, "0x") == 0 || number.compare(0, 2, "0X") == 0) {
        // Preserve strtod's hexadecimal syntax and binary64 value. A finite
        // binary fraction terminates in at most digits - exponent decimal places.
        int exponent = 0;
        std::frexp(value, &exponent);
        std::ostringstream text;
        const int places = std::max(0, std::numeric_limits<double>::digits - exponent);
        text << std::fixed << std::setprecision(places) << value;
        number = text.str();
    }
    const size_t e = number.find_first_of("eE");
    const long power = e == std::string::npos ? 0 : std::strtol(number.c_str() + e + 1, nullptr, 10);
    if (e != std::string::npos) number.resize(e);
    Decimal result{std::move(number), power};
    const size_t point = result.digits.find('.');
    if (point != std::string::npos) {
        result.exponent -= static_cast<long>(result.digits.size() - point - 1);
        result.digits.erase(point, 1);
    }
    result.normalize();
    return result;
}

bool tick_in_ps(npiFsdbFileHandle fsdb, Decimal& tick) {
    if (!fsdb) {
        tick = {"1", 0};
        return true;
    }
    const char* raw_scale = npi_fsdb_time_scale_unit(fsdb);
    if (!raw_scale || !*raw_scale) return false;
    thread_local std::string cached_scale;
    thread_local Decimal cached_tick;
    thread_local bool cached_valid = false;
    if (cached_valid && cached_scale == raw_scale) {
        tick = cached_tick;
        return true;
    }
    const std::string scale(raw_scale);
    char* unit = nullptr;
    const double value = std::strtod(scale.c_str(), &unit);
    if (value <= 0 || !std::isfinite(value)) return false;
    int exponent;
    // The SDK also recognizes seconds and attoseconds for a file's own scale.
    const std::string suffix = normalize_unit(unit);
    if (suffix == "s") exponent = 12;
    else if (suffix == "as" || suffix == "a") exponent = -6;
    else if (!unit_exponent(suffix, exponent)) return false;
    tick = decimal_token(scale.substr(0, unit - scale.c_str()), value);
    tick.exponent += exponent;
    cached_scale = scale;
    cached_tick = tick;
    cached_valid = true;
    return true;
}

// factor is at most 10 * UINT64_MAX + 5 (a half-tick boundary).
Decimal scaled_by(Decimal value, unsigned __int128 factor) {
    if (value.digits == "1" && factor <= kMaxSentinel) {
        value.digits = std::to_string(static_cast<npiFsdbTime>(factor));
    } else {
        unsigned __int128 carry = 0;
        for (auto i = value.digits.rbegin(); i != value.digits.rend(); ++i) {
            carry += (*i - '0') * factor;
            *i = '0' + carry % 10;
            carry /= 10;
        }
        std::string prefix;
        while (carry) {
            prefix.push_back('0' + carry % 10);
            carry /= 10;
        }
        value.digits.insert(value.digits.begin(), prefix.rbegin(), prefix.rend());
    }
    value.normalize();
    return value;
}

bool rounded_ticks(Decimal value, const Decimal& tick, npiFsdbTime& result) {
    if (value.digits == "0") {
        result = 0;
        return true;
    }
    value.exponent -= tick.exponent;
    if (tick.digits == "1") {
        // All standard HDL scales reduce to moving the decimal point.
        const long point = value.point();
        if (point > 20) return false;
        npiFsdbTime whole = 0;
        const long length = static_cast<long>(value.digits.size());
        for (long i = 0; i < point; ++i) {
            const unsigned digit = i < length ? value.digits[i] - '0' : 0;
            if (whole > (kMaxSentinel - digit) / 10) return false;
            whole = whole * 10 + digit;
        }
        const bool up = point >= 0 && point < length && value.digits[point] >= '5';
        if (up && whole == kMaxSentinel) return false;
        result = whole + up;
        return true;
    }
    // For a non-power-of-ten scale compare with (n + 1/2) * tick exactly.
    // After checking for overflow, the search takes at most 64 comparisons.
    auto below_midpoint = [&](npiFsdbTime n) {
        Decimal midpoint = scaled_by({tick.digits, -1}, static_cast<unsigned __int128>(n) * 10 + 5);
        return value < midpoint;
    };
    if (!below_midpoint(kMaxSentinel)) return false;
    npiFsdbTime low = 0, high = kMaxSentinel;
    while (low < high) {
        const npiFsdbTime mid = low + (high - low) / 2;
        if (below_midpoint(mid)) high = mid;
        else low = mid + 1;
    }
    result = low;
    return true;
}

std::string decimal_text(const Decimal& value) {
    const std::string& digits = value.digits;
    if (digits == "0") return digits;
    if (value.exponent >= 0) return digits + std::string(value.exponent, '0');
    const long point = value.point();
    if (point <= -4 || point > 15) {
        // Preserve defaultfloat's scientific notation, retaining every digit.
        const long power = point - 1;
        std::ostringstream text;
        text << digits[0];
        if (digits.size() > 1) text << '.' << digits.substr(1);
        text << (power < 0 ? "e-" : "e+") << std::setw(2) << std::setfill('0') << std::abs(power);
        return text.str();
    }
    if (point <= 0) return "0." + std::string(-point, '0') + digits;
    return digits.substr(0, point) + "." + digits.substr(point);
}

bool convert_without_fsdb(double value,
                          const std::string& unit,
                          npiFsdbTime& out_time,
                          std::string& error) {
    int exponent;
    if (!unit_exponent(unit, exponent)) {
        error = "unsupported unit, expected ms/us/ns/ps/fs";
        return false;
    }
    double converted = value * std::pow(10.0, exponent);
    if (!std::isfinite(converted) || converted < 0) {
        error = "invalid converted time";
        return false;
    }
    out_time = static_cast<npiFsdbTime>(std::llround(converted));
    return true;
}

bool format_in_unit_with_tick(npiFsdbFileHandle fsdb,
                              const Decimal& base_tick,
                              npiFsdbTime t,
                              const char* unit,
                              std::string& out) {
    if (t == kMaxSentinel) {
        out = "max";
        return true;
    }
    int exponent;
    if (!unit_exponent(unit, exponent)) return false;
    // Without a file the existing formatter provides ps, ns and us.
    if (!fsdb && (exponent < 0 || exponent > 6)) return false;
    Decimal tick = base_tick;
    tick.exponent -= exponent;
    out = decimal_text(scaled_by(tick, t)) + unit;
    return true;
}

bool format_in_unit(npiFsdbFileHandle fsdb, npiFsdbTime t, const char* unit, std::string& out) {
    if (t == kMaxSentinel) {
        out = "max";
        return true;
    }
    Decimal tick;
    if (!tick_in_ps(fsdb, tick)) return false;
    return format_in_unit_with_tick(fsdb, tick, t, unit, out);
}

bool is_integral_in_unit(npiFsdbFileHandle fsdb, npiFsdbTime t, const char* unit) {
    if (t == kMaxSentinel || t == 0) return true;
    Decimal tick;
    int exponent;
    return unit_exponent(unit, exponent) && tick_in_ps(fsdb, tick) &&
           scaled_by(tick, t).exponent >= exponent;
}

std::string format_time_unit(npiFsdbFileHandle fsdb, npiFsdbTime t, const char* unit) {
    std::string out;
    if (format_in_unit(fsdb, t, unit, out)) return out;
    if (format_in_unit(fsdb, t, "ps", out)) return out;
    return std::to_string(t) + "ps";
}

std::string format_time_auto(npiFsdbFileHandle fsdb, npiFsdbTime time) {
    if (time == kMaxSentinel) return "max";
    Decimal tick;
    if (!tick_in_ps(fsdb, tick)) return std::to_string(time) + "ps";
    if (time) {
        const Decimal scaled = scaled_by(tick, time);
        if (scaled.exponent >= 6) {
            Decimal out_val = scaled;
            out_val.exponent -= 6;
            return decimal_text(out_val) + "us";
        }
        if (scaled.exponent >= 3) {
            Decimal out_val = scaled;
            out_val.exponent -= 3;
            return decimal_text(out_val) + "ns";
        }
        return decimal_text(scaled) + "ps";
    }
    return "0ps";
}

const char* render_unit_text(TimeRenderUnit unit) {
    switch (unit) {
    case TimeRenderUnit::Ps: return "ps";
    case TimeRenderUnit::Us: return "us";
    case TimeRenderUnit::Ns:
    case TimeRenderUnit::Auto:
        break;
    }
    return "ns";
}

}  // namespace

ScopedTimeRenderOptions::ScopedTimeRenderOptions(const TimeRenderOptions& options)
    : previous_(g_render_options) {
    g_render_options = options;
}

ScopedTimeRenderOptions::~ScopedTimeRenderOptions() {
    g_render_options = previous_;
}

bool parse_time_render_unit(const std::string& text,
                            TimeRenderUnit& unit,
                            std::string& error) {
    if (text == "ns") {
        unit = TimeRenderUnit::Ns;
        return true;
    }
    if (text == "ps") {
        unit = TimeRenderUnit::Ps;
        return true;
    }
    if (text == "us") {
        unit = TimeRenderUnit::Us;
        return true;
    }
    if (text == "auto") {
        unit = TimeRenderUnit::Auto;
        return true;
    }
    error = "TIME_UNIT_INVALID: args.render_time_unit must be ns, ps, us, or auto";
    return false;
}

bool convert_time(npiFsdbFileHandle fsdb,
                  double value,
                  const std::string& unit_text,
                  npiFsdbTime& out_time,
                  std::string& error) {
    std::string unit = normalize_unit(unit_text);
    int exponent;
    if (!unit_exponent(unit, exponent)) {
        error = "unsupported unit, expected ms/us/ns/ps/fs";
        return false;
    }
    if (!std::isfinite(value) || value < 0) {
        error = "negative or non-finite time is not allowed";
        return false;
    }
    if (fsdb) {
        if (!npi_fsdb_convert_time_in(fsdb, value, unit.c_str(), out_time)) {
            error = "failed to convert time for FSDB scale " + fsdb_time_scale(fsdb);
            return false;
        }
        return true;
    }
    return convert_without_fsdb(value, unit, out_time, error);
}

bool duration_meets_minimum_fs(npiFsdbFileHandle fsdb, npiFsdbTime ticks,
                               npiFsdbTime minimum_fs, bool& meets_minimum) {
    Decimal tick;
    if (!tick_in_ps(fsdb, tick)) return false;
    tick.exponent += 3;
    Decimal minimum{std::to_string(minimum_fs), 0};
    minimum.normalize();
    meets_minimum = !(scaled_by(tick, ticks) < minimum);
    return true;
}

bool exact_tick_femtoseconds(npiFsdbFileHandle fsdb, npiFsdbTime& integer_fs, std::string& decimal_fs) {
    Decimal tick;
    if (!tick_in_ps(fsdb, tick)) return false;
    tick.exponent += 3;
    decimal_fs.clear();
    if (tick.exponent >= 0 && rounded_ticks(tick, {"1", 0}, integer_fs)) return true;
    decimal_fs = decimal_text(tick);
    return true;
}

bool format_time_in_unit(npiFsdbFileHandle fsdb,
                         npiFsdbTime time,
                         const std::string& unit_text,
                         std::string& out,
                         std::string& error) {
    std::string unit = normalize_unit(unit_text);
    int exponent;
    if (!unit_exponent(unit, exponent)) {
        error = "unsupported unit, expected ms/us/ns/ps/fs";
        return false;
    }
    if (time == kMaxSentinel) {
        error = "max time cannot be formatted in a concrete unit";
        return false;
    }
    if (!format_in_unit(fsdb, time, unit.c_str(), out)) {
        error = "failed to format time in " + unit + " for FSDB scale " + fsdb_time_scale(fsdb);
        return false;
    }
    return true;
}

bool parse_time(npiFsdbFileHandle fsdb,
                const std::string& text,
                const TimeParseOptions& options,
                npiFsdbTime& out_time,
                std::string& error) {
    std::string source = trim(text);
    if (source.empty()) {
        error = "Invalid time: empty";
        return false;
    }
    if (options.allow_max &&
        (strcasecmp(source.c_str(), "max") == 0 || strcasecmp(source.c_str(), "inf") == 0)) {
        if (options.use_fsdb_max && fsdb) {
            if (!npi_fsdb_max_time(fsdb, &out_time)) {
                error = "failed to read FSDB max time";
                return false;
            }
        } else {
            out_time = kMaxSentinel;
        }
        return true;
    }
    if (!options.allow_negative && source[0] == '-') {
        error = "Invalid time '" + source + "': negative time is not allowed";
        return false;
    }

    char* end = nullptr;
    errno = 0;
    double value = std::strtod(source.c_str(), &end);
    if (errno != 0 || end == source.c_str() || !std::isfinite(value)) {
        error = "Invalid time '" + source + "'";
        return false;
    }
    const size_t numeric_length = end - source.c_str();
    while (*end && std::isspace(static_cast<unsigned char>(*end))) ++end;
    std::string unit = *end ? std::string(end) : options.default_unit;
    unit = normalize_unit(unit);
    if (unit.empty()) unit = "ns";

    int exponent;
    Decimal tick;
    auto invalid = [&](const std::string& reason) {
        error = "Invalid time '" + source + "': " + reason;
        return false;
    };
    if (!unit_exponent(unit, exponent)) return invalid("unsupported unit, expected ms/us/ns/ps/fs");
    if (value < 0) return invalid("negative or non-finite time is not allowed");
    if (!tick_in_ps(fsdb, tick)) return invalid("failed to convert time for FSDB scale " + fsdb_time_scale(fsdb));
    Decimal requested = decimal_token(source.substr(0, numeric_length), value);
    requested.exponent += exponent;
    if (!rounded_ticks(std::move(requested), tick, out_time)) return invalid("time exceeds uint64 tick range");
    return true;
}

bool has_explicit_time_unit(const std::string& text) {
    std::string source = trim(text);
    char* end = nullptr;
    (void)std::strtod(source.c_str(), &end);
    if (end == source.c_str()) return false;
    while (*end && std::isspace(static_cast<unsigned char>(*end))) ++end;
    return *end != '\0';
}

std::string format_time(npiFsdbFileHandle fsdb, npiFsdbTime time) {
    if (time == kMaxSentinel) return "max";
    if (g_render_options.unit == TimeRenderUnit::Auto) {
        return format_time_auto(fsdb, time);
    }
    return format_time_unit(fsdb, time, render_unit_text(g_render_options.unit));
}

std::string format_duration(npiFsdbFileHandle fsdb, npiFsdbTime duration) {
    return format_time(fsdb, duration);
}

std::pair<std::string, std::string> format_time_range(npiFsdbFileHandle fsdb,
                                                       npiFsdbTime begin,
                                                       npiFsdbTime end) {
    const char* units[] = {"us", "ns", "ps"};
    if (g_render_options.unit != TimeRenderUnit::Auto) {
        return std::make_pair(format_time_unit(fsdb, begin, render_unit_text(g_render_options.unit)),
                              format_time_unit(fsdb, end, render_unit_text(g_render_options.unit)));
    }
    for (const char* unit : units) {
        if (is_integral_in_unit(fsdb, begin, unit) && is_integral_in_unit(fsdb, end, unit)) {
            return std::make_pair(format_time_unit(fsdb, begin, unit),
                                  format_time_unit(fsdb, end, unit));
        }
    }
    return std::make_pair(format_time(fsdb, begin), format_time(fsdb, end));
}

}  // namespace xdebug_core
