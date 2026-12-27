#include "actions/catalog.h"

#include "core/errors.h"
#include "core/fs.h"

#include <json.hpp>

#include <algorithm>

namespace xcov {

ActionCatalog::ActionCatalog() {
    const nlohmann::json document =
        nlohmann::json::parse(read_file(schema_path("actions.json")));
    if (!document.contains("actions") || !document.at("actions").is_array()) {
        throw Error("SCHEMA_DATA_INVALID", "action catalog lacks actions");
    }
    for (const auto& item : document.at("actions")) {
        ActionContract contract;
        contract.name = item.value("name", std::string());
        contract.handler = item.value("handler", std::string());
        contract.needs_session = item.value("needs_session", false);
        contract.use_when = item.value("use_when", std::string());
        contract.do_not_use_when = item.value("do_not_use_when", std::string());
        if (contract.name.empty()) {
            throw Error("SCHEMA_DATA_INVALID", "action catalog entry lacks a name");
        }
        actions_.push_back(std::move(contract));
    }
    std::sort(actions_.begin(), actions_.end(),
              [](const ActionContract& a, const ActionContract& b) {
                  return a.name < b.name;
              });
}

const ActionCatalog& ActionCatalog::instance() {
    static const ActionCatalog catalog;
    return catalog;
}

bool ActionCatalog::has(const std::string& name) const {
    return std::any_of(actions_.begin(), actions_.end(),
                       [&](const ActionContract& item) { return item.name == name; });
}

const ActionContract& ActionCatalog::get(const std::string& name) const {
    auto it = std::find_if(actions_.begin(), actions_.end(),
                           [&](const ActionContract& item) {
                               return item.name == name;
                           });
    if (it == actions_.end()) {
        auto distance = [](const std::string& a, const std::string& b) {
            std::vector<int> prev(b.size() + 1), cur(b.size() + 1);
            for (size_t j = 0; j <= b.size(); ++j) prev[j] = static_cast<int>(j);
            for (size_t i = 1; i <= a.size(); ++i) {
                cur[0] = static_cast<int>(i);
                for (size_t j = 1; j <= b.size(); ++j) {
                    int cost = a[i - 1] == b[j - 1] ? 0 : 1;
                    cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1,
                                       prev[j - 1] + cost});
                }
                prev = cur;
            }
            return prev.back();
        };
        std::vector<std::string> names;
        for (const auto& item : actions_) names.push_back(item.name);
        std::sort(names.begin(), names.end());
        std::string suggestion;
        int best_distance = 4;
        for (const auto& candidate : names) {
            const int d = distance(name, candidate);
            if (d < best_distance) {
                best_distance = d;
                suggestion = candidate;
            }
        }
        nlohmann::json detail = {
            {"action", name},
            {"invalid_arg", "action"},
            {"received", name},
            {"expected", "canonical xcov action name"},
            {"next_actions",
             nlohmann::json::array(
                 {"Call actions to list all supported action names."})},
            {"correct_example",
             {{"api_version", "xcov.v1"}, {"action", "actions"}}},
        };
        if (!suggestion.empty()) detail["did_you_mean"] = suggestion;
        throw Error("UNKNOWN_ACTION", "unknown action", detail);
    }
    return *it;
}

} // namespace xcov
