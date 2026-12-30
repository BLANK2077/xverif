#include "vct_scanner.h"

#include "core/session/request_deadline.h"
#include "fsdb_scan_utils.h"

#include "npi_L1.h"

#include <algorithm>
#include <cstddef>
#include <string>

namespace xdebug_waveform {

bool scan_signal_changes_vct(
    npiFsdbFileHandle file,
    npiFsdbSigHandle sig,
    npiFsdbTime begin,
    npiFsdbTime end,
    npiFsdbValType format,
    const std::function<bool(npiFsdbTime, const char*, std::size_t)>& on_change,
    std::string& error) {
    if (!file || !sig) {
        error = "invalid FSDB file or signal handle";
        return false;
    }
    if (begin > end) return true;

    npiFsdbTime file_min = 0;
    npiFsdbTime file_max = 0;
    if (npi_fsdb_min_time(file, &file_min) && npi_fsdb_max_time(file, &file_max)) {
        if (file_max < file_min) file_max = file_min;
        if (end < file_min || begin > file_max) return true;
        if (begin < file_min) begin = file_min;
        if (end > file_max) end = file_max;
    }

    VctHandle vct(sig);
    if (!vct.get()) {
        error = "failed to create VCT handle for signal";
        return false;
    }

    // Coalesce same-timestamp delta VCs using a 1-slot buffer so this scanner
    // is 100% semantically equivalent to SignalValueReader::scan_changes:
    // - All transitions with ct <= begin settle into the single initial row at `begin`.
    // - Transitions sharing any later timestamp ct settle into one row at `ct`.
    npiFsdbValue val;
    val.format = format;
    bool keep = true;
    bool has_pending = false;
    npiFsdbTime pending_time = 0;
    std::string pending_val;
    npiFsdbTime ct = 0;

    if (npi_fsdb_goto_time(vct.get(), begin)) {
        if (!npi_fsdb_vct_time(vct.get(), &ct)) return true;
        if (ct > end) return true;
        if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
            pending_time = ct < begin ? begin : ct;
            pending_val.assign(val.value.str);
            has_pending = true;
        }
    } else {
        // Fallback if signal has no record at or before `begin`: try first VC.
        if (!npi_fsdb_goto_first(vct.get()) || !npi_fsdb_vct_time(vct.get(), &ct)) {
            return true;
        }
        if (ct > end) return true;
        if (npi_fsdb_vct_value(vct.get(), &val) && val.value.str) {
            pending_time = ct < begin ? begin : ct;
            pending_val.assign(val.value.str);
            has_pending = true;
        }
    }

    std::size_t steps = 0;
    while (keep && npi_fsdb_goto_next(vct.get())) {
        if ((++steps & 4095U) == 0) {
            xdebug_core::request_deadline_checkpoint();
        }
        if (!npi_fsdb_vct_time(vct.get(), &ct)) break;
        if (ct > end) break;
        if (!npi_fsdb_vct_value(vct.get(), &val) || !val.value.str) continue;
        const npiFsdbTime eff_time = ct < begin ? begin : ct;
        if (!has_pending) {
            pending_time = eff_time;
            pending_val.assign(val.value.str);
            has_pending = true;
        } else if (eff_time == pending_time) {
            pending_val.assign(val.value.str);
        } else {
            keep = on_change(pending_time, pending_val.data(), pending_val.size());
            pending_time = eff_time;
            pending_val.assign(val.value.str);
        }
    }
    if (keep && has_pending) {
        on_change(pending_time, pending_val.data(), pending_val.size());
    }
    return true;
}

} // namespace xdebug_waveform
