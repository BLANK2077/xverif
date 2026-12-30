#pragma once

#include "npi_fsdb.h"

#include <cstddef>
#include <functional>
#include <string>

namespace xdebug_waveform {

// Stream a single signal's value-change sequence over [begin, end] directly via
// an isolated NPI VCT handle without narrowing the FSDB file's global VC window.
//
// Semantics match read_signal_changes / TimeBasedVcIter:
// - Returns true with zero callbacks when [begin, end] does not intersect
//   [file_min, file_max] or begin > end.
// - When the signal has a defined value at eff_begin = max(begin, file_min),
//   emits (eff_begin, value, len) first, followed by every change in (eff_begin, eff_end].
// - The `const char*` passed to `on_change` is null-terminated, has length `len`,
//   and is only valid during the callback invocation.
bool scan_signal_changes_vct(
    npiFsdbFileHandle file,
    npiFsdbSigHandle sig,
    npiFsdbTime begin,
    npiFsdbTime end,
    npiFsdbValType format,
    const std::function<bool(npiFsdbTime, const char*, std::size_t)>& on_change,
    std::string& error);

} // namespace xdebug_waveform
