#pragma once

#include "json.hpp"

#include <cstddef>
#include <string>
#include <vector>

namespace xdebug_core {

template <typename Json>
inline void set_completeness(Json& summary,
                             bool scan_complete,
                             bool analysis_complete,
                             bool response_truncated,
                             std::size_t total_count,
                             std::size_t returned_count,
                             const std::vector<std::string>& truncation_scopes) {
    if (!summary.is_object()) summary = Json::object();
    summary.erase("scan_complete");
    summary.erase("analysis_complete");
    summary.erase("response_truncated");
    summary.erase("truncation_scopes");
    if (!scan_complete) summary["scan_complete"] = false;
    if (!analysis_complete) summary["analysis_complete"] = false;
    if (response_truncated) summary["response_truncated"] = true;
    summary["total_count"] = total_count;
    summary["returned_count"] = returned_count;
    if (!truncation_scopes.empty()) {
        summary["truncation_scopes"] = truncation_scopes;
    }
}

} // namespace xdebug_core
