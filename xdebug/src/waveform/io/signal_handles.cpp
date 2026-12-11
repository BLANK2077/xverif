#include "signal_handles.h"

#include "fsdb_value_reader.h"

namespace xdebug_waveform {

SignalHandles::SignalHandles(npiFsdbFileHandle file) : file_(file) {}

const SignalHandleInfo& SignalHandles::get(const std::string& path) {
    auto found = cache_.find(path);
    if (found != cache_.end()) return found->second;

    SignalHandleInfo info;
    info.handle =
        file_ ? npi_fsdb_sig_by_name(file_, path.c_str(), nullptr) : nullptr;
    if (info.handle) {
        info.aggregate_root = fsdb_signal_is_aggregate_root(info.handle);
        const FsdbSignalWidth width = fsdb_signal_width(info.handle);
        info.width = width.width;
        info.width_reliable = width.reliable;
    }
    return cache_.emplace(path, info).first->second;
}

} // namespace xdebug_waveform
