#include "service/engine_action_handler.h"
#include "service/engine_action_registry.h"
#include "service/engine_globals.h"

#include "core/npi/resource_guard.h"
#include "core/output/completeness.h"
#include "design/hierarchy/relationship_walker.h"

#include "npi_fsdb.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fnmatch.h>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace xdebug_design {
namespace {

constexpr std::uint8_t kSourceWave = 1U << 0;
constexpr std::uint8_t kSourceDesign = 1U << 1;
constexpr std::uint8_t kQueryable = 1U << 2;
constexpr std::uint8_t kTraceable = 1U << 3;
constexpr std::uint8_t kHasWidthField = 1U << 4;
constexpr std::uint8_t kWidthIsNull = 1U << 5;
constexpr std::uint8_t kHasModuleNameField = 1U << 6;
constexpr std::uint8_t kWavePrimary = 1U << 7;

// Compact non-JSON representation kept only for the bounded Top-K rows (or
// design merge candidates) so recursive waveform listings over hundreds of
// thousands of signals never materialize one nlohmann::json object per signal.
struct CompactScopeRecord {
    std::string kind;
    std::string sort_name;
    // Empty when identical to sort_name (all wave items).
    std::string display_name;
    // Empty when identical to (base_path.empty() ? sort_name : base_path + "." + sort_name).
    std::string explicit_path;
    std::string module_name;
    std::string direction;
    std::string array_path;
    int width_value = 0;
    std::uint8_t flags = 0;

    std::string resolved_path(const std::string& base_path) const {
        if (!explicit_path.empty()) return explicit_path;
        return base_path.empty() ? sort_name : (base_path + "." + sort_name);
    }

    Json to_json(const std::string& base_path) const {
        const std::string& out_name =
            display_name.empty() ? sort_name : display_name;
        const std::string out_path = resolved_path(base_path);
        Json sources = Json::array();
        if (flags & kWavePrimary) {
            if (flags & kSourceWave) sources.push_back("wave");
            if (flags & kSourceDesign) sources.push_back("design");
        } else {
            if (flags & kSourceDesign) sources.push_back("design");
            if (flags & kSourceWave) sources.push_back("wave");
        }

        Json value = Json::object();
        if (flags & kWavePrimary) {
            value["name"] = out_name;
            if (flags & kHasModuleNameField) {
                value["module_name"] = module_name.empty()
                    ? Json(nullptr) : Json(module_name);
            }
            if (!direction.empty()) value["direction"] = direction;
            if (flags & kHasWidthField) {
                value["width"] = (flags & kWidthIsNull)
                    ? Json(nullptr) : Json(width_value);
            }
            value["path"] = out_path;
            value["kind"] = kind;
            value["sources"] = std::move(sources);
            value["queryable"] = (flags & kQueryable) != 0;
            value["traceable"] = (flags & kTraceable) != 0;
        } else {
            value["name"] = out_name;
            value["path"] = out_path;
            value["kind"] = kind;
            value["sources"] = std::move(sources);
            value["queryable"] = (flags & kQueryable) != 0;
            value["traceable"] = (flags & kTraceable) != 0;
            if (!module_name.empty()) value["module_name"] = module_name;
            if (!direction.empty()) value["direction"] = direction;
            if (!array_path.empty()) value["array_path"] = array_path;
        }
        return value;
    }
};

struct IdentityKey {
    std::string kind;
    std::string path;

    bool operator==(const IdentityKey& other) const {
        return kind == other.kind && path == other.path;
    }
};

struct IdentityKeyHash {
    std::size_t operator()(const IdentityKey& key) const {
        const std::size_t h1 = std::hash<std::string>()(key.kind);
        const std::size_t h2 = std::hash<std::string>()(key.path);
        return h1 ^ (h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2));
    }
};

bool record_less(const CompactScopeRecord& lhs, const CompactScopeRecord& rhs) {
    if (lhs.sort_name != rhs.sort_name) return lhs.sort_name < rhs.sort_name;
    if (lhs.kind != rhs.kind) return lhs.kind < rhs.kind;
    return lhs.explicit_path < rhs.explicit_path;
}

class BoundedScopeCollector {
public:
    explicit BoundedScopeCollector(int max_rows)
        : max_rows_(max_rows) {
        if (max_rows_ > 0) {
            const std::size_t reserve_count =
                std::min<std::size_t>(static_cast<std::size_t>(max_rows_), 4096U);
            items_.reserve(reserve_count);
        }
    }

    void add(CompactScopeRecord&& rec) {
        ++matched_count_;
        if (rec.kind == "module") ++total_module_count_;
        else if (rec.kind == "port") ++total_port_count_;
        else if (rec.kind == "signal") ++total_signal_count_;

        if (max_rows_ == 0) return;
        if (max_rows_ < 0) {
            items_.push_back(std::move(rec));
            return;
        }
        const std::size_t limit = static_cast<std::size_t>(max_rows_);
        if (items_.size() < limit) {
            items_.push_back(std::move(rec));
            if (items_.size() == limit) {
                std::make_heap(items_.begin(), items_.end(), record_less);
            }
            return;
        }
        // Max-heap: items_.front() is the largest kept record.
        if (record_less(rec, items_.front())) {
            std::pop_heap(items_.begin(), items_.end(), record_less);
            items_.back() = std::move(rec);
            std::push_heap(items_.begin(), items_.end(), record_less);
        }
    }

    std::vector<CompactScopeRecord> finish_sorted() {
        if (max_rows_ > 0 && items_.size() == static_cast<std::size_t>(max_rows_)) {
            std::sort_heap(items_.begin(), items_.end(), record_less);
        } else {
            std::sort(items_.begin(), items_.end(), record_less);
        }
        return std::move(items_);
    }

    std::size_t matched_count() const { return matched_count_; }
    std::size_t total_module_count() const { return total_module_count_; }
    std::size_t total_port_count() const { return total_port_count_; }
    std::size_t total_signal_count() const { return total_signal_count_; }

private:
    int max_rows_ = -1;
    std::vector<CompactScopeRecord> items_;
    std::size_t matched_count_ = 0;
    std::size_t total_module_count_ = 0;
    std::size_t total_port_count_ = 0;
    std::size_t total_signal_count_ = 0;
};

std::string trim_copy(const std::string& text) {
    size_t begin = 0;
    while (begin < text.size() &&
           std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    size_t end = text.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string fsdb_scope_string(npiFsdbScopePropertyType property,
                              npiFsdbScopeHandle scope) {
    const NPI_BYTE8* value =
        scope ? npi_fsdb_scope_property_str(property, scope) : nullptr;
    return value ? std::string(value) : std::string();
}

std::string fsdb_signal_string(npiFsdbSigPropertyType property,
                               npiFsdbSigHandle signal) {
    const NPI_BYTE8* value =
        signal ? npi_fsdb_sig_property_str(property, signal) : nullptr;
    return value ? std::string(value) : std::string();
}

bool fsdb_scope_integer(npiFsdbScopePropertyType property,
                        npiFsdbScopeHandle scope,
                        int& value) {
    value = 0;
    return scope &&
           npi_fsdb_scope_property(property, scope, &value);
}

bool fsdb_signal_integer(npiFsdbSigPropertyType property,
                         npiFsdbSigHandle signal,
                         int& value) {
    value = 0;
    return signal &&
           npi_fsdb_sig_property(property, signal, &value);
}

bool is_module_scope(npiFsdbScopeHandle scope) {
    int type = npiFsdbScopeUnknown;
    if (!fsdb_scope_integer(npiFsdbScopeType, scope, type)) return false;
    return type == npiFsdbScopeSvModule ||
           type == npiFsdbScopeVhArchitecture ||
           type == npiFsdbScopeScModule;
}

bool is_interface_instance_scope(npiFsdbScopeHandle scope) {
    int type = npiFsdbScopeUnknown;
    if (!fsdb_scope_integer(npiFsdbScopeType, scope, type)) return false;
    return type == npiFsdbScopeSvInterface;
}

bool is_interface_port_scope(npiFsdbScopeHandle scope) {
    int type = npiFsdbScopeUnknown;
    if (!fsdb_scope_integer(npiFsdbScopeType, scope, type)) return false;
    return type == npiFsdbScopeSvInterfacePort ||
           type == npiFsdbScopeSvModport ||
           type == npiFsdbScopeSvModportPort;
}

std::string relative_name(const std::string& full_name,
                          const std::string& base_path) {
    if (base_path.empty()) return full_name;
    if (full_name == base_path) return std::string();
    const std::string prefix = base_path + ".";
    if (full_name.compare(0, prefix.size(), prefix) == 0) {
        return full_name.substr(prefix.size());
    }
    return full_name;
}

bool contains_regex_hint(const std::string& pattern) {
    static const std::string hints = "[]{}^$()|+";
    return pattern.find_first_of(hints) != std::string::npos;
}

bool matches_any(const std::vector<std::string>& patterns,
                 const std::string& value) {
    for (const auto& pattern : patterns) {
        if (fnmatch(pattern.c_str(), value.c_str(), 0) == 0) {
            return true;
        }
    }
    return false;
}

CompactScopeRecord make_wave_module(const std::string& name,
                                    const std::string& module_name) {
    CompactScopeRecord rec;
    rec.kind = "module";
    rec.sort_name = name;
    rec.module_name = module_name;
    rec.flags = kSourceWave | kQueryable | kHasModuleNameField | kWavePrimary;
    return rec;
}

CompactScopeRecord make_wave_port(const std::string& name,
                                  const std::string& direction,
                                  bool has_width,
                                  int width_value) {
    CompactScopeRecord rec;
    rec.kind = "port";
    rec.sort_name = name;
    rec.direction = direction;
    rec.width_value = has_width ? width_value : 0;
    rec.flags = kSourceWave | kQueryable | kHasWidthField | kWavePrimary |
                (has_width ? 0U : kWidthIsNull);
    return rec;
}

CompactScopeRecord make_wave_signal(const std::string& name,
                                    bool has_width,
                                    int width_value) {
    CompactScopeRecord rec;
    rec.kind = "signal";
    rec.sort_name = name;
    rec.width_value = has_width ? width_value : 0;
    rec.flags = kSourceWave | kQueryable | kHasWidthField | kWavePrimary |
                (has_width ? 0U : kWidthIsNull);
    return rec;
}

class ScopeListHandler : public EngineActionHandler {
public:
    const char* action_name() const override { return "scope.list"; }
    bool needs_design() const override { return false; }
    bool needs_waveform() const override { return false; }

    Json run(ContractBoundRequest& request, EngineActionContext& ctx) const override {
        auto args = request.args();
        std::string requested_path = trim_copy(
            args.value("path", std::string("")));
        if (requested_path == ".") requested_path.clear();
        int level = args.value("level", 0);
        const std::string source = args.value("source", std::string("wave"));
        std::string kind = args.value("kind", std::string("all"));
        Json include_patterns = args["include_patterns"].exists()
            ? args["include_patterns"].consume_subtree(
                  "scope.list.include_patterns")
            : Json::array();
        Json exclude_patterns = args["exclude_patterns"].exists()
            ? args["exclude_patterns"].consume_subtree(
                  "scope.list.exclude_patterns")
            : Json::array();
        const std::set<std::string> supported_kinds = {
            "all", "module", "interface", "interface_array", "gen_scope",
            "internal_scope", "modport", "mpport", "port", "signal"};
        if (source != "wave" && source != "design" && source != "merged") {
            return make_handler_error(
                "INVALID_REQUEST",
                "scope.list args.source must be wave, design, or merged",
                {{"invalid_arg", "args.source"},
                 {"available_values", Json::array({"wave", "design", "merged"})}});
        }
        if (supported_kinds.find(kind) == supported_kinds.end()) {
            return make_handler_error(
                "INVALID_REQUEST",
                "scope.list args.kind is not supported",
                {{"invalid_arg", "args.kind"},
                 {"available_values",
                  Json::array({"all", "module", "interface", "interface_array",
                               "gen_scope", "internal_scope", "modport", "mpport",
                               "port", "signal"})}});
        }
        const bool want_wave = source == "wave" || source == "merged";
        const bool want_design = source == "design" || source == "merged";
        const bool wave_available = g_has_waveform && g_fsdb_file;
        const bool design_available = g_has_design;
        if ((want_wave && !wave_available) || (want_design && !design_available)) {
            return make_handler_error(
                "RESOURCE_UNAVAILABLE",
                "scope.list requested a source that is not loaded",
                {{"invalid_arg", "args.source"},
                 {"missing_resource", !wave_available && want_wave
                                          ? "waveform" : "design database"}});
        }
        std::vector<std::string> include_globs;
        std::vector<std::string> exclude_globs;
        for (const char* field : {"include_patterns", "exclude_patterns"}) {
            const bool is_include = std::string(field) == "include_patterns";
            const Json& patterns = is_include ? include_patterns : exclude_patterns;
            auto& target_globs = is_include ? include_globs : exclude_globs;
            target_globs.reserve(patterns.size());
            for (const auto& pattern : patterns) {
                const std::string value = pattern.get<std::string>();
                if (contains_regex_hint(value)) {
                    return make_handler_error(
                        "REGEX_NOT_SUPPORTED",
                        "scope.list supports only glob '*' and '?' patterns",
                        {{"invalid_arg", std::string("args.") + field},
                         {"expected", "glob patterns using only '*' and '?'"},
                         {"received", value}});
                }
                target_globs.push_back(value);
            }
        }
        auto limits = request.limits();
        int max_rows = limits.value("max_rows", -1);

        npiFsdbScopeHandle root_scope = nullptr;
        std::string path = requested_path;
        if (want_wave && !requested_path.empty()) {
            root_scope = npi_fsdb_scope_by_name(
                g_fsdb_file, requested_path.c_str(), nullptr);
            if (root_scope) {
                path = fsdb_scope_string(
                    npiFsdbScopeFullName, root_scope);
                if (path.empty()) path = requested_path;
            }
        }
        const bool wave_root_found = requested_path.empty() || root_scope != nullptr;
        if (want_wave && !want_design && !requested_path.empty() && !root_scope) {
            return make_handler_error(
                "SCOPE_NOT_FOUND",
                "waveform scope not found: " + requested_path,
                {{"invalid_arg", "args.path"},
                 {"missing_name", requested_path},
                 {"missing_resource", "waveform scope"},
                 {"expected", "existing waveform scope path; use an empty path only for roots"},
                 {"correct_example", {{"api_version", "xdebug.v1"},
                                       {"action", "scope.list"},
                                       {"target", {{"session_id", "wave0"}}},
                                       {"args", {{"path", "top"},
                                                 {"level", 0}}}}},
                 {"next_actions", Json::array({"Call scope.roots to discover valid root paths."})}});
        }

        // Design walk is bounded by kDesignObjectBudget; collect design items
        // first so merged mode can merge wave+design in O(1) without storing
        // every unmatched waveform signal in memory.
        DesignRelationshipWalkResult design_result;
        std::unordered_map<IdentityKey, CompactScopeRecord, IdentityKeyHash> design_records;
        size_t design_scanned_count = 0;
        if (want_design) {
            constexpr std::size_t kDesignObjectBudget = 100000;
            design_result = walk_design_relationships(
                requested_path, level, kDesignObjectBudget, ctx.resources);
            if (!requested_path.empty() && !design_result.root_found) {
                if (!want_wave || !wave_root_found) {
                    return make_handler_error(
                        "SCOPE_NOT_FOUND",
                        want_wave
                            ? ("scope not found in waveform or design: " + requested_path)
                            : ("design scope not found: " + requested_path),
                        {{"invalid_arg", "args.path"},
                         {"missing_name", requested_path},
                         {"missing_resource", want_wave ? "scope" : "design scope"},
                         {"expected", want_wave
                             ? "existing waveform or design scope path; use an empty path only for roots"
                             : "existing design scope path; use an empty path only for roots"},
                         {"correct_example", {{"api_version", "xdebug.v1"},
                                               {"action", "scope.list"},
                                               {"target", {{"session_id", "wave0"}}},
                                               {"args", {{"path", "top"},
                                                         {"level", 0}}}}},
                         {"next_actions", Json::array({"Call scope.roots to discover valid root paths."})}});
                }
            }
        }
        auto populate_design_records = [&]() {
            design_records.clear();
            design_scanned_count = 0;
            if (!want_design) return;
            design_records.reserve(design_result.items.size());
            for (const auto& item : design_result.items) {
                const std::string rel_name = relative_name(item.path, path);
                if (rel_name.empty()) continue;
                ++design_scanned_count;
                if (kind != "all" && kind != item.kind) continue;
                if (!include_globs.empty() &&
                    !matches_any(include_globs, rel_name)) {
                    continue;
                }
                if (!exclude_globs.empty() &&
                    matches_any(exclude_globs, rel_name)) {
                    continue;
                }
                const bool is_traceable =
                    item.kind == "module" || item.kind == "interface" ||
                    item.kind == "port" || item.kind == "signal" ||
                    item.kind == "mpport";
                IdentityKey id{item.kind, item.path};
                auto existing = design_records.find(id);
                if (existing == design_records.end()) {
                    CompactScopeRecord rec;
                    rec.kind = item.kind;
                    rec.sort_name = rel_name;
                    if (item.name != rel_name) rec.display_name = item.name;
                    const std::string default_path =
                        path.empty() ? rel_name : (path + "." + rel_name);
                    if (item.path != default_path) rec.explicit_path = item.path;
                    rec.module_name = item.module_name;
                    rec.direction = item.direction;
                    rec.array_path = item.array_path;
                    rec.flags = kSourceDesign | (is_traceable ? kTraceable : 0U);
                    design_records.emplace(std::move(id), std::move(rec));
                } else {
                    existing->second.flags |= kSourceDesign;
                    if (is_traceable) existing->second.flags |= kTraceable;
                }
            }
        };

        size_t wave_scanned_count = 0;
        BoundedScopeCollector collector(max_rows);
        using LocalSeenSet = std::unordered_set<IdentityKey, IdentityKeyHash>;
        // Active scopes along the current DFS ancestor stack: maps scope_path
        // to its live local dedup set. When every child group obeys the strict
        // single-segment child invariant (`parent + "." + leaf`, unique per
        // group) and every emitted item belongs to an active ancestor scope,
        // sibling subtrees are path-disjoint so completed sibling sets are
        // freed immediately with O(depth) memory. If a non-monotonic child
        // path or cross-sibling emission occurs:
        // - before any sibling scope has completed, live sets are promoted
        //   losslessly into global_wave_seen in place;
        // - after a sibling scope has already completed and released its
        //   local_seen, the waveform pass aborts cleanly and restarts once
        //   from scratch in full global_wave_seen mode (at most 2 passes) so
        //   deduplication stays 100% exact.
        std::unordered_map<std::string, LocalSeenSet*> active_scope_seen;
        std::unordered_set<npiFsdbScopeHandle> active_scope_handles;
        bool use_global_dedup = false;
        bool any_scope_completed = false;
        bool need_global_restart = false;
        LocalSeenSet global_wave_seen;
        std::unordered_set<std::string> declared_composite_objects;

        auto promote_to_global_dedup = [&]() {
            if (use_global_dedup) return;
            use_global_dedup = true;
            for (auto& kv : active_scope_seen) {
                for (const auto& id : *kv.second) {
                    global_wave_seen.insert(id);
                }
                LocalSeenSet().swap(*kv.second);
            }
        };

        auto ensure_global_dedup = [&]() -> bool {
            if (use_global_dedup) return true;
            if (!any_scope_completed) {
                promote_to_global_dedup();
                return true;
            }
            need_global_restart = true;
            return false;
        };

        auto is_strict_child_scope_path =
            [](const std::string& parent_scope_path,
               const std::string& child_scope_path) -> bool {
                if (child_scope_path.empty()) return false;
                if (parent_scope_path.empty()) {
                    return child_scope_path.find('.') == std::string::npos;
                }
                if (child_scope_path.size() <= parent_scope_path.size() + 1) {
                    return false;
                }
                if (child_scope_path.compare(
                        0, parent_scope_path.size(), parent_scope_path) != 0) {
                    return false;
                }
                if (child_scope_path[parent_scope_path.size()] != '.') {
                    return false;
                }
                return child_scope_path.find(
                           '.', parent_scope_path.size() + 1) == std::string::npos;
            };

        struct ScopedActiveScopeSeen {
            std::unordered_map<std::string, LocalSeenSet*>& active;
            bool& any_completed;
            LocalSeenSet& local_ref;
            std::string key;
            bool owns = false;
            ScopedActiveScopeSeen(
                std::unordered_map<std::string, LocalSeenSet*>& active_map,
                bool& completed_flag,
                const std::string& scope_key,
                LocalSeenSet& local_set)
                : active(active_map),
                  any_completed(completed_flag),
                  local_ref(local_set),
                  key(scope_key) {
                if (active.find(key) == active.end()) {
                    active.emplace(key, &local_set);
                    owns = true;
                }
            }
            ~ScopedActiveScopeSeen() {
                if (owns) {
                    if (!local_ref.empty()) {
                        any_completed = true;
                    }
                    active.erase(key);
                }
            }
        };

        struct ScopedActiveHandles {
            std::unordered_set<npiFsdbScopeHandle>& active;
            std::vector<npiFsdbScopeHandle> owned;
            explicit ScopedActiveHandles(
                std::unordered_set<npiFsdbScopeHandle>& active_set)
                : active(active_set) {}
            bool try_enter(npiFsdbScopeHandle handle) {
                if (!active.insert(handle).second) return false;
                owned.push_back(handle);
                return true;
            }
            ~ScopedActiveHandles() {
                for (npiFsdbScopeHandle handle : owned) {
                    active.erase(handle);
                }
            }
        };

        auto parent_scope_of = [](const std::string& full_path) -> std::string {
            const size_t dot = full_path.rfind('.');
            return dot == std::string::npos
                ? std::string()
                : full_path.substr(0, dot);
        };

        auto emit_wave_item = [&](CompactScopeRecord&& rec) {
            if (need_global_restart) return;
            if (rec.sort_name.empty()) return;
            ++wave_scanned_count;
            if (kind != "all" && kind != rec.kind) return;
            if (!include_globs.empty() &&
                !matches_any(include_globs, rec.sort_name)) {
                return;
            }
            if (!exclude_globs.empty() &&
                matches_any(exclude_globs, rec.sort_name)) {
                return;
            }
            const std::string item_path = rec.resolved_path(path);
            IdentityKey id{rec.kind, item_path};

            if (!use_global_dedup) {
                const std::string parent_path = parent_scope_of(item_path);
                auto active_it = active_scope_seen.find(parent_path);
                if (active_it != active_scope_seen.end()) {
                    if (!global_wave_seen.empty() &&
                        global_wave_seen.find(id) != global_wave_seen.end()) {
                        return;
                    }
                    if (!active_it->second->emplace(id).second) return;
                } else {
                    if (!ensure_global_dedup()) return;
                    if (!global_wave_seen.emplace(id).second) return;
                }
            } else {
                if (!global_wave_seen.emplace(id).second) return;
            }

            if (want_design) {
                auto found = design_records.find(id);
                if (found != design_records.end()) {
                    // Wave is primary in merged mode; keep the first wave
                    // record for a given (kind, path) and merge design's source
                    // & capability flags onto it.
                    if ((found->second.flags & kSourceWave) != 0U) {
                        return;
                    }
                    const std::uint8_t design_flags = found->second.flags;
                    rec.flags |= (design_flags & (kSourceDesign | kQueryable | kTraceable));
                    found->second = std::move(rec);
                    return;
                }
            }
            collector.add(std::move(rec));
        };

        auto add_signals = [&](npiFsdbScopeHandle scope,
                               const std::string& scope_path) {
            xdebug::FsdbSigIterGuard iter(npi_fsdb_iter_sig(scope));
            if (!iter) return;
            std::size_t step = 0;
            while (!need_global_restart) {
                npiFsdbSigHandle signal = npi_fsdb_iter_sig_next(iter.get());
                if (!signal) break;
                if ((++step & 255U) == 0) ctx.checkpoint();
                const std::string full_name = fsdb_signal_string(
                    npiFsdbSigFullName, signal);
                int member_direction = npiFsdbDirNone;
                const bool member_has_direction = fsdb_signal_integer(
                    npiFsdbSigDirection, signal, member_direction);
                npiFsdbSigHandle declared_signal = signal;
                while (npiFsdbSigHandle parent =
                           npi_fsdb_parent_sig(declared_signal)) {
                    declared_signal = parent;
                }
                if (declared_signal != signal) {
                    const std::string declared_full_name =
                        fsdb_signal_string(
                            npiFsdbSigFullName, declared_signal);
                    const std::string declared_name =
                        relative_name(declared_full_name, path);
                    if (declared_composite_objects.insert(
                            declared_name).second) {
                        int declared_direction = npiFsdbDirNone;
                        const bool declared_has_direction =
                            fsdb_signal_integer(
                                npiFsdbSigDirection,
                                declared_signal,
                                declared_direction);
                        int declared_width_value = 0;
                        const bool declared_has_width =
                            fsdb_signal_integer(
                                npiFsdbSigRangeSize,
                                declared_signal,
                                declared_width_value) &&
                            declared_width_value > 0;
                        if (declared_has_direction &&
                            (declared_direction == npiFsdbDirInput ||
                             declared_direction == npiFsdbDirOutput ||
                             declared_direction == npiFsdbDirInout)) {
                            const std::string direction_name =
                                declared_direction == npiFsdbDirInput
                                    ? "input"
                                    : declared_direction == npiFsdbDirOutput
                                        ? "output" : "inout";
                            emit_wave_item(
                                make_wave_port(declared_name, direction_name,
                                               declared_has_width,
                                               declared_width_value));
                        } else if (
                            member_has_direction &&
                            (member_direction == npiFsdbDirInput ||
                             member_direction == npiFsdbDirOutput ||
                             member_direction == npiFsdbDirInout)) {
                            emit_wave_item(
                                make_wave_port(declared_name, "interface",
                                               false, 0));
                        } else {
                            emit_wave_item(
                                make_wave_signal(declared_name,
                                                 declared_has_width,
                                                 declared_width_value));
                        }
                    }
                    continue;
                }
                const std::string scope_relative_name =
                    relative_name(full_name, scope_path);
                const size_t separator =
                    scope_relative_name.find('.');
                if (separator != std::string::npos) {
                    const std::string candidate_path =
                        scope_path + "." +
                        scope_relative_name.substr(0, separator);
                    npiFsdbScopeHandle candidate_scope =
                        npi_fsdb_scope_by_name(
                            g_fsdb_file, candidate_path.c_str(), nullptr);
                    if (!candidate_scope ||
                        is_interface_instance_scope(candidate_scope) ||
                        is_interface_port_scope(candidate_scope)) {
                        const std::string interface_name =
                            relative_name(candidate_path, path);
                        if (declared_composite_objects.insert(
                                interface_name).second) {
                            emit_wave_item(
                                make_wave_port(interface_name, "interface",
                                               false, 0));
                        }
                        continue;
                    }
                }
                const std::string name = relative_name(full_name, path);
                int width_value = 0;
                const bool has_width = fsdb_signal_integer(
                    npiFsdbSigRangeSize, signal, width_value) &&
                    width_value > 0;
                if (member_has_direction &&
                    (member_direction == npiFsdbDirInput ||
                     member_direction == npiFsdbDirOutput ||
                     member_direction == npiFsdbDirInout)) {
                    const std::string direction_name =
                        member_direction == npiFsdbDirInput ? "input" :
                        member_direction == npiFsdbDirOutput
                            ? "output" : "inout";
                    emit_wave_item(
                        make_wave_port(name, direction_name,
                                       has_width, width_value));
                } else {
                    emit_wave_item(
                        make_wave_signal(name, has_width, width_value));
                }
            }
        };

        struct ScopeVisitGroup {
            std::string scope_path;
            std::vector<std::pair<npiFsdbScopeHandle, int>> entries;
        };

        auto append_grouped_scope = [&](
                                        std::vector<ScopeVisitGroup>& groups,
                                        std::unordered_map<std::string, size_t>& group_index,
                                        const std::string& child_path,
                                        npiFsdbScopeHandle handle,
                                        int child_depth) {
            auto it = group_index.find(child_path);
            if (it == group_index.end()) {
                const size_t pos = groups.size();
                group_index.emplace(child_path, pos);
                ScopeVisitGroup g;
                g.scope_path = child_path;
                g.entries.emplace_back(handle, child_depth);
                groups.push_back(std::move(g));
            } else {
                groups[it->second].entries.emplace_back(handle, child_depth);
            }
        };

        std::function<void(ScopeVisitGroup)> visit_scope_group;
        visit_scope_group = [&](ScopeVisitGroup group) {
            if (need_global_restart) return;
            ctx.checkpoint();
            LocalSeenSet local_seen;
            ScopedActiveScopeSeen active_guard(
                active_scope_seen, any_scope_completed,
                group.scope_path, local_seen);
            ScopedActiveHandles handle_guard(active_scope_handles);

            std::vector<ScopeVisitGroup> child_groups;
            {
                std::unordered_map<std::string, size_t> child_group_index;
                for (size_t idx = 0; idx < group.entries.size(); ++idx) {
                    if (need_global_restart) return;
                    const npiFsdbScopeHandle scope = group.entries[idx].first;
                    const int entered_depth = group.entries[idx].second;
                    if (!handle_guard.try_enter(scope)) continue;
                    ctx.checkpoint();
                    add_signals(scope, group.scope_path);
                    if (need_global_restart) return;
                    xdebug::FsdbScopeIterGuard iter(
                        npi_fsdb_iter_child_scope(scope));
                    if (!iter) continue;
                    while (!need_global_restart) {
                        npiFsdbScopeHandle child =
                            npi_fsdb_iter_scope_next(iter.get());
                        if (!child) break;
                        ctx.checkpoint();
                        if (is_module_scope(child)) {
                            const std::string full_name = fsdb_scope_string(
                                npiFsdbScopeFullName, child);
                            const std::string name =
                                relative_name(full_name, path);
                            const std::string module_name = fsdb_scope_string(
                                npiFsdbScopeDefName, child);
                            emit_wave_item(make_wave_module(name, module_name));
                            if (need_global_restart) return;
                            if (entered_depth < level) {
                                if (full_name == group.scope_path) {
                                    group.entries.emplace_back(
                                        child, entered_depth + 1);
                                } else {
                                    append_grouped_scope(
                                        child_groups, child_group_index,
                                        full_name, child, entered_depth + 1);
                                }
                            }
                        } else if (is_interface_instance_scope(child)) {
                            const std::string full_name = fsdb_scope_string(
                                npiFsdbScopeFullName, child);
                            const std::string name =
                                relative_name(full_name, path);
                            emit_wave_item(make_wave_signal(name, false, 0));
                        } else if (is_interface_port_scope(child)) {
                            const std::string full_name = fsdb_scope_string(
                                npiFsdbScopeFullName, child);
                            const std::string name =
                                relative_name(full_name, path);
                            emit_wave_item(
                                make_wave_port(name, "interface", false, 0));
                        } else {
                            const std::string child_path = fsdb_scope_string(
                                npiFsdbScopeFullName, child);
                            if (child_path == group.scope_path) {
                                group.entries.emplace_back(child, entered_depth);
                            } else {
                                append_grouped_scope(
                                    child_groups, child_group_index,
                                    child_path, child, entered_depth);
                            }
                        }
                    }
                }
            }
            // Release current group's handle vector capacity before recursing.
            std::vector<std::pair<npiFsdbScopeHandle, int>>().swap(group.entries);
            if (!use_global_dedup) {
                for (const auto& cg : child_groups) {
                    if (!is_strict_child_scope_path(
                            group.scope_path, cg.scope_path)) {
                        if (!ensure_global_dedup()) return;
                        break;
                    }
                }
            }
            for (auto& child_group : child_groups) {
                if (need_global_restart) return;
                visit_scope_group(std::move(child_group));
            }
        };

        for (int attempt = 0; attempt < 2; ++attempt) {
            populate_design_records();
            wave_scanned_count = 0;
            collector = BoundedScopeCollector(max_rows);
            active_scope_seen.clear();
            active_scope_handles.clear();
            global_wave_seen.clear();
            declared_composite_objects.clear();
            use_global_dedup = (attempt > 0);
            any_scope_completed = false;
            need_global_restart = false;

            if (want_wave && root_scope &&
                !is_interface_instance_scope(root_scope) &&
                !is_interface_port_scope(root_scope)) {
                ScopeVisitGroup root_group;
                root_group.scope_path =
                    fsdb_scope_string(npiFsdbScopeFullName, root_scope);
                root_group.entries.emplace_back(root_scope, 0);
                visit_scope_group(std::move(root_group));
            } else if (want_wave && !root_scope) {
                LocalSeenSet top_local_seen;
                ScopedActiveScopeSeen top_guard(
                    active_scope_seen, any_scope_completed,
                    path, top_local_seen);
                std::vector<ScopeVisitGroup> top_groups;
                {
                    std::unordered_map<std::string, size_t> top_group_index;
                    xdebug::FsdbScopeIterGuard iter(
                        npi_fsdb_iter_top_scope(g_fsdb_file));
                    if (!iter) {
                        return make_handler_error(
                            "SCOPE_LIST_FAILED",
                            "failed to list waveform roots",
                            {{"missing_resource", "waveform scope roots"}});
                    }
                    while (!need_global_restart) {
                        npiFsdbScopeHandle top =
                            npi_fsdb_iter_scope_next(iter.get());
                        if (!top) break;
                        ctx.checkpoint();
                        if (is_module_scope(top)) {
                            const std::string full_name = fsdb_scope_string(
                                npiFsdbScopeFullName, top);
                            const std::string name = relative_name(full_name, path);
                            const std::string module_name = fsdb_scope_string(
                                npiFsdbScopeDefName, top);
                            emit_wave_item(make_wave_module(name, module_name));
                            if (need_global_restart) break;
                            if (level > 0) {
                                append_grouped_scope(
                                    top_groups, top_group_index,
                                    full_name, top, 1);
                            }
                        } else if (is_interface_instance_scope(top)) {
                            const std::string full_name = fsdb_scope_string(
                                npiFsdbScopeFullName, top);
                            const std::string name = relative_name(full_name, path);
                            emit_wave_item(make_wave_signal(name, false, 0));
                        } else if (is_interface_port_scope(top)) {
                            const std::string full_name = fsdb_scope_string(
                                npiFsdbScopeFullName, top);
                            const std::string name = relative_name(full_name, path);
                            emit_wave_item(
                                make_wave_port(name, "interface", false, 0));
                        } else if (level > 0) {
                            const std::string full_name = fsdb_scope_string(
                                npiFsdbScopeFullName, top);
                            append_grouped_scope(
                                top_groups, top_group_index,
                                full_name, top, 1);
                        }
                    }
                }
                if (!need_global_restart && !use_global_dedup) {
                    for (const auto& tg : top_groups) {
                        if (!is_strict_child_scope_path("", tg.scope_path)) {
                            (void)ensure_global_dedup();
                            break;
                        }
                    }
                }
                for (auto& top_group : top_groups) {
                    if (need_global_restart) break;
                    visit_scope_group(std::move(top_group));
                }
            }

            if (!need_global_restart) {
                break;
            }
        }

        const size_t wave_visited_count = wave_scanned_count;
        const size_t scanned_row_count =
            wave_scanned_count + design_scanned_count;

        for (auto& kv : design_records) {
            collector.add(std::move(kv.second));
        }

        const std::vector<CompactScopeRecord> kept_items =
            collector.finish_sorted();
        const size_t matched_row_count = collector.matched_count();
        const size_t total_module_count = collector.total_module_count();
        const size_t total_port_count = collector.total_port_count();
        const size_t total_signal_count = collector.total_signal_count();

        Json modules = Json::array();
        Json ports = Json::array();
        Json signals = Json::array();
        Json interfaces = Json::array();
        Json interface_arrays = Json::array();
        Json gen_scopes = Json::array();
        Json internal_scopes = Json::array();
        Json modports = Json::array();
        Json mpports = Json::array();
        for (const CompactScopeRecord& item : kept_items) {
            Json value = item.to_json(path);
            if (item.kind == "module") modules.push_back(std::move(value));
            else if (item.kind == "port") ports.push_back(std::move(value));
            else if (item.kind == "signal") signals.push_back(std::move(value));
            else if (item.kind == "interface") interfaces.push_back(std::move(value));
            else if (item.kind == "interface_array") interface_arrays.push_back(std::move(value));
            else if (item.kind == "gen_scope") gen_scopes.push_back(std::move(value));
            else if (item.kind == "internal_scope") internal_scopes.push_back(std::move(value));
            else if (item.kind == "modport") modports.push_back(std::move(value));
            else if (item.kind == "mpport") mpports.push_back(std::move(value));
        }

        const size_t returned_row_count =
            modules.size() + ports.size() + signals.size() + interfaces.size() +
            interface_arrays.size() + gen_scopes.size() + internal_scopes.size() +
            modports.size() + mpports.size();
        const bool truncated = returned_row_count < matched_row_count;
        Json out;
        out["summary"] = {
            {"path", path},
            {"source", source},
            {"level", level},
            {"kind", kind},
            {"visited_count", static_cast<int>(
                wave_visited_count + design_result.visited_count)},
            {"scanned_row_count", static_cast<int>(scanned_row_count)},
            {"returned_module_count", static_cast<int>(modules.size())},
            {"returned_port_count", static_cast<int>(ports.size())},
            {"returned_signal_count", static_cast<int>(signals.size())},
            {"total_module_count", static_cast<int>(total_module_count)},
            {"total_port_count", static_cast<int>(total_port_count)},
            {"total_signal_count", static_cast<int>(total_signal_count)}
        };
        if (!include_patterns.empty()) out["summary"]["include_patterns"] = include_patterns;
        if (!exclude_patterns.empty()) out["summary"]["exclude_patterns"] = exclude_patterns;
        xdebug_core::set_completeness(
            out["summary"],
            !design_result.budget_exhausted,
            !design_result.budget_exhausted,
            truncated || design_result.budget_exhausted,
            matched_row_count,
            returned_row_count,
            design_result.budget_exhausted
                ? std::vector<std::string>{"analysis_objects"}
                : truncated
                    ? std::vector<std::string>{"response_rows"}
                    : std::vector<std::string>{});
        if (!modules.empty()) out["modules"] = modules;
        if (!ports.empty()) out["ports"] = ports;
        if (!signals.empty()) out["signals"] = signals;
        if (!interfaces.empty()) out["interfaces"] = interfaces;
        if (!interface_arrays.empty()) out["interface_arrays"] = interface_arrays;
        if (!gen_scopes.empty()) out["gen_scopes"] = gen_scopes;
        if (!internal_scopes.empty()) out["internal_scopes"] = internal_scopes;
        if (!modports.empty()) out["modports"] = modports;
        if (!mpports.empty()) out["mpports"] = mpports;
        return out;
    }

    std::string render_xout(const Json& response) const override {
        Json projected = response;
        projected["summary"] = project_xout_summary_fields(
            response.value("summary", Json::object()),
            {"path", "source", "level", "kind", "scan_complete",
             "analysis_complete", "response_truncated", "total_count",
             "returned_count", "truncation_scopes"});
        return render_tabular_xout(action_name(), projected);
    }
};

}  // namespace

std::unique_ptr<EngineActionHandler> make_scope_list_handler() {
    return std::unique_ptr<EngineActionHandler>(new ScopeListHandler);
}

}  // namespace xdebug_design
