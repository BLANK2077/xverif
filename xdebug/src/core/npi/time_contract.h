#pragma once

#include "npi_fsdb.h"
#include "npi_L1.h"

#include <string>
#include <utility>

namespace xdebug_core {

struct TimeParseOptions {
    bool allow_max = false;
    bool use_fsdb_max = false;
    bool allow_negative = false;
    std::string default_unit = "ns";
};

enum class TimeRenderUnit {
    Ns,
    Ps,
    Us,
    Auto
};

struct TimeRenderOptions {
    TimeRenderUnit unit = TimeRenderUnit::Ns;
};

class ScopedTimeRenderOptions {
public:
    explicit ScopedTimeRenderOptions(const TimeRenderOptions& options);
    ~ScopedTimeRenderOptions();
    ScopedTimeRenderOptions(const ScopedTimeRenderOptions&) = delete;
    ScopedTimeRenderOptions& operator=(const ScopedTimeRenderOptions&) = delete;

private:
    TimeRenderOptions previous_;
};

bool parse_time_render_unit(const std::string& text,
                            TimeRenderUnit& unit,
                            std::string& error);

bool parse_time(npiFsdbFileHandle fsdb,
                const std::string& text,
                const TimeParseOptions& options,
                npiFsdbTime& out_time,
                std::string& error);

bool has_explicit_time_unit(const std::string& text);

bool convert_time(npiFsdbFileHandle fsdb,
                  double value,
                  const std::string& unit,
                  npiFsdbTime& out_time,
                  std::string& error);

bool duration_meets_minimum_fs(npiFsdbFileHandle fsdb, npiFsdbTime ticks,
                               npiFsdbTime minimum_fs, bool& meets_minimum);

// decimal_fs is empty when integer_fs represents the exact scale.
bool exact_tick_femtoseconds(npiFsdbFileHandle fsdb, npiFsdbTime& integer_fs, std::string& decimal_fs);

bool format_time_in_unit(npiFsdbFileHandle fsdb,
                         npiFsdbTime time,
                         const std::string& unit,
                         std::string& out,
                         std::string& error);

std::string format_time(npiFsdbFileHandle fsdb, npiFsdbTime time);
std::string format_duration(npiFsdbFileHandle fsdb, npiFsdbTime duration);
std::pair<std::string, std::string> format_time_range(npiFsdbFileHandle fsdb,
                                                       npiFsdbTime begin,
                                                       npiFsdbTime end);

}  // namespace xdebug_core
