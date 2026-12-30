#pragma once

#include "fsdb_scan_utils.h"
#include "offset.h"

#include "npi_fsdb.h"

#include <cstddef>
#include <map>
#include <memory>
#include <string>

namespace xdebug_waveform {

// Per-reader read-path counters.  They are internal evidence used by unit
// tests; they are never exposed through the public action response.
struct ReaderStats {
    std::size_t reads = 0;
    std::size_t seeks = 0;
    std::size_t advances = 0;
    std::size_t rollbacks = 0;
    std::size_t cycle_resolutions = 0;
    std::size_t edge_extensions = 0;
};

// One VCT positioned on the value current at the read time.  The pool creates
// one cursor per (path, offset_key).
class OffsetCursor {
public:
    OffsetCursor(npiFsdbSigHandle handle, std::string path, ReaderStats* stats);

    bool valid() const { return vct_.valid(); }
    const std::string& path() const { return path_; }

    // Force the first lazy decompression read and cache the first change time.
    bool prime(npiFsdbTime file_min, std::string& error);
    bool first_change_time(npiFsdbTime& out, bool& found);
    bool read_at(npiFsdbTime file_min, npiFsdbTime time, bool strictly_before,
                 bool& before_first, std::string& raw, char& radix,
                 npiFsdbTime& value_time, bool& has_value_time,
                 std::string& error);

private:
    bool probe_first_change(std::string& error);
    bool seek(npiFsdbTime time, std::string& error);
    bool advance(npiFsdbTime time, std::string& error);
    bool resolve_value_format();
    bool read_current_value(std::string& raw, char& radix);

    VctHandle vct_;
    std::string path_;
    ReaderStats* stats_ = nullptr;
    bool primed_ = false;
    bool has_position_ = false;
    bool at_eof_ = false;
    npiFsdbTime position_time_ = 0;
    bool first_time_known_ = false;
    bool first_time_found_ = false;
    npiFsdbTime first_change_time_ = 0;
    bool format_resolved_ = false;
    npiFsdbValType read_format_ = npiFsdbBinStrVal;
    char radix_ = 'b';
};

class CursorPool {
public:
    CursorPool() = default;

    OffsetCursor& get(const std::string& path, const Offset& offset,
                      npiFsdbSigHandle handle);
    ReaderStats& stats() { return stats_; }
    const ReaderStats& stats() const { return stats_; }

private:
    struct Key {
        std::string path;
        std::string offset_key;
        bool operator<(const Key& other) const;
    };
    std::map<Key, std::unique_ptr<OffsetCursor>> cursors_;
    ReaderStats stats_;
};

} // namespace xdebug_waveform
