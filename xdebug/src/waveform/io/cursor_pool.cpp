#include "cursor_pool.h"

#include "core/session/request_deadline.h"

#include <utility>

namespace xdebug_waveform {
namespace {

constexpr int kMaxAdvanceSteps = 8;

bool numeric_format(npiFsdbValType format) {
    switch (format) {
    case npiFsdbBinStrVal:
    case npiFsdbOctStrVal:
    case npiFsdbDecStrVal:
    case npiFsdbHexStrVal:
    case npiFsdbEnumStrVal:
        return true;
    default:
        return false;
    }
}

} // namespace

OffsetCursor::OffsetCursor(npiFsdbSigHandle handle, std::string path,
                           ReaderStats* stats)
    : vct_(handle), path_(std::move(path)), stats_(stats) {}

bool OffsetCursor::resolve_value_format() {
    if (format_resolved_) return true;
    format_resolved_ = true;
    npiFsdbValType natural = npiFsdbBinStrVal;
    if (!npi_fsdb_vct_value_format(vct_.get(), natural)) return false;
    if (numeric_format(natural)) {
        read_format_ = npiFsdbBinStrVal;
        radix_ = 'b';
    } else {
        read_format_ = natural;
        radix_ = '\0';
    }
    return true;
}

bool OffsetCursor::read_current_value(std::string& raw, char& radix) {
    if (!resolve_value_format()) return false;
    npiFsdbValue value;
    value.format = read_format_;
    if (!npi_fsdb_vct_value(vct_.get(), &value) || !value.value.str) {
        return false;
    }
    // vct_value returns a process-global shared buffer; copy immediately.
    raw = value.value.str;
    radix = radix_;
    return true;
}

bool OffsetCursor::prime(npiFsdbTime file_min, std::string& error) {
    (void)error;
    if (primed_) return true;
    primed_ = true;
    if (!vct_.valid()) return true;
    xdebug_core::request_deadline_checkpoint();
    if (!npi_fsdb_goto_time(vct_.get(), file_min)) {
        has_position_ = false;
        first_time_known_ = true;
        first_time_found_ = false;
        return true;
    }
    npiFsdbTime time = 0;
    if (!npi_fsdb_vct_time(vct_.get(), &time)) {
        has_position_ = false;
        first_time_known_ = true;
        first_time_found_ = false;
        return true;
    }
    has_position_ = true;
    at_eof_ = false;
    position_time_ = time;
    first_time_known_ = true;
    first_time_found_ = true;
    first_change_time_ = time;
    std::string raw;
    char radix = 'b';
    // Warm up the lazy chunk decompression once per cursor.
    (void)read_current_value(raw, radix);
    return true;
}

bool OffsetCursor::first_change_time(npiFsdbTime& out, bool& found) {
    if (!first_time_known_) {
        found = false;
        return false;
    }
    found = first_time_found_;
    out = first_change_time_;
    return true;
}

bool OffsetCursor::seek(npiFsdbTime time, std::string& error) {
    (void)error;
    xdebug_core::request_deadline_checkpoint();
    ++stats_->seeks;
    if (!npi_fsdb_goto_time(vct_.get(), time)) {
        has_position_ = false;
        return false;
    }
    npiFsdbTime position = 0;
    if (!npi_fsdb_vct_time(vct_.get(), &position)) {
        has_position_ = false;
        return false;
    }
    position_time_ = position;
    has_position_ = true;
    at_eof_ = false;
    return true;
}

bool OffsetCursor::advance(npiFsdbTime time, std::string& error) {
    if (at_eof_) return true;
    xdebug_core::request_deadline_checkpoint();
    for (int step = 0; step < kMaxAdvanceSteps; ++step) {
        if (!npi_fsdb_goto_next(vct_.get())) {
            at_eof_ = true;
            return true;
        }
        npiFsdbTime next_time = 0;
        if (!npi_fsdb_vct_time(vct_.get(), &next_time)) break;
        if (next_time > time) {
            if (npi_fsdb_goto_prev(vct_.get())) {
                npiFsdbTime rolled_back = 0;
                if (npi_fsdb_vct_time(vct_.get(), &rolled_back)) {
                    position_time_ = rolled_back;
                    has_position_ = true;
                    at_eof_ = false;
                    ++stats_->rollbacks;
                }
            }
            return true;
        }
        position_time_ = next_time;
        has_position_ = true;
        ++stats_->advances;
    }
    if (has_position_ && position_time_ < time) {
        // More than kMaxAdvanceSteps value changes separate the cursor from the
        // read time; a direct seek is cheaper than continuing to step.
        return seek(time, error);
    }
    return true;
}

bool OffsetCursor::probe_first_change(std::string& error) {
    (void)error;
    if (first_time_known_) return true;
    first_time_known_ = true;
    if (!vct_.valid()) {
        first_time_found_ = false;
        has_position_ = false;
        return true;
    }
    xdebug_core::request_deadline_checkpoint();
    if (!npi_fsdb_goto_first(vct_.get())) {
        first_time_found_ = false;
        has_position_ = false;
        return true;
    }
    npiFsdbTime first_time = 0;
    if (!npi_fsdb_vct_time(vct_.get(), &first_time)) {
        first_time_found_ = false;
        has_position_ = false;
        return true;
    }
    first_time_found_ = true;
    first_change_time_ = first_time;
    position_time_ = first_time;
    has_position_ = true;
    at_eof_ = false;
    return true;
}

bool OffsetCursor::read_at(npiFsdbTime file_min, npiFsdbTime time,
                           bool strictly_before, bool& before_first,
                           std::string& raw, char& radix,
                           npiFsdbTime& value_time, bool& has_value_time,
                           std::string& error) {
    (void)file_min;
    before_first = false;
    has_value_time = false;
    if (!vct_.valid()) {
        before_first = true;
        return true;
    }
    if (first_time_known_) {
        if (!first_time_found_ || time < first_change_time_) {
            before_first = true;
            return true;
        }
    }
    if (!has_position_ || time < position_time_) {
        if (!seek(time, error)) {
            // npi_fsdb_goto_time returns false both when `time` precedes the
            // signal's first value change and when the signal has no changes.
            // Probe the first change lazily only on this miss path so normal
            // point reads do not decompress the t=file_min VC block.
            if (!probe_first_change(error)) return false;
            if (!first_time_found_ || time < first_change_time_) {
                before_first = true;
                return true;
            }
            return false;
        }
        if (position_time_ > time) {
            first_time_known_ = true;
            first_time_found_ = true;
            first_change_time_ = position_time_;
            before_first = true;
            return true;
        }
    } else if (time > position_time_) {
        if (!advance(time, error)) return false;
    }
    if (!has_position_) return false;

    while (strictly_before && position_time_ == time) {
        if (!npi_fsdb_goto_prev(vct_.get())) {
            first_time_known_ = true;
            first_time_found_ = true;
            first_change_time_ = position_time_;
            has_position_ = false;
            before_first = true;
            return true;
        }
        npiFsdbTime rolled_back = 0;
        if (!npi_fsdb_vct_time(vct_.get(), &rolled_back)) {
            has_position_ = false;
            return false;
        }
        position_time_ = rolled_back;
        at_eof_ = false;
    }

    ++stats_->reads;
    if (!read_current_value(raw, radix)) return false;
    value_time = position_time_;
    has_value_time = true;
    return true;
}

bool CursorPool::Key::operator<(const Key& other) const {
    if (path != other.path) return path < other.path;
    return offset_key < other.offset_key;
}

OffsetCursor& CursorPool::get(const std::string& path, const Offset& offset,
                              npiFsdbSigHandle handle) {
    Key key;
    key.path = path;
    key.offset_key = offset_key(offset);
    auto found = cursors_.find(key);
    if (found != cursors_.end()) return *found->second;
    std::unique_ptr<OffsetCursor> cursor(
        new OffsetCursor(handle, path, &stats_));
    OffsetCursor* raw = cursor.get();
    cursors_[key] = std::move(cursor);
    return *raw;
}

} // namespace xdebug_waveform
