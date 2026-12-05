#include "typed_waveform_action_adapter.h"

namespace xdebug_design {

std::unique_ptr<EngineActionHandler> make_ahb_transfer_window_handler() {
    return make_typed_waveform_action_handler(
        "ahb.transfer_window",
        xdebug_waveform::ai_ahb_transfer_window,
        {TypedWaveformCacheError::Ahb, true, nullptr});
}

}  // namespace xdebug_design
