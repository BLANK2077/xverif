#include "service/offset_args.h"

#include "service/engine_action_handler.h"

#include "waveform/common/offset_args.h"

#include "core/npi/time_contract.h"
#include "waveform/io/value_reader.h"

namespace xdebug_design {

bool parse_offset_object(npiFsdbFileHandle fsdb, const Json& raw,
                         const std::string& arg_path,
                         xdebug_waveform::Offset& out, Json& error) {
    std::string message;
    if (xdebug_waveform::parse_offset_object(fsdb, raw, out, message)) {
        return true;
    }
    error = make_handler_error(
        "INVALID_ARGUMENT", message,
        {{"invalid_arg", arg_path},
         {"expected",
          "structured offset: unit + (cycles + clock + edge) or duration"}});
    return false;
}

Json offset_echo_json(const xdebug_waveform::Offset& offset,
                      bool has_clock_context) {
    return xdebug_waveform::offset_echo_json(offset, has_clock_context);
}

bool resolve_offset_read_time(npiFsdbFileHandle fsdb,
                              const xdebug_waveform::Offset& offset,
                              npiFsdbTime anchor, npiFsdbTime& read_time,
                              std::string& origin_time,
                              std::string& error) {
    xdebug_waveform::SignalValueReader reader(fsdb, npiFsdbBinStrVal);
    bool clamped = false;
    xdebug_waveform::CellStatus status = xdebug_waveform::CellStatus::Ok;
    if (!reader.resolve_read_time(offset, anchor, read_time, clamped, status,
                                  error)) {
        return false;
    }
    switch (status) {
    case xdebug_waveform::CellStatus::Ok:
        break;
    case xdebug_waveform::CellStatus::SignalNotFound:
        error = "offset clock signal not found: " + offset.clock;
        return false;
    case xdebug_waveform::CellStatus::CycleOutOfRange:
        error = "cycle offset resolves beyond the clock edge range";
        return false;
    default:
        error = "offset could not be resolved";
        return false;
    }
    origin_time = xdebug_core::format_time(fsdb, read_time);
    return true;
}

} // namespace xdebug_design
