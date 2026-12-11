#pragma once

#include "npi_fsdb.h"

#include <map>
#include <string>

namespace xdebug_waveform {

// Cached signal metadata for one FSDB session.  A waveform session owns one
// FSDB, so handles stay valid until the engine process exits.
struct SignalHandleInfo {
    npiFsdbSigHandle handle = nullptr;
    bool aggregate_root = false;
    int width = 0;
    bool width_reliable = false;
};

class SignalHandles {
public:
    explicit SignalHandles(npiFsdbFileHandle file);

    const SignalHandleInfo& get(const std::string& path);

    npiFsdbFileHandle file() const { return file_; }

private:
    npiFsdbFileHandle file_ = nullptr;
    std::map<std::string, SignalHandleInfo> cache_;
};

} // namespace xdebug_waveform
