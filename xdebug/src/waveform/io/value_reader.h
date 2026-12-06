#pragma once

#include "cursor_pool.h"
#include "edge_index.h"
#include "offset.h"
#include "signal_handles.h"

#include "npi_fsdb.h"

#include <functional>
#include <string>
#include <vector>

namespace xdebug_waveform {

// One signal to read plus the per-entry offset that resolves its read time.
struct ReaderEntry {
    std::string key;
    std::string path;
    Offset offset;
};

enum class ReadMode {
    Current,
    Before
};

enum class CellStatus {
    Ok,
    BeforeFirst,
    SignalNotFound,
    AggregateRoot,
    MissingValue,
    UnsupportedFormat,
    CycleOutOfRange
};

struct ReaderCell {
    std::string key;
    CellStatus status = CellStatus::MissingValue;
    std::string raw;
    char radix = 'b';
    npiFsdbTime origin_time = 0;   // read time r
    npiFsdbTime value_time = 0;    // last value-change time c
    bool has_value_time = false;
    bool clamped = false;
};

struct ReaderRow {
    npiFsdbTime time = 0;  // anchor time t
    std::vector<ReaderCell> cells;
};

// One FSDB time-step group emitted by scan_changes(): `before` holds the
// values at the start of the group, `after` the values after every change at
// that timestamp.  Scanners use both to preserve before/after sample points.
struct ReaderScanRow {
    npiFsdbTime time = 0;
    std::vector<ReaderCell> before;
    std::vector<ReaderCell> after;
    // Entry indices whose value changed at this timestamp, in FSDB emission
    // order.  Duplicate entries sharing one handle contribute their first slot.
    std::vector<std::size_t> changed_indices;
};

// Facade over FSDB value reading.  Owns one signal-handle cache, one cursor
// pool keyed by (path, offset) and one edge-index cache.  A reader is scoped to
// a single request; it never caches values and never crosses sessions.
class SignalValueReader {
public:
    SignalValueReader(npiFsdbFileHandle file, npiFsdbValType default_format);

    npiFsdbFileHandle file() const { return file_; }
    npiFsdbTime file_min() const { return file_min_; }
    npiFsdbTime file_max() const { return file_max_; }

    // Force the first lazy decompression read once per request.
    bool warm_up(const ReaderEntry& entry, std::string& error);

    bool read_one(const ReaderEntry& entry, npiFsdbTime anchor, ReadMode mode,
                  ReaderCell& out, std::string& error);
    bool read_row(npiFsdbTime anchor, const std::vector<ReaderEntry>& entries,
                  ReadMode mode, ReaderRow& out, std::string& error);

    // Single-shot initial values for range scanners.  Uses the NPI vector read
    // so it stays reliable even after another VCT walked the same signal to the
    // end of the file (goto_time(0) can then fail).  Cells carry raw values and
    // a radix; status is Ok when the vector read succeeded.
    bool read_initial_values(const std::vector<ReaderEntry>& entries,
                             npiFsdbTime time, npiFsdbValType format,
                             std::vector<ReaderCell>& out, std::string& error);
    // Emit one row per union value-change anchor in [begin, end].  Offsets move
    // the read time; the anchor grid itself stays unshifted.
    bool stream(const std::vector<ReaderEntry>& entries, npiFsdbTime begin,
                npiFsdbTime end,
                const std::function<bool(const ReaderRow&)>& on_row,
                std::string& error);

    // Single-pass change scanner over the union of `entries`.  Uses one
    // TimeBasedVcIter and emits one row per FSDB time-step group with both the
    // group-start (`before`) and group-end (`after`) values.  This keeps range
    // scanners O(groups) NPI calls instead of O(groups * signals).
    bool scan_changes(
        const std::vector<ReaderEntry>& entries, npiFsdbTime begin,
        npiFsdbTime end, npiFsdbValType format,
        const std::function<bool(const ReaderScanRow&)>& on_row,
        std::string& error,
        const std::vector<ReaderCell>* initial = nullptr);

    // Shared edge materializers for the clock-sampling columns and @+/-Kcycle.
    bool edge_view(const std::string& clock, WaveEdge edge,
                   EdgeSemantics semantics, EdgeCursorView*& view,
                   std::string& error);
    // Resolve r = R(t, offset).  `status` carries out-of-range outcomes.
    bool resolve_read_time(const Offset& offset, npiFsdbTime anchor,
                           npiFsdbTime& read_time, bool& clamped,
                           CellStatus& status, std::string& error);

    const ReaderStats& stats() const { return cursors_.stats(); }
    CursorPool& cursors() { return cursors_; }
    SignalHandles& handles() { return handles_; }

    static bool status_ok(CellStatus status) { return status == CellStatus::Ok; }
    static const char* status_text(CellStatus status);

private:
    bool read_at(const ReaderEntry& entry, npiFsdbTime read_time,
                 ReadMode mode, ReaderCell& out, std::string& error);

    npiFsdbFileHandle file_ = nullptr;
    npiFsdbValType default_format_ = npiFsdbBinStrVal;
    npiFsdbTime file_min_ = 0;
    npiFsdbTime file_max_ = 0;
    SignalHandles handles_;
    CursorPool cursors_;
    EdgeIndexCache edges_;
};

} // namespace xdebug_waveform
