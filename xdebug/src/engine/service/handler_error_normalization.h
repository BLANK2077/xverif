#pragma once

#include "json.hpp"

namespace xdebug_design {

using ErrorNormalizationJson = nlohmann::ordered_json;

// Compatibility normalization at the engine handler/public boundary.
// Handlers should return explicit structured fields via DiagnosticErrorBuilder;
// this function only fills missing parameter fields and correct_example for
// legacy message-only handler errors. Do not add new message patterns here
// without migrating the producing handler to explicit fields.
void normalize_handler_error(const ErrorNormalizationJson& request,
                             ErrorNormalizationJson& error);

}  // namespace xdebug_design
