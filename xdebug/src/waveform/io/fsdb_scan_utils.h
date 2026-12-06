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

class TimeBasedVcIterGuard {
public:
    TimeBasedVcIterGuard() = default;
    ~TimeBasedVcIterGuard();

    TimeBasedVcIterGuard(const TimeBasedVcIterGuard&) = delete;
    TimeBasedVcIterGuard& operator=(const TimeBasedVcIterGuard&) = delete;

    npiFsdbTimeBasedVcIter& iter() { return iter_; }
    void start(npiFsdbTime begin, npiFsdbTime end);
    void stop();

private:
    npiFsdbTimeBasedVcIter iter_;
    bool started_ = false;
};

std::string value_with_prefix(const std::string& value, char prefix);

} // namespace xdebug_waveform
