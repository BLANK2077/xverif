#pragma once

#include "npi_fsdb.h"
#include "npi_L1.h"

#include <string>
#include <vector>

namespace xdebug_waveform {

class VctHandle {
public:
    explicit VctHandle(npiFsdbSigHandle sig);
    ~VctHandle();

    VctHandle(const VctHandle&) = delete;
    VctHandle& operator=(const VctHandle&) = delete;

    bool valid() const { return vct_ != nullptr; }
    npiFsdbVctHandle get() const { return vct_; }

private:
    npiFsdbVctHandle vct_ = nullptr;
};

// Wraps one NPI time-based VC iterator and repairs the FSDB value-change window
// it narrows.  npiFsdbTimeBasedVcIter::iter_start(begin, end) limits the file's
// readable VC range to [begin, end]; iter_stop() does not restore it, so every
// later VCT read outside that range silently lands on a boundary change.  The
// guard reloads the full file range after the scan to keep the session clean.
class TimeBasedVcIterGuard {
public:
    explicit TimeBasedVcIterGuard(npiFsdbFileHandle file);
    ~TimeBasedVcIterGuard();

    TimeBasedVcIterGuard(const TimeBasedVcIterGuard&) = delete;
    TimeBasedVcIterGuard& operator=(const TimeBasedVcIterGuard&) = delete;

    npiFsdbTimeBasedVcIter& iter() { return iter_; }
    void start(npiFsdbTime begin, npiFsdbTime end);
    // Stop the iterator and restore the readable VC window.  Returns false when
    // the restore failed; the caller must not continue reading this file.
    bool stop();

private:
    bool restore_full_vc_window();

    npiFsdbFileHandle file_ = nullptr;
    npiFsdbTime file_min_ = 0;
    npiFsdbTime file_max_ = 0;
    bool has_file_range_ = false;
    npiFsdbTime begin_ = 0;
    npiFsdbTime end_ = 0;
    npiFsdbTimeBasedVcIter iter_;
    bool started_ = false;
};

std::string value_with_prefix(const std::string& value, char prefix);

} // namespace xdebug_waveform
