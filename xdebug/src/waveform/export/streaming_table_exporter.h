#pragma once

#include "waveform/common/clock_sampling.h"
#include "npi_fsdb.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace xdebug_waveform {

enum class TableSampleKind {
    Raw,
    ClockEdge,
    Period
};

enum class TableFileFormat {
    Csv,
    Tsv
};

enum class TableValueFormat {
    Hex,
    Bin,
    Dec
};

enum class TableTimeUnit {
    Tick,
    Ps,
    Ns,
    Us
};

struct TableSignalColumn {
    std::string path;
    npiFsdbSigHandle handle = nullptr;
    int width = 0;
};

struct TableTimeScale {
    TableTimeUnit unit = TableTimeUnit::Tick;
    npiFsdbTime tick_fs = 0;
    bool exact_integer_fs = false;
    std::uint64_t mul = 1;
    std::uint64_t div = 1;
    int frac_digits = 0;
    std::string header_label = "time(tick)";
    std::string unit_suffix;
};

struct StreamingTableOptions {
    std::vector<TableSignalColumn> signals;
    npiFsdbTime begin = 0;
    npiFsdbTime end = 0;
    TableSampleKind sample_kind = TableSampleKind::Raw;
    ClockSampleSpec clock_spec;
    npiFsdbTime period_ticks = 0;
    TableFileFormat file_format = TableFileFormat::Csv;
    TableValueFormat value_format = TableValueFormat::Hex;
    TableTimeUnit time_unit = TableTimeUnit::Tick;
    bool skip_no_transition = false;
    std::int64_t max_rows = 1000000;
    bool preview_mode = false;
    std::int64_t line_limit = 20;
    std::string output_path;
};

struct StreamingTableResult {
    std::string time_column_header;
    std::uint64_t row_count = 0;
    std::uint64_t output_bytes = 0;
    bool truncated_by_max_rows = false;
    bool response_truncated = false;
    std::vector<std::vector<std::string> > preview_rows;
    std::string scan_engine;
};

// Pure helpers exposed for deterministic C++ unit testing.
void format_table_bin_value(const char* raw,
                            std::size_t len,
                            TableValueFormat format,
                            std::string& out);

TableTimeScale build_table_time_scale_from_fs(npiFsdbTime tick_fs,
                                              bool exact_integer_fs,
                                              TableTimeUnit unit);

void format_table_time_fast(npiFsdbTime tick,
                            const TableTimeScale& scale,
                            npiFsdbFileHandle fsdb_fallback,
                            std::string& out);

void csv_append_field(std::string& dst,
                      const char* data,
                      std::size_t len,
                      char sep);

// High-performance streaming CSV/TSV waveform table exporter.
// Uses atomic artifact publishing for file outputs and O(N_signals) memory.
bool export_streaming_table(npiFsdbFileHandle fsdb,
                            const StreamingTableOptions& options,
                            StreamingTableResult& result,
                            std::string& error);

} // namespace xdebug_waveform
