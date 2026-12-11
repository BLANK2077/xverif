#include "fsdb_value_reader.h"
#include "value_reader.h"

#include <algorithm>
#include "npi_fsdb.h"
#include "npi_L1.h"
#include "fsdb_scan_utils.h"
#include <set>
#include <map>
#include <unordered_map>

namespace xdebug_waveform {

npiFsdbValType parse_format(char fmt) {
    switch (fmt) {
        case 'B': case 'b': return npiFsdbBinStrVal;
        case 'D': case 'd': return npiFsdbDecStrVal;
        case 'H': case 'h': default: return npiFsdbHexStrVal;
    }
}

FsdbSignalWidth fsdb_signal_width(npiFsdbSigHandle signal) {
    static std::unordered_map<npiFsdbSigHandle, FsdbSignalWidth> cache;
    auto found = cache.find(signal);
    if (found != cache.end()) return found->second;

    FsdbSignalWidth result;
    if (!signal) {
        result.reason = "signal_not_found";
    } else {
        NPI_INT32 width = 0;
        if (npi_fsdb_sig_property(npiFsdbSigRangeSize, signal, &width) &&
            width > 0) {
            result.width = static_cast<int>(width);
            result.reliable = true;
        } else {
            result.reason = "npi_range_size_unavailable";
        }
    }
    cache[signal] = result;
    return result;
}

FsdbSignalWidth fsdb_signal_width(npiFsdbFileHandle file,
                                  const std::string& signal_path) {
    return fsdb_signal_width(
        file ? npi_fsdb_sig_by_name(file, signal_path.c_str(), nullptr)
             : nullptr);
}

bool fsdb_signal_is_aggregate_root(npiFsdbSigHandle signal) {
    if (!signal) return false;
    NPI_INT32 has_member = 0;
    return npi_fsdb_sig_property(
               npiFsdbSigHasMember, signal, &has_member) &&
           has_member != 0;
}

std::string aggregate_signal_error_message(const std::string& signal) {
    return "SIGNAL_NOT_LEAF: aggregate root " + signal +
           " is not queryable; provide a final leaf signal path such as " +
           signal + "[0], " + signal + "[0][7:4], or " + signal +
           ".field; for a dynamic index, read the index signal first and " +
           "then use a constant path";
}

xdebug_core::LogicValue logic_value_from_fsdb_signal(
    npiFsdbSigHandle signal,
    const std::string& raw,
    char radix) {
    FsdbSignalWidth metadata = fsdb_signal_width(signal);
    return xdebug_core::logic_value_from_fsdb_raw(
        raw, radix, metadata.reliable ? metadata.width : 0);
}





bool find_list_first_changes(npiFsdbFileHandle file,
                             const std::vector<std::string>& signals,
                             npiFsdbTime begin_time,
                             npiFsdbTime end_time,
                             npiFsdbTime& first_change_time,
                             std::vector<ListFirstChange>& changes) {
    changes.clear();
    if (signals.empty()) return false;

    SignalValueReader reader(file, npiFsdbHexStrVal);
    std::vector<ReaderEntry> entries;
    entries.reserve(signals.size());
    for (const auto& path : signals) {
        ReaderEntry entry;
        entry.key = path;
        entry.path = path;
        entries.push_back(entry);
    }
    std::vector<ReaderCell> current;
    std::string error;
    if (!reader.read_initial_values(entries, begin_time, npiFsdbHexStrVal,
                                    current, error)) {
        return false;
    }

    bool found = false;
    std::string scan_error;
    reader.scan_changes(
        entries, begin_time, end_time, npiFsdbHexStrVal,
        [&](npiFsdbTime time, const std::vector<ReaderCell>& values,
            const std::vector<std::size_t>& changed) -> bool {
            if (found && time != first_change_time) return false;
            for (std::size_t i : changed) {
                const ReaderCell& cell = values[i];
                if (cell.status != CellStatus::Ok) continue;
                if (cell.raw == current[i].raw) continue;
                if (!found) {
                    found = true;
                    first_change_time = time;
                }
                auto existing = std::find_if(
                    changes.begin(), changes.end(),
                    [&](const ListFirstChange& item) {
                        return item.signal == signals[i];
                    });
                if (existing == changes.end()) {
                    changes.push_back({signals[i], current[i].raw, cell.raw});
                } else {
                    existing->after = cell.raw;
                }
                current[i].raw = cell.raw;
            }
            return true;
        },
        scan_error);
    return found && !changes.empty();
}

} // namespace xdebug_waveform
