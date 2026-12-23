#pragma once

#include "api/json_types.h"

#include <string>

namespace xdebug {

bool parse_request_text(const std::string& text, Json& request, std::string& error);
bool validate_request(const Json& request, std::string& action, std::string& error);

// Safe action extraction: non-string or missing action yields empty string.
std::string request_action_name(const Json& request);

// Validate the public request envelope without throwing on wrong JSON types.
// Returns a canonical diagnostic error object, or null when the envelope is
// valid. CLI, stdio-loop and Dispatcher must all use this single entry point.
Json public_envelope_error(const Json& request);

// Structured parse error message without third-party exception prefixes.
std::string clean_json_parse_message(const std::string& raw);

} // namespace xdebug
