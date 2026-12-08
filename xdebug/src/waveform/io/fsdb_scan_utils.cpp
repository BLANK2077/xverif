#include "fsdb_scan_utils.h"

#include "core/session/request_deadline.h"
#include "npi_L1.h"

#include <cctype>

namespace xdebug_waveform {

std::string value_with_prefix(const std::string& value, char prefix) {
    if (prefix == '\0') return value;
    if (value.size() >= 2 && value[0] == '\'') return value;
    char p = static_cast<char>(std::tolower(static_cast<unsigned char>(prefix)));
    return std::string("'") + p + value;
}

VctHandle::VctHandle(npiFsdbSigHandle sig) {
    if (sig) vct_ = npi_fsdb_create_vct(sig);
}

VctHandle::~VctHandle() {
    if (vct_) {
        npi_fsdb_release_vct(vct_);
        vct_ = nullptr;
    }
}

TimeBasedVcIterGuard::TimeBasedVcIterGuard(npiFsdbFileHandle file)
    : file_(file) {
    if (!file_) return;
    npiFsdbTime min_time = 0;
    npiFsdbTime max_time = 0;
    if (npi_fsdb_min_time(file_, &min_time) == 0) return;
    if (npi_fsdb_max_time(file_, &max_time) == 0) return;
    file_min_ = min_time;
    file_max_ = max_time < min_time ? min_time : max_time;
    has_file_range_ = true;
}

TimeBasedVcIterGuard::~TimeBasedVcIterGuard() {
    stop();
}

void TimeBasedVcIterGuard::start(npiFsdbTime begin, npiFsdbTime end) {
    xdebug_core::request_deadline_checkpoint();
    begin_ = begin;
    end_ = end;
    iter_.iter_start(begin, end);
    started_ = true;
}

bool TimeBasedVcIterGuard::restore_full_vc_window() {
    if (!file_ || !has_file_range_) return true;
    // A scan that already covered the whole file leaves the window untouched.
    if (begin_ <= file_min_ && end_ >= file_max_) return true;
    return npi_fsdb_load_vc_by_range(file_, file_min_, file_max_) != 0;
}

bool TimeBasedVcIterGuard::stop() {
    if (!started_) return true;
    iter_.iter_stop();
    started_ = false;
    return restore_full_vc_window();
}

} // namespace xdebug_waveform
