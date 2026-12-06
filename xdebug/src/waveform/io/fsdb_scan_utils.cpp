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

TimeBasedVcIterGuard::~TimeBasedVcIterGuard() {
    stop();
}

void TimeBasedVcIterGuard::start(npiFsdbTime begin, npiFsdbTime end) {
    xdebug_core::request_deadline_checkpoint();
    iter_.iter_start(begin, end);
    started_ = true;
}

void TimeBasedVcIterGuard::stop() {
    if (started_) {
        iter_.iter_stop();
        started_ = false;
    }
}

} // namespace xdebug_waveform
