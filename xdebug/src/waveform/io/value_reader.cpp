#include "value_reader.h"

#include "core/session/request_deadline.h"

#include <cstdint>
#include <limits>
#include <map>
#include <unordered_map>
#include <utility>

namespace xdebug_waveform {
namespace {

constexpr npiFsdbTime kMaxTime = std::numeric_limits<npiFsdbTime>::max();

} // namespace

const char* SignalValueReader::status_text(CellStatus status) {
    switch (status) {
    case CellStatus::Ok: return "ok";
    case CellStatus::BeforeFirst: return "before_first";
    case CellStatus::SignalNotFound: return "signal_not_found";
    case CellStatus::AggregateRoot: return "aggregate_root";
    case CellStatus::MissingValue: return "missing_value";
    case CellStatus::UnsupportedFormat: return "unsupported_format";
    case CellStatus::CycleOutOfRange: return "cycle_out_of_range";
    }
    return "missing_value";
}

SignalValueReader::SignalValueReader(npiFsdbFileHandle file,
                                     npiFsdbValType default_format)
    : file_(file),
      default_format_(default_format),
      file_min_(0),
      file_max_(kMaxTime),
      handles_(file) {
    npiFsdbTime value = 0;
    if (file && npi_fsdb_min_time(file, &value)) file_min_ = value;
    value = 0;
    if (file && npi_fsdb_max_time(file, &value)) file_max_ = value;
    if (file_max_ < file_min_) file_max_ = file_min_;
}

bool SignalValueReader::warm_up(const ReaderEntry& entry, std::string& error) {
    (void)error;
    if (!file_) return true;
    const SignalHandleInfo& info = handles_.get(entry.path);
    if (!info.handle) return true;
    xdebug_core::request_deadline_checkpoint();
    OffsetCursor& cursor =
        cursors_.get(entry.path, entry.offset, info.handle);
    return cursor.prime(file_min_, error);
}

bool SignalValueReader::edge_view(const std::string& clock, WaveEdge edge,
                                  EdgeSemantics semantics,
                                  EdgeCursorView*& view, std::string& error) {
    const SignalHandleInfo& info = handles_.get(clock);
    if (!info.handle) {
        error = "Clock signal not found: " + clock;
        return false;
    }
    view = edges_.get(file_, info.handle, clock, edge, semantics, error);
    return view != nullptr;
}

bool SignalValueReader::resolve_read_time(const Offset& offset,
                                          npiFsdbTime anchor,
                                          npiFsdbTime& read_time,
                                          bool& clamped, CellStatus& status,
                                          std::string& error) {
    status = CellStatus::Ok;
    clamped = false;
    if (offset_is_identity(offset)) {
        read_time = anchor;
        return true;
    }
    if (offset.unit == OffsetUnit::Time) {
        long long delta = offset.ticks;
        npiFsdbTime resolved = anchor;
        if (delta >= 0) {
            const unsigned long long step =
                static_cast<unsigned long long>(delta);
            if (anchor > kMaxTime - step) {
                resolved = kMaxTime;
                clamped = true;
            } else {
                resolved = anchor + step;
            }
        } else {
            const unsigned long long step =
                static_cast<unsigned long long>(-(delta + 1)) + 1ULL;
            if (anchor < step) {
                resolved = 0;
                clamped = true;
            } else {
                resolved = anchor - step;
            }
        }
        if (resolved < file_min_) {
            resolved = file_min_;
            clamped = true;
        } else if (resolved > file_max_) {
            resolved = file_max_;
            clamped = true;
        }
        read_time = resolved;
        return true;
    }

    EdgeCursorView* view = nullptr;
    if (!edge_view(offset.clock, offset.edge, EdgeSemantics::Strict, view,
                   error)) {
        error.clear();
        status = CellStatus::SignalNotFound;
        return true;
    }
    bool out_of_range = false;
    if (!view->resolve_cycle(anchor, offset.cycles, read_time,
                             out_of_range, error)) {
        return false;
    }
    if (out_of_range) {
        error.clear();
        status = CellStatus::CycleOutOfRange;
        return true;
    }
    return true;
}

bool SignalValueReader::read_at(const ReaderEntry& entry,
                                npiFsdbTime read_time, ReadMode mode,
                                ReaderCell& out, std::string& error) {
    out.key = entry.key;
    const SignalHandleInfo& info = handles_.get(entry.path);
    if (!info.handle) {
        out.status = CellStatus::SignalNotFound;
        return true;
    }
    if (info.aggregate_root) {
        out.status = CellStatus::AggregateRoot;
        return true;
    }
    OffsetCursor& cursor =
        cursors_.get(entry.path, entry.offset, info.handle);
    if (!cursor.valid()) {
        out.status = CellStatus::MissingValue;
        return true;
    }
    bool before_first = false;
    std::string raw;
    char radix = 'b';
    npiFsdbTime value_time = 0;
    bool has_value_time = false;
    if (!cursor.read_at(file_min_, read_time, mode == ReadMode::Before,
                        before_first, raw, radix, value_time, has_value_time,
                        error)) {
        return false;
    }
    if (before_first) {
        out.status = CellStatus::BeforeFirst;
        out.value_time = value_time;
        out.has_value_time = has_value_time;
        return true;
    }
    out.status = radix == '\0' ? CellStatus::UnsupportedFormat
                               : CellStatus::Ok;
    out.raw = std::move(raw);
    out.radix = radix;
    out.value_time = value_time;
    out.has_value_time = has_value_time;
    return true;
}

bool SignalValueReader::read_one(const ReaderEntry& entry,
                                 npiFsdbTime anchor, ReadMode mode,
                                 ReaderCell& out, std::string& error) {
    out = ReaderCell();
    out.key = entry.key;
    npiFsdbTime read_time = anchor;
    bool clamped = false;
    CellStatus status = CellStatus::Ok;
    if (!resolve_read_time(entry.offset, anchor, read_time, clamped, status,
                           error)) {
        return false;
    }
    if (status != CellStatus::Ok) {
        out.status = status;
        out.origin_time = read_time;
        out.clamped = clamped;
        return true;
    }
    if (!read_at(entry, read_time, mode, out, error)) return false;
    out.origin_time = read_time;
    out.clamped = clamped;
    return true;
}

bool SignalValueReader::read_row(npiFsdbTime anchor,
                                 const std::vector<ReaderEntry>& entries,
                                 ReadMode mode, ReaderRow& out,
                                 std::string& error) {
    out = ReaderRow();
    out.time = anchor;
    out.cells.reserve(entries.size());
    for (const ReaderEntry& entry : entries) {
        ReaderCell cell;
        if (!read_one(entry, anchor, mode, cell, error)) return false;
        out.cells.push_back(std::move(cell));
    }
    return true;
}

bool SignalValueReader::read_initial_values(
    const std::vector<ReaderEntry>& entries, npiFsdbTime time,
    npiFsdbValType format, std::vector<ReaderCell>& out,
    std::string& error) {
    out.clear();
    out.resize(entries.size());
    fsdbSigVec_t handles;
    handles.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const SignalHandleInfo& info = handles_.get(entries[i].path);
        if (!info.handle) {
            error = "Signal handle not resolved: " + entries[i].path;
            return false;
        }
        out[i].key = entries[i].key;
        handles.push_back(info.handle);
    }
    fsdbValVec_t values;
    if (!npi_fsdb_sig_hdl_vec_value_at(handles, time, values, format) ||
        values.size() != handles.size()) {
        return false;
    }
    const char radix = format == npiFsdbHexStrVal
                           ? 'h'
                           : (format == npiFsdbDecStrVal ? 'd' : 'b');
    for (std::size_t i = 0; i < values.size(); ++i) {
        out[i].raw = values[i];
        out[i].radix = radix;
        out[i].status = CellStatus::Ok;
    }
    return true;
}

bool SignalValueReader::scan_changes(
    const std::vector<ReaderEntry>& entries, npiFsdbTime begin,
    npiFsdbTime end, npiFsdbValType format,
    const ScanCallback& on_row, std::string& error,
    const std::vector<ReaderCell>* initial) {
    if (entries.empty()) return true;

    std::vector<ReaderCell> current;
    if (initial && initial->size() == entries.size()) {
        current = *initial;
    } else {
        current.resize(entries.size());
        const npiFsdbTime init_time = begin > 0 ? begin - 1 : begin;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (!read_at(entries[i], init_time, ReadMode::Current, current[i],
                         error)) {
                return false;
            }
        }
    }

    fsdbSigVec_t handles;
    std::unordered_map<npiFsdbSigHandle, std::vector<std::size_t>> indices;
    indices.reserve(entries.size() * 2);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const SignalHandleInfo& info = handles_.get(entries[i].path);
        if (!info.handle) {
            error = "Signal handle not resolved: " + entries[i].path;
            return false;
        }
        std::vector<std::size_t>& slots = indices[info.handle];
        slots.push_back(i);
        if (slots.size() == 1) handles.push_back(info.handle);
    }

    TimeBasedVcIterGuard guard(file_);
    npiFsdbTimeBasedVcIter& iter = guard.iter();
    for (auto handle : handles) iter.add(handle);
    guard.start(begin, end);

    const char radix = format == npiFsdbHexStrVal
                           ? 'h'
                           : (format == npiFsdbDecStrVal ? 'd' : 'b');
    bool have_group = false;
    npiFsdbTime group_time = 0;
    npiFsdbTime curr_time = 0;
    npiFsdbSigHandle changed = nullptr;
    std::vector<std::size_t> group_changed;
    group_changed.reserve(entries.size());
    std::size_t vc_steps = 0;
    bool keep = true;
    while (keep && iter.iter_next(curr_time, changed) > 0) {
        if ((++vc_steps & 4095U) == 0) {
            xdebug_core::request_deadline_checkpoint();
        }
        if (!have_group) {
            have_group = true;
            group_time = curr_time;
        } else if (curr_time != group_time) {
            keep = on_row(group_time, current, group_changed);
            group_changed.clear();
            if (!keep) break;
            group_time = curr_time;
        }

        npiFsdbValue val;
        val.format = format;
        if (!iter.get_value(val) || !val.value.str) continue;
        auto it = indices.find(changed);
        if (it == indices.end()) continue;
        for (std::size_t slot : it->second) {
            ReaderCell& cell = current[slot];
            cell.raw.assign(val.value.str);
            cell.radix = radix;
            cell.status = CellStatus::Ok;
            cell.value_time = curr_time;
            cell.has_value_time = true;
            group_changed.push_back(slot);
        }
    }
    if (!guard.stop()) {
        error =
            "failed to restore the FSDB value-change window after range scan";
        return false;
    }
    if (keep && have_group) {
        on_row(group_time, current, group_changed);
    }
    return true;
}

bool SignalValueReader::stream(
    const std::vector<ReaderEntry>& entries, npiFsdbTime begin,
    npiFsdbTime end, const std::function<bool(const ReaderRow&)>& on_row,
    std::string& error) {
    if (entries.empty()) return true;
    fsdbSigVec_t handles;
    for (const ReaderEntry& entry : entries) {
        const SignalHandleInfo& info = handles_.get(entry.path);
        if (!info.handle) {
            error = "Signal handle not resolved: " + entry.path;
            return false;
        }
        handles.push_back(info.handle);
        if (!warm_up(entry, error)) return false;
    }

    bool has_offset = false;
    for (const ReaderEntry& entry : entries) {
        if (!offset_is_identity(entry.offset)) {
            has_offset = true;
            break;
        }
    }

    TimeBasedVcIterGuard guard(file_);
    npiFsdbTimeBasedVcIter& iter = guard.iter();
    for (auto handle : handles) iter.add(handle);
    guard.start(begin, end);

    if (has_offset) {
        std::vector<npiFsdbTime> timestamps;
        bool have_group = false;
        npiFsdbTime group_time = 0;
        npiFsdbTime current_time = 0;
        npiFsdbSigHandle changed = nullptr;
        while (iter.iter_next(current_time, changed) > 0) {
            xdebug_core::request_deadline_checkpoint();
            if (!have_group) {
                have_group = true;
                group_time = current_time;
                continue;
            }
            if (current_time == group_time) continue;
            timestamps.push_back(group_time);
            group_time = current_time;
        }
        if (have_group) timestamps.push_back(group_time);
        if (!guard.stop()) {
            error =
                "failed to restore the FSDB value-change window after range scan";
            return false;
        }
        for (npiFsdbTime t : timestamps) {
            ReaderRow row;
            if (!read_row(t, entries, ReadMode::Current, row, error)) {
                return false;
            }
            if (!on_row(row)) break;
        }
        return true;
    }

    bool have_group = false;
    npiFsdbTime group_time = 0;
    npiFsdbTime current_time = 0;
    npiFsdbSigHandle changed = nullptr;
    bool keep = true;
    while (keep && iter.iter_next(current_time, changed) > 0) {
        xdebug_core::request_deadline_checkpoint();
        if (!have_group) {
            have_group = true;
            group_time = current_time;
            continue;
        }
        if (current_time == group_time) continue;
        ReaderRow row;
        if (!read_row(group_time, entries, ReadMode::Current, row, error)) {
            return false;
        }
        keep = on_row(row);
        group_time = current_time;
    }
    if (!guard.stop()) {
        error =
            "failed to restore the FSDB value-change window after range scan";
        return false;
    }
    if (keep && have_group) {
        ReaderRow row;
        if (!read_row(group_time, entries, ReadMode::Current, row, error)) {
            return false;
        }
        keep = on_row(row);
    }
    return true;
}

} // namespace xdebug_waveform
