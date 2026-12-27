#include "coverage/ucapi_backend.h"

#include "coverage/coverage_ref.h"
#include "coverage/ucapi_loader.h"
#include "core/errors.h"
#include "core/fs.h"

#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

namespace xcov {

namespace {

constexpr std::array<MetricKind, 6> kNonFunctionalMetrics = {
    MetricKind::Line,      MetricKind::Toggle, MetricKind::Branch,
    MetricKind::Condition, MetricKind::Fsm,    MetricKind::Assert,
};

constexpr std::array<MetricKind, 5> kCodeMetrics = {
    MetricKind::Line, MetricKind::Toggle, MetricKind::Branch,
    MetricKind::Condition, MetricKind::Fsm,
};

inline bool debug_enabled() {
    static const bool enabled = std::getenv("XCOV_CPP_DEBUG") != nullptr;
    return enabled;
}

std::string safe_str(char* text) {
    return text == nullptr ? std::string() : std::string(text);
}

bool is_directory(const std::string& path) {
    struct stat info;
    return ::stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

bool is_leaf_type(int type) {
    switch (type) {
        case ucapi::kBlock:
        case ucapi::kSequence:
        case ucapi::kCrossObj:
        case ucapi::kIntegerValue:
        case ucapi::kScalarValue:
        case ucapi::kVectorValue:
        case ucapi::kValueSet:
            return true;
        default:
            return false;
    }
}

bool metric_kind_from_key(const std::string& key, MetricKind* out) {
    if (key == "line") { *out = MetricKind::Line; return true; }
    if (key == "toggle") { *out = MetricKind::Toggle; return true; }
    if (key == "branch") { *out = MetricKind::Branch; return true; }
    if (key == "condition") { *out = MetricKind::Condition; return true; }
    if (key == "fsm") { *out = MetricKind::Fsm; return true; }
    if (key == "assert") { *out = MetricKind::Assert; return true; }
    if (key == "functional") { *out = MetricKind::Functional; return true; }
    return false;
}

bool is_scope_descendant(const std::string& candidate,
                         const std::string& root) {
    return candidate == root ||
           (candidate.size() > root.size() &&
            candidate.compare(0, root.size(), root) == 0 &&
            candidate[root.size()] == '.');
}

struct ScopedHandle {
    const UcapiLibrary& api;
    ucapi::Handle handle;
    ScopedHandle(const UcapiLibrary& a, ucapi::Handle h) : api(a), handle(h) {}
    ~ScopedHandle() {
        if (handle != nullptr) api.release(handle);
    }
    ScopedHandle(const ScopedHandle&) = delete;
    ScopedHandle& operator=(const ScopedHandle&) = delete;
};

MetricAggregate read_direct_region(const UcapiLibrary& api,
                                   ucapi::Handle inst,
                                   ucapi::Handle metric_hdl,
                                   ucapi::Handle test) {
    MetricAggregate agg;
    if (inst == nullptr || metric_hdl == nullptr) return agg;
    ucapi::Handle region =
        api.get_qualified_handle(inst, metric_hdl, ucapi::kIdentity);
    if (region == nullptr) return agg;
    const long cov = api.get(region, nullptr, test, ucapi::kCovered);
    const long able = api.get(region, nullptr, test, ucapi::kCoverable);
    api.release(region);
    if (cov > 0) agg.covered = cov;
    if (able > 0) agg.coverable = able;
    return agg;
}

// URG/xcov counts FSM transitions only (states are excluded from the score).
// Check the FSM region coverable first to skip FSM-less scopes in O(1).
MetricAggregate read_fsm_region(const UcapiLibrary& api,
                                ucapi::Handle inst,
                                ucapi::Handle fsm_metric,
                                ucapi::Handle test) {
    MetricAggregate agg;
    if (inst == nullptr || fsm_metric == nullptr) return agg;
    ucapi::Handle region =
        api.get_qualified_handle(inst, fsm_metric, ucapi::kIdentity);
    if (region == nullptr) return agg;
    const long reg_able = api.get(region, nullptr, test, ucapi::kCoverable);
    const long reg_cov = api.get(region, nullptr, test, ucapi::kCovered);
    if (reg_able > 0 || reg_cov > 0) {
        ucapi::Handle objects = api.iterate(region, ucapi::kObjects);
        if (objects != nullptr) {
            ucapi::Handle obj;
            while ((obj = api.scan(objects)) != nullptr) {
                const int type = api.get(obj, region, nullptr, ucapi::kType);
                if (type == ucapi::kContainer) {
                    ucapi::Handle inner = api.iterate(obj, ucapi::kObjects);
                    if (inner != nullptr) {
                        ucapi::Handle child;
                        while ((child = api.scan(inner)) != nullptr) {
                            const char* cname =
                                api.get_str(child, ucapi::kName);
                            if (cname != nullptr &&
                                std::strcmp(cname, "transitions") == 0) {
                                const long cov = api.get(child, region, test,
                                                         ucapi::kCovered);
                                const long able = api.get(child, region, test,
                                                          ucapi::kCoverable);
                                if (cov > 0) agg.covered += cov;
                                if (able > 0) agg.coverable += able;
                            }
                        }
                        api.release(inner);
                    }
                } else if (is_leaf_type(type)) {
                    const long cov =
                        api.get(obj, region, test, ucapi::kCovered);
                    const long able =
                        api.get(obj, region, test, ucapi::kCoverable);
                    if (cov > 0) agg.covered += cov;
                    if (able > 0) agg.coverable += able;
                }
            }
            api.release(objects);
        }
    }
    api.release(region);
    return agg;
}

bool ref_matches(const nlohmann::json& row, const std::string& wanted) {
    return coverage_ref(row) == wanted;
}

bool ref_hash_key(const std::string& coverage_ref_value, RefHashKey* key) {
    static const std::string kPrefix = "xcovref.v1:";
    if (coverage_ref_value.compare(0, kPrefix.size(), kPrefix) != 0) {
        return false;
    }
    const std::string hex = coverage_ref_value.substr(kPrefix.size());
    if (hex.size() != 64) return false;
    auto nibble = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
    };
    for (std::size_t index = 0; index < 32; ++index) {
        const int high = nibble(hex[index * 2]);
        const int low = nibble(hex[index * 2 + 1]);
        if (high < 0 || low < 0) return false;
        key->bytes[index] = static_cast<unsigned char>((high << 4) | low);
    }
    return true;
}

// Single-pass subtree leaf search: stops immediately on an exact canonical path
// match while recording up to 2 bare-name fallback candidates.
bool find_leaf_in_subtree_combined(
    const UcapiLibrary& api, ucapi::Handle obj, ucapi::Handle region,
    const std::string& scope_prefix, const std::string& wanted_full,
    const std::string& parent_path, ucapi::Handle* exact_out,
    std::string* exact_full_out, std::vector<ucapi::Handle>* bare_candidates,
    std::vector<std::string>* bare_full_names) {
    const int type = api.get(obj, region, nullptr, ucapi::kType);
    const std::string name = safe_str(api.get_str(obj, ucapi::kName));
    const std::string path =
        parent_path.empty() ? name : parent_path + "." + name;
    if (is_leaf_type(type)) {
        const std::string full = scope_prefix + path;
        if (full == wanted_full) {
            *exact_out = api.make_persistent(obj);
            if (exact_full_out != nullptr) *exact_full_out = full;
            return true;
        }
        if (bare_candidates != nullptr && name == wanted_full) {
            if (bare_candidates->size() < 2) {
                bare_candidates->push_back(api.make_persistent(obj));
                if (bare_full_names != nullptr) bare_full_names->push_back(full);
            }
        }
        return false;
    }
    if (type != ucapi::kContainer) return false;
    ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
    if (kids == nullptr) return false;
    ucapi::Handle kid;
    bool found = false;
    while (!found && (kid = api.scan(kids)) != nullptr) {
        found = find_leaf_in_subtree_combined(
            api, kid, region, scope_prefix, wanted_full, path, exact_out,
            exact_full_out, bare_candidates, bare_full_names);
    }
    api.release(kids);
    return found;
}

bool find_leaf_by_locator(const UcapiLibrary& api, ucapi::Handle metric_hdl,
                          const ScopeInfo& scope, const std::string& name,
                          ucapi::Handle* out_obj, ucapi::Handle* out_region,
                          std::string* out_full_name = nullptr) {
    if (metric_hdl == nullptr || scope.handle == nullptr) return false;
    ucapi::Handle region =
        api.get_qualified_handle(scope.handle, metric_hdl, ucapi::kIdentity);
    if (region == nullptr) return false;
    ucapi::Handle objects = api.iterate(region, ucapi::kObjects);
    if (objects == nullptr) {
        api.release(region);
        return false;
    }
    ucapi::Handle exact = nullptr;
    std::string exact_full;
    std::vector<ucapi::Handle> bare_candidates;
    std::vector<std::string> bare_full_names;
    const std::string scope_prefix = scope.full_name + ".";
    ucapi::Handle object;
    while ((object = api.scan(objects)) != nullptr) {
        if (find_leaf_in_subtree_combined(api, object, region, scope_prefix,
                                          name, "", &exact, &exact_full,
                                          &bare_candidates, &bare_full_names)) {
            break;
        }
    }
    api.release(objects);
    if (exact != nullptr) {
        for (ucapi::Handle h : bare_candidates) api.release(h);
        *out_obj = exact;
        *out_region = region;
        if (out_full_name != nullptr) *out_full_name = exact_full;
        return true;
    }
    if (bare_candidates.size() == 1) {
        *out_obj = bare_candidates.front();
        *out_region = region;
        if (out_full_name != nullptr && !bare_full_names.empty()) {
            *out_full_name = bare_full_names.front();
        }
        return true;
    }
    for (ucapi::Handle h : bare_candidates) api.release(h);
    api.release(region);
    return false;
}

void write_persistent_annotation(const UcapiLibrary& api, ucapi::Handle obj,
                                 ucapi::Handle region, ucapi::Handle test,
                                 const std::string& reason,
                                 bool already_persistent) {
    if (reason.empty()) return;
    ucapi::Handle target =
        already_persistent ? obj : api.make_persistent(obj);
    api.set_annotation(target, "cov_comment", reason.c_str());
    api.set_durable(region, test, target, 1);
    if (!already_persistent) api.release(target);
}

std::size_t clear_subtree_leaves(const UcapiLibrary& api, ucapi::Handle obj,
                                 ucapi::Handle region, ucapi::Handle test) {
    const int type = api.get(obj, region, nullptr, ucapi::kType);
    if (is_leaf_type(type)) {
        const int status = api.get(obj, region, test, ucapi::kCovStatus);
        if (status < 0 || (status & ucapi::kStatusExcludedAtReportTime) == 0) {
            return 0;
        }
        const int updated = status & ~ucapi::kStatusExcludedAtReportTime;
        return api.set(obj, region, test, ucapi::kCovStatus, updated) == 0 ? 1
                                                                           : 0;
    }
    if (type != ucapi::kContainer) return 0;
    std::size_t changed = 0;
    ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
    if (kids == nullptr) return 0;
    ucapi::Handle kid;
    while ((kid = api.scan(kids)) != nullptr) {
        changed += clear_subtree_leaves(api, kid, region, test);
    }
    api.release(kids);
    return changed;
}

std::size_t set_direct_exclusion(const UcapiLibrary& api, ucapi::Handle obj,
                                 ucapi::Handle region, ucapi::Handle test,
                                 const std::string& reason, bool excluded,
                                 bool strict) {
    if (excluded && strict) {
        const long covered = api.get(obj, region, test, ucapi::kCovered);
        if (covered > 0) return 0;
    }
    const int status = api.get(obj, region, test, ucapi::kCovStatus);
    int updated = status < 0
                      ? (excluded ? ucapi::kStatusExcludedAtReportTime : 0)
                      : (excluded
                             ? status | ucapi::kStatusExcludedAtReportTime
                             : status & ~ucapi::kStatusExcludedAtReportTime);
    if (updated == status) return 0;
    if (api.set(obj, region, test, ucapi::kCovStatus, updated) != 0) return 0;
    if (excluded && !reason.empty()) {
        write_persistent_annotation(api, obj, region, test, reason,
                                    /*already_persistent=*/false);
    }
    return 1;
}

std::size_t exclude_leaf_node(const UcapiLibrary& api, ucapi::Handle obj,
                              ucapi::Handle region, ucapi::Handle test,
                              const std::string& reason, bool excluded,
                              bool strict, bool obj_is_persistent = false) {
    const int type = api.get(obj, region, test, ucapi::kType);
    if (type != ucapi::kContainer) {
        if (excluded && strict) {
            const long covered = api.get(obj, region, test, ucapi::kCovered);
            if (covered > 0) return 0;
        }
        const int status = api.get(obj, region, test, ucapi::kCovStatus);
        int updated = status < 0
                          ? (excluded ? ucapi::kStatusExcludedAtReportTime : 0)
                          : (excluded
                                 ? status | ucapi::kStatusExcludedAtReportTime
                                 : status & ~ucapi::kStatusExcludedAtReportTime);
        if (updated == status) return 0;
        if (api.set(obj, region, test, ucapi::kCovStatus, updated) != 0) {
            return 0;
        }
        if (excluded && !reason.empty()) {
            write_persistent_annotation(api, obj, region, test, reason,
                                        obj_is_persistent);
        }
        return 1;
    }
    std::size_t changed = 0;
    ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
    if (kids == nullptr) return 0;
    ucapi::Handle kid;
    while ((kid = api.scan(kids)) != nullptr) {
        changed += exclude_leaf_node(api, kid, region, test, reason, excluded,
                                     strict, /*obj_is_persistent=*/false);
    }
    api.release(kids);
    return changed;
}

bool is_toggle_signal_object(int object_type) {
    return object_type == ucapi::kTglNodeObject ||
           object_type == ucapi::kTglVectorObject ||
           object_type == ucapi::kTglArrayObject ||
           object_type == ucapi::kTglRangeObject;
}

bool is_fsm_located_object(int object_type) {
    return object_type == ucapi::kFsmObject ||
           object_type == ucapi::kFsmStateObject ||
           object_type == ucapi::kFsmTransitionObject;
}

bool is_cond_located_object(int object_type) {
    return object_type == ucapi::kCondCovContainerImplObject ||
           object_type == ucapi::kExprMonitoredObject ||
           object_type == ucapi::kCondSpecDefaultObject ||
           object_type == ucapi::kCondSpecObject;
}

bool is_branch_located_object(int object_type) {
    return object_type == ucapi::kBranchVectorObject ||
           object_type == ucapi::kBranchSpecObject;
}

// Single-pass Line collector (never throws UCAPI-CVG on covdbLineNo).
void collect_line_node(const UcapiLibrary& api, ucapi::Handle obj,
                       ucapi::Handle region, ucapi::Handle test,
                       const std::string& scope_name,
                       const std::string& parent_path,
                       UcapiBackend::CodeScan* scan, int inherited_line,
                       const std::string& block_file, int block_line,
                       const std::string& block_kind) {
    const int type = api.get(obj, region, nullptr, ucapi::kType);
    const std::string name = safe_str(api.get_str(obj, ucapi::kName));
    if (is_leaf_type(type)) {
        const long covered = api.get(obj, region, test, ucapi::kCovered);
        const long coverable = api.get(obj, region, test, ucapi::kCoverable);
        const std::string file = safe_str(api.get_str(obj, ucapi::kFileName));
        int line_no = api.get(obj, region, test, ucapi::kLineNo);
        if (line_no <= 0) line_no = inherited_line;
        if (coverable > 0 && covered == 0) {
            UcapiBackend::CodeGap gap;
            gap.name = name;
            gap.full_name = parent_path.empty()
                                ? scope_name + "." + name
                                : scope_name + "." + parent_path + "." + name;
            gap.metric = "line";
            gap.file = file;
            gap.line_no = line_no;
            gap.coverable = coverable;
            scan->gaps.push_back(std::move(gap));
        }
        UcapiBackend::LineLeaf leaf;
        leaf.name = name;
        leaf.file = file;
        leaf.line_no = line_no;
        leaf.covered = covered;
        leaf.coverable = coverable;
        const std::size_t dot = parent_path.rfind('.');
        leaf.parent_kind = dot == std::string::npos
                               ? parent_path
                               : parent_path.substr(dot + 1);
        leaf.block_file = block_file;
        leaf.block_line = block_line;
        leaf.block_kind = block_kind;
        scan->line_leaves.push_back(std::move(leaf));
        return;
    }
    if (type != ucapi::kContainer) return;
    const int raw_line = api.get(obj, region, test, ucapi::kLineNo);
    const int child_line = raw_line > 0 ? raw_line : inherited_line;
    std::string child_block_file = block_file;
    int child_block_line = block_line;
    std::string child_block_kind = block_kind;
    if (child_block_file.empty() || child_block_line <= 0) {
        child_block_file = safe_str(api.get_str(obj, ucapi::kFileName));
        child_block_line = raw_line;
        child_block_kind = name;
    }
    const std::string child_path =
        parent_path.empty() ? name : parent_path + "." + name;
    ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
    if (kids == nullptr) return;
    ucapi::Handle kid;
    while ((kid = api.scan(kids)) != nullptr) {
        collect_line_node(api, kid, region, test, scope_name, child_path, scan,
                          child_line, child_block_file, child_block_line,
                          child_block_kind);
    }
    api.release(kids);
}

// Single-pass Toggle collector with container coverable<=covered pruning and
// zero invalid covdbLineNo calls (only signal objects ot=13..16 support line).
void collect_toggle_node(const UcapiLibrary& api, ucapi::Handle obj,
                         ucapi::Handle region, ucapi::Handle test,
                         const std::string& scope_name,
                         const std::string& parent_path,
                         UcapiBackend::CodeScan* scan, int inherited_line,
                         const std::string& inherited_file) {
    const int type = api.get(obj, region, nullptr, ucapi::kType);
    if (is_leaf_type(type)) {
        const long covered = api.get(obj, region, test, ucapi::kCovered);
        const long coverable = api.get(obj, region, test, ucapi::kCoverable);
        if (coverable > 0 && covered == 0) {
            const std::string name = safe_str(api.get_str(obj, ucapi::kName));
            UcapiBackend::CodeGap gap;
            gap.name = name;
            gap.full_name = parent_path.empty()
                                ? scope_name + "." + name
                                : scope_name + "." + parent_path + "." + name;
            gap.metric = "toggle";
            gap.object_kind = (parent_path == "port" ||
                               parent_path.rfind("port.", 0) == 0)
                                  ? "port"
                                  : "signal";
            if (!inherited_file.empty()) {
                gap.file = inherited_file;
            } else {
                const std::string raw =
                    safe_str(api.get_str(obj, ucapi::kFileName));
                if (raw.rfind("File name not available", 0) != 0) {
                    gap.file = raw;
                }
            }
            gap.line_no = inherited_line;
            gap.coverable = coverable;
            scan->gaps.push_back(std::move(gap));
        }
        return;
    }
    if (type != ucapi::kContainer) return;
    // Prune 100%-covered toggle subtrees without descending into bits/edges.
    const long c_cov = api.get(obj, region, test, ucapi::kCovered);
    const long c_able = api.get(obj, region, test, ucapi::kCoverable);
    if (c_able <= c_cov) return;

    const std::string name = safe_str(api.get_str(obj, ucapi::kName));
    int child_line = inherited_line;
    std::string child_file = inherited_file;
    if (child_line <= 0 || child_file.empty()) {
        const int object_type =
            api.get_object_type != nullptr ? api.get_object_type(obj) : -1;
        if (is_toggle_signal_object(object_type)) {
            if (child_line <= 0) {
                const int line_no = api.get(obj, region, test, ucapi::kLineNo);
                if (line_no > 0) child_line = line_no;
            }
            if (child_file.empty()) {
                const std::string raw_file =
                    safe_str(api.get_str(obj, ucapi::kFileName));
                if (!raw_file.empty() &&
                    raw_file.rfind("File name not available", 0) != 0) {
                    child_file = raw_file;
                }
            }
        }
    }
    const std::string child_path =
        parent_path.empty() ? name : parent_path + "." + name;
    ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
    if (kids == nullptr) return;
    ucapi::Handle kid;
    while ((kid = api.scan(kids)) != nullptr) {
        collect_toggle_node(api, kid, region, test, scope_name, child_path,
                            scan, child_line, child_file);
    }
    api.release(kids);
}

// Single-pass FSM collector (skips covdbLineNo on ot=0 wrapper containers).
void collect_fsm_node(const UcapiLibrary& api, ucapi::Handle obj,
                      ucapi::Handle region, ucapi::Handle test,
                      const std::string& scope_name,
                      const std::string& parent_path,
                      UcapiBackend::CodeScan* scan, int inherited_line) {
    const int type = api.get(obj, region, nullptr, ucapi::kType);
    const int object_type =
        api.get_object_type != nullptr ? api.get_object_type(obj) : -1;
    if (is_leaf_type(type)) {
        const long covered = api.get(obj, region, test, ucapi::kCovered);
        const long coverable = api.get(obj, region, test, ucapi::kCoverable);
        if (coverable > 0 && covered == 0) {
            const std::string name = safe_str(api.get_str(obj, ucapi::kName));
            UcapiBackend::CodeGap gap;
            gap.name = name;
            gap.full_name = parent_path.empty()
                                ? scope_name + "." + name
                                : scope_name + "." + parent_path + "." + name;
            gap.metric = "fsm";
            const bool is_state =
                object_type == ucapi::kFsmStateObject ||
                parent_path == "states" ||
                (parent_path.size() > 7 &&
                 parent_path.compare(parent_path.size() - 7, 7, ".states") == 0);
            gap.object_kind = is_state ? "state" : "transition";
            gap.file = safe_str(api.get_str(obj, ucapi::kFileName));
            int line_no = is_fsm_located_object(object_type)
                              ? api.get(obj, region, test, ucapi::kLineNo)
                              : 0;
            if (line_no <= 0) line_no = inherited_line;
            gap.line_no = line_no;
            gap.coverable = coverable;
            scan->gaps.push_back(std::move(gap));
        }
        return;
    }
    if (type != ucapi::kContainer) return;
    const std::string name = safe_str(api.get_str(obj, ucapi::kName));
    int child_line = is_fsm_located_object(object_type)
                         ? api.get(obj, region, test, ucapi::kLineNo)
                         : 0;
    if (child_line <= 0) child_line = inherited_line;
    const std::string child_path =
        parent_path.empty() ? name : parent_path + "." + name;
    ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
    if (kids == nullptr) return;
    ucapi::Handle kid;
    while ((kid = api.scan(kids)) != nullptr) {
        collect_fsm_node(api, kid, region, test, scope_name, child_path, scan,
                         child_line);
    }
    api.release(kids);
}

// Single-pass Condition collector: populates both scan->gaps and
// scan->condition_groups simultaneously, skipping covdbLineNo on ot=0 wrappers.
void collect_condition_node(const UcapiLibrary& api, ucapi::Handle obj,
                            ucapi::Handle region, ucapi::Handle test,
                            const std::string& scope_name,
                            const std::string& parent_path,
                            UcapiBackend::CodeScan* scan, int inherited_line,
                            bool emit_gaps) {
    const int type = api.get(obj, region, nullptr, ucapi::kType);
    const int object_type =
        api.get_object_type != nullptr ? api.get_object_type(obj) : -1;
    const bool is_group =
        object_type == ucapi::kCondSpecDefaultObject ||
        object_type == ucapi::kExprMonitoredObject ||
        object_type == ucapi::kCondSpecObject;

    if (type == ucapi::kContainer) {
        const long c_cov = api.get(obj, region, test, ucapi::kCovered);
        const long c_able = api.get(obj, region, test, ucapi::kCoverable);
        if (c_able <= c_cov) return;
    }

    if (is_group) {
        const std::string name = safe_str(api.get_str(obj, ucapi::kName));
        UcapiBackend::DecisionGroup group;
        group.expression = name;
        group.file = safe_str(api.get_str(obj, ucapi::kFileName));
        group.line_no = api.get(obj, region, test, ucapi::kLineNo);
        const int child_line =
            group.line_no > 0 ? group.line_no : inherited_line;
        const std::string child_path =
            parent_path.empty() ? name : parent_path + "." + name;
        const bool child_emit_gaps = emit_gaps && (type == ucapi::kContainer);

        ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
        ucapi::Handle kid;
        while (kids != nullptr && (kid = api.scan(kids)) != nullptr) {
            const int kid_type = api.get(kid, region, nullptr, ucapi::kType);
            const int kid_ot =
                api.get_object_type != nullptr ? api.get_object_type(kid) : -1;
            if (kid_type == ucapi::kCrossObj &&
                kid_ot == ucapi::kCondCovContainerImplObject) {
                UcapiBackend::DecisionArm arm;
                arm.pattern = safe_str(api.get_str(kid, ucapi::kName));
                arm.expression = safe_str(api.get_str(kid, ucapi::kFullName));
                arm.line_no = api.get(kid, region, test, ucapi::kLineNo);
                arm.covered = api.get(kid, region, test, ucapi::kCovered);
                arm.coverable = api.get(kid, region, test, ucapi::kCoverable);
                group.covered += arm.covered;
                group.coverable += arm.coverable;
                if (child_emit_gaps && arm.coverable > 0 && arm.covered == 0) {
                    UcapiBackend::CodeGap gap;
                    gap.name = arm.pattern;
                    gap.full_name =
                        scope_name + "." + child_path + "." + arm.pattern;
                    gap.metric = "condition";
                    gap.file = safe_str(api.get_str(kid, ucapi::kFileName));
                    gap.line_no = arm.line_no > 0 ? arm.line_no : child_line;
                    gap.coverable = arm.coverable;
                    scan->gaps.push_back(std::move(gap));
                }
                group.arms.push_back(std::move(arm));
            } else {
                collect_condition_node(api, kid, region, test, scope_name,
                                       child_path, scan, child_line,
                                       child_emit_gaps);
            }
        }
        if (kids != nullptr) api.release(kids);
        if (group.coverable > group.covered) {
            group.missing_gaps = group.coverable - group.covered;
            scan->condition_groups.push_back(std::move(group));
        }
        return;
    }

    if (is_leaf_type(type)) {
        if (!emit_gaps) return;
        const long covered = api.get(obj, region, test, ucapi::kCovered);
        const long coverable = api.get(obj, region, test, ucapi::kCoverable);
        if (coverable > 0 && covered == 0) {
            const std::string name = safe_str(api.get_str(obj, ucapi::kName));
            UcapiBackend::CodeGap gap;
            gap.name = name;
            gap.full_name = parent_path.empty()
                                ? scope_name + "." + name
                                : scope_name + "." + parent_path + "." + name;
            gap.metric = "condition";
            gap.file = safe_str(api.get_str(obj, ucapi::kFileName));
            int line_no = is_cond_located_object(object_type)
                              ? api.get(obj, region, test, ucapi::kLineNo)
                              : 0;
            if (line_no <= 0) line_no = inherited_line;
            gap.line_no = line_no;
            gap.coverable = coverable;
            scan->gaps.push_back(std::move(gap));
        }
        return;
    }

    if (type != ucapi::kContainer) return;
    const std::string name = safe_str(api.get_str(obj, ucapi::kName));
    int child_line = is_cond_located_object(object_type)
                         ? api.get(obj, region, test, ucapi::kLineNo)
                         : 0;
    if (child_line <= 0) child_line = inherited_line;
    const std::string child_path =
        parent_path.empty() ? name : parent_path + "." + name;
    ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
    if (kids == nullptr) return;
    ucapi::Handle kid;
    while ((kid = api.scan(kids)) != nullptr) {
        collect_condition_node(api, kid, region, test, scope_name, child_path,
                               scan, child_line, emit_gaps);
    }
    api.release(kids);
}

std::string trim_ascii(const std::string& s) {
    std::size_t begin = 0;
    while (begin < s.size() &&
           std::isspace(static_cast<unsigned char>(s[begin]))) {
        ++begin;
    }
    std::size_t end = s.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(begin, end - begin);
}

// Single-pass Branch collector: populates both scan->gaps and
// scan->branch_groups without double-iterating kObjects.
void collect_branch_node(const UcapiLibrary& api, ucapi::Handle obj,
                         ucapi::Handle region, ucapi::Handle test,
                         const std::string& scope_name,
                         const std::string& parent_path,
                         UcapiBackend::CodeScan* scan, int inherited_line,
                         bool collect_groups, long* out_missing) {
    const int type = api.get(obj, region, nullptr, ucapi::kType);
    const int object_type =
        api.get_object_type != nullptr ? api.get_object_type(obj) : -1;
    if (is_leaf_type(type)) {
        const long covered = api.get(obj, region, test, ucapi::kCovered);
        const long coverable = api.get(obj, region, test, ucapi::kCoverable);
        if (out_missing != nullptr && coverable > covered) {
            *out_missing += coverable - covered;
        }
        if (coverable > 0 && covered == 0) {
            const std::string name = safe_str(api.get_str(obj, ucapi::kName));
            UcapiBackend::CodeGap gap;
            gap.name = name;
            gap.full_name = parent_path.empty()
                                ? scope_name + "." + name
                                : scope_name + "." + parent_path + "." + name;
            gap.metric = "branch";
            gap.file = safe_str(api.get_str(obj, ucapi::kFileName));
            int line_no = is_branch_located_object(object_type)
                              ? api.get(obj, region, test, ucapi::kLineNo)
                              : 0;
            if (line_no <= 0) line_no = inherited_line;
            gap.line_no = line_no;
            gap.coverable = coverable;
            scan->gaps.push_back(std::move(gap));
        }
        return;
    }
    if (type != ucapi::kContainer) return;
    const long c_cov = api.get(obj, region, test, ucapi::kCovered);
    const long c_able = api.get(obj, region, test, ucapi::kCoverable);
    if (c_able <= c_cov) return;

    const std::string name = safe_str(api.get_str(obj, ucapi::kName));
    const int raw_line = is_branch_located_object(object_type)
                             ? api.get(obj, region, test, ucapi::kLineNo)
                             : 0;
    const int child_line = raw_line > 0 ? raw_line : inherited_line;
    const std::string child_path =
        parent_path.empty() ? name : parent_path + "." + name;

    const std::size_t groups_before = scan->branch_groups.size();
    std::vector<UcapiBackend::DecisionArm> arms;
    long missing_gaps = 0;

    ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
    if (kids != nullptr) {
        ucapi::Handle kid;
        while ((kid = api.scan(kids)) != nullptr) {
            const int kid_type = api.get(kid, region, nullptr, ucapi::kType);
            if (kid_type == ucapi::kCrossObj) {
                const int kid_ot = api.get_object_type != nullptr
                                       ? api.get_object_type(kid)
                                       : -1;
                UcapiBackend::DecisionArm arm;
                arm.pattern = safe_str(api.get_str(kid, ucapi::kName));
                arm.expression = safe_str(api.get_str(kid, ucapi::kFullName));
                arm.file = safe_str(api.get_str(kid, ucapi::kFileName));
                arm.line_no = is_branch_located_object(kid_ot)
                                  ? api.get(kid, region, test, ucapi::kLineNo)
                                  : 0;
                arm.covered = api.get(kid, region, test, ucapi::kCovered);
                arm.coverable = api.get(kid, region, test, ucapi::kCoverable);
                // Decode per-decision truth/branch values directly from UCAPI
                // kObjects on the kCrossObj arm (1-to-1 aligned with the
                // container's kComponents decision nodes).
                ucapi::Handle arm_objs = api.iterate(kid, ucapi::kObjects);
                if (arm_objs != nullptr) {
                    ucapi::Handle ao;
                    while ((ao = api.scan(arm_objs)) != nullptr) {
                        arm.decision_values.push_back(
                            trim_ascii(safe_str(api.get_str(ao, ucapi::kName))));
                    }
                    api.release(arm_objs);
                }
                if (arm.coverable > arm.covered) {
                    missing_gaps += arm.coverable - arm.covered;
                }
                if (arm.coverable > 0 && arm.covered == 0) {
                    UcapiBackend::CodeGap gap;
                    gap.name = arm.pattern;
                    gap.full_name =
                        scope_name + "." + child_path + "." + arm.pattern;
                    gap.metric = "branch";
                    gap.file = safe_str(api.get_str(kid, ucapi::kFileName));
                    gap.line_no = arm.line_no > 0 ? arm.line_no : child_line;
                    gap.coverable = arm.coverable;
                    scan->gaps.push_back(std::move(gap));
                }
                arms.push_back(std::move(arm));
            } else {
                long child_missing = 0;
                collect_branch_node(api, kid, region, test, scope_name,
                                    child_path, scan, child_line,
                                    collect_groups && arms.empty(),
                                    &child_missing);
                missing_gaps += child_missing;
            }
        }
        api.release(kids);
    }

    if (out_missing != nullptr) *out_missing += missing_gaps;
    if (!arms.empty()) {
        // Match collect_decision_groups: a container with direct cross arms
        // owns the group and suppresses nested groups beneath it.
        if (scan->branch_groups.size() > groups_before) {
            scan->branch_groups.resize(groups_before);
        }
        if (collect_groups && missing_gaps > 0) {
            UcapiBackend::DecisionGroup group;
            group.expression = name;
            group.file = safe_str(api.get_str(obj, ucapi::kFileName));
            group.line_no = raw_line;
            group.covered = c_cov;
            group.coverable = c_able;
            group.missing_gaps = missing_gaps;
            // Extract nested branch decision expressions via kComponents.
            // UCAPI branch component handles (ot=0) only allow kName,
            // kFileName, and kLineNo; never query kCovered/kCoverable on them.
            ucapi::Handle comps = api.iterate(obj, ucapi::kComponents);
            if (comps != nullptr) {
                ucapi::Handle comp;
                while ((comp = api.scan(comps)) != nullptr) {
                    UcapiBackend::DecisionNode node;
                    node.expression = safe_str(api.get_str(comp, ucapi::kName));
                    const std::string comp_file =
                        safe_str(api.get_str(comp, ucapi::kFileName));
                    if (!comp_file.empty() &&
                        comp_file.rfind("File name not available", 0) != 0) {
                        node.file = comp_file;
                    }
                    const int comp_line =
                        api.get(comp, region, test, ucapi::kLineNo);
                    node.line_no = comp_line > 0 ? comp_line : raw_line;
                    ucapi::Handle comp_objs =
                        api.iterate(comp, ucapi::kObjects);
                    if (comp_objs != nullptr) {
                        ucapi::Handle co = api.scan(comp_objs);
                        if (co != nullptr) {
                            const std::string co_name = trim_ascii(
                                safe_str(api.get_str(co, ucapi::kName)));
                            if (co_name.rfind("CASEITEM", 0) == 0) {
                                node.kind = "case";
                            } else if (co_name.rfind("TERNARY", 0) == 0) {
                                node.kind = "ternary";
                            } else if (co_name == "IF" || co_name == "ELSE" ||
                                       co_name == "MISSING_ELSE") {
                                node.kind = "if";
                            }
                        }
                        api.release(comp_objs);
                    }
                    if (!node.expression.empty()) {
                        group.decision_nodes.push_back(std::move(node));
                    }
                }
                api.release(comps);
            }
            group.arms = std::move(arms);
            scan->branch_groups.push_back(std::move(group));
        }
    }
}

std::string cross_bin_label(const UcapiLibrary& api, ucapi::Handle bin) {
    std::string label;
    ucapi::Handle comps = api.iterate(bin, ucapi::kComponents);
    ucapi::Handle comp;
    while (comps != nullptr && (comp = api.scan(comps)) != nullptr) {
        const std::string value = safe_str(api.get_str(comp, ucapi::kName));
        if (!label.empty()) label += " ";
        label += value;
    }
    if (comps != nullptr) api.release(comps);
    if (label.empty()) {
        label = safe_str(api.get_str(bin, ucapi::kName));
    }
    return label;
}

std::string normalize_cross_dimension(const std::string& raw) {
    // Strip quotes and normalize whitespace around ',' and '-' while keeping
    // nested subscripts like auto[0] intact.
    std::string cleaned;
    cleaned.reserve(raw.size());
    bool pending_space = false;
    for (char ch : raw) {
        if (ch == '"') continue;
        if (std::isspace(static_cast<unsigned char>(ch))) {
            pending_space = !cleaned.empty();
            continue;
        }
        if (ch == ',' || ch == '-') {
            cleaned.push_back(ch);
            pending_space = false;
            continue;
        }
        if (pending_space && !cleaned.empty() && cleaned.back() != ',' &&
            cleaned.back() != '-') {
            cleaned.push_back(' ');
        }
        cleaned.push_back(ch);
        pending_space = false;
    }
    return trim_ascii(cleaned);
}

// Parse balanced groups delimited by (open_ch, close_ch). Returns true iff
// the entire string consists of one or more balanced groups (separated by
// whitespace or optional_sep such as ',').
bool split_balanced_groups(const std::string& text, char open_ch, char close_ch,
                           char optional_sep,
                           std::vector<std::string>* groups) {
    groups->clear();
    std::size_t i = 0;
    const std::size_t n = text.size();
    while (i < n) {
        while (i < n && (std::isspace(static_cast<unsigned char>(text[i])) ||
                         (optional_sep != '\0' && text[i] == optional_sep))) {
            ++i;
        }
        if (i >= n) break;
        if (text[i] != open_ch) return false;
        int depth = 0;
        const std::size_t start = i + 1;
        bool closed = false;
        while (i < n) {
            if (text[i] == open_ch) {
                ++depth;
            } else if (text[i] == close_ch) {
                --depth;
                if (depth == 0) {
                    groups->push_back(text.substr(start, i - start));
                    ++i;
                    closed = true;
                    break;
                }
            }
            ++i;
        }
        if (!closed) return false;
    }
    return !groups->empty();
}

// Canonicalize semantically identical cross-bin spellings across UCAPI
// ("[other] [auto[0] - auto[1]]", "[lo , z] [auto[1]]", "one auto[0]"),
// EL/CSV ('{{"other"},{auto[0]-auto[1]}}', '{{"lo","z"},{auto[1]}}'),
// URG ("[modes_1] [active_LOAD]"), and PyNPI ("[modes_1|active_LOAD]").
// Returns empty string for single-dimension or non-cross names so exact
// single-bin names never collide with multi-bin ranges.
std::string canonical_cross_bin_key(const std::string& raw) {
    const std::string trimmed = trim_ascii(raw);
    if (trimmed.empty()) return std::string();
    std::vector<std::string> dims;

    // 1. EL / CSV form: {{"a","b"},{c-d}}
    if (trimmed.size() >= 4 && trimmed.front() == '{' &&
        trimmed.back() == '}') {
        const std::string inner = trimmed.substr(1, trimmed.size() - 2);
        std::vector<std::string> brace_groups;
        if (split_balanced_groups(inner, '{', '}', ',', &brace_groups) &&
            brace_groups.size() >= 2) {
            dims = std::move(brace_groups);
        }
    }

    // 2. Bracketed form: "[a] [b]" (UCAPI/URG) or "[a|b]" (PyNPI)
    if (dims.empty() && trimmed.front() == '[' && trimmed.back() == ']') {
        std::vector<std::string> bracket_groups;
        if (split_balanced_groups(trimmed, '[', ']', '\0', &bracket_groups)) {
            if (bracket_groups.size() >= 2) {
                dims = std::move(bracket_groups);
            } else if (bracket_groups.size() == 1) {
                const std::string& inner = bracket_groups[0];
                int depth = 0;
                std::size_t part_start = 0;
                std::vector<std::string> pipe_parts;
                for (std::size_t i = 0; i < inner.size(); ++i) {
                    if (inner[i] == '[') {
                        ++depth;
                    } else if (inner[i] == ']' && depth > 0) {
                        --depth;
                    } else if (inner[i] == '|' && depth == 0) {
                        pipe_parts.push_back(
                            inner.substr(part_start, i - part_start));
                        part_start = i + 1;
                    }
                }
                if (!pipe_parts.empty()) {
                    pipe_parts.push_back(inner.substr(part_start));
                    if (pipe_parts.size() >= 2) {
                        dims = std::move(pipe_parts);
                    }
                }
            }
        }
    }

    // 3. Space-separated UCAPI covered auto cross bin components: "one auto[0]"
    if (dims.empty() && trimmed.front() != '[' && trimmed.front() != '{') {
        std::vector<std::string> tokens;
        std::size_t i = 0;
        while (i < trimmed.size()) {
            while (i < trimmed.size() &&
                   std::isspace(static_cast<unsigned char>(trimmed[i]))) {
                ++i;
            }
            if (i >= trimmed.size()) break;
            const std::size_t start = i;
            while (i < trimmed.size() &&
                   !std::isspace(static_cast<unsigned char>(trimmed[i]))) {
                ++i;
            }
            tokens.push_back(trimmed.substr(start, i - start));
        }
        if (tokens.size() >= 2) {
            dims = std::move(tokens);
        }
    }

    if (dims.size() < 2) return std::string();
    std::string key;
    for (std::size_t idx = 0; idx < dims.size(); ++idx) {
        const std::string norm = normalize_cross_dimension(dims[idx]);
        if (norm.empty()) return std::string();
        if (idx > 0) key.push_back('\x1f');
        key += norm;
    }
    return key;
}

bool functional_bin_matches(const UcapiLibrary& api, ucapi::Handle node,
                            int node_type, const std::string& node_name,
                            const std::string& wanted,
                            const std::string& wanted_cross_key) {
    if (node_name == wanted) return true;
    if (node_type != ucapi::kCrossObj) return false;
    const std::string label = cross_bin_label(api, node);
    if (label == wanted) return true;
    if (!wanted_cross_key.empty() &&
        canonical_cross_bin_key(label) == wanted_cross_key) {
        return true;
    }
    return false;
}

} // namespace

const char* metric_key(MetricKind kind) {
    switch (kind) {
        case MetricKind::Line: return "line";
        case MetricKind::Toggle: return "toggle";
        case MetricKind::Branch: return "branch";
        case MetricKind::Condition: return "condition";
        case MetricKind::Fsm: return "fsm";
        case MetricKind::Assert: return "assert";
        case MetricKind::Functional: return "functional";
    }
    return "line";
}

MetricKind metric_from_key(const std::string& key) {
    MetricKind kind = MetricKind::Functional;
    metric_kind_from_key(key, &kind);
    return kind;
}

UcapiBackend::UcapiBackend(const std::string& vdb,
                           const std::string& exclusion_policy)
    : vdb_(vdb), exclusion_policy_(exclusion_policy) {
    if (const char* raw_limit = std::getenv("XVERIF_XCOV_REF_LOCATOR_MAX")) {
        char* end = nullptr;
        const unsigned long long parsed = std::strtoull(raw_limit, &end, 10);
        if (end != raw_limit && *end == '\0') {
            ref_locator_limit_ = static_cast<std::size_t>(parsed);
        }
    }
    if (const char* raw_hints = std::getenv("XVERIF_XCOV_REF_HINT_MAX")) {
        char* end = nullptr;
        const unsigned long long parsed = std::strtoull(raw_hints, &end, 10);
        if (end != raw_hints && *end == '\0') {
            ref_hint_limit_ = static_cast<std::size_t>(parsed);
        }
    }
    const UcapiLibrary& api = UcapiLibrary::instance();
    api.clear_error();
    if (!is_directory(vdb_)) {
        throw Error("VDB_OPEN_FAILED", "coverage database is not a directory",
                    {{"vdb", vdb_}});
    }
    design_ = api.load(ucapi::kDesignObj, nullptr, vdb_.c_str());
    if (design_ == nullptr) {
        const std::string ucapi_error = api.last_error();
        if (debug_enabled() && !ucapi_error.empty()) {
            std::fprintf(stderr, "ucapi load failed: %s\n",
                         ucapi_error.c_str());
        }
        throw Error("VDB_OPEN_FAILED", "failed to load coverage database",
                    {{"vdb", vdb_}});
    }
    try {
        if (exclusion_policy_ == "strict" &&
            api.qualified_configure != nullptr) {
            // The global covdb_configure is a no-op for strict mode; strict
            // must be configured on the loaded design handle.
            api.qualified_configure(design_, ucapi::kConfigExcludeMode,
                                    "strict");
        }
        load_tests();
        load_metric_handles();
        // Lazy open: build topology once; defer code/assert/functional metric
        // scans until an action actually requests them.
        walk_instances();
        fill_missing_scopes();
    } catch (...) {
        close();
        throw;
    }
}

UcapiBackend::~UcapiBackend() { close(); }

void UcapiBackend::close() {
    const UcapiLibrary* api_ptr = nullptr;
    try {
        api_ptr = &UcapiLibrary::instance();
    } catch (...) {
        api_ptr = nullptr;
    }
    if (api_ptr != nullptr) {
        for (ucapi::Handle& handle : metric_handles_) {
            if (handle != nullptr) {
                api_ptr->release(handle);
                handle = nullptr;
            }
        }
        for (ucapi::Handle handle : instance_handles_) {
            if (handle != nullptr) api_ptr->release(handle);
        }
        instance_handles_.clear();
        if (test_ != nullptr) {
            api_ptr->unload(test_);
            test_ = nullptr;
        }
        if (design_ != nullptr) {
            api_ptr->unload(design_);
            design_ = nullptr;
        }
    }
    scopes_.clear();
    scope_positions_.clear();
    top_scopes_.clear();
    children_.clear();
    child_indices_.clear();
    bottom_up_order_.clear();
    dirty_scope_indices_.clear();
    code_assert_metrics_valid_ = false;
    functional_scope_applied_ = false;
    functional_cache_.clear();
    functional_cp_rows_cache_.clear();
    functional_cross_rows_cache_.clear();
    functional_scope_totals_cache_.clear();
    functional_summary_valid_ = false;
    functional_gap_cache_.clear();
    functional_gap_cache_valid_ = false;
    assertion_cache_.clear();
    assertion_cache_valid_ = false;
    ref_locators_.clear();
    ref_locator_order_.clear();
    toggle_refs_.clear();
    ref_scope_hints_.clear();
}

void UcapiBackend::load_tests() {
    const UcapiLibrary& api = UcapiLibrary::instance();
    ucapi::Handle names = api.iterate(design_, ucapi::kAvailableTests);
    if (names != nullptr) {
        ucapi::Handle item;
        while ((item = api.scan(names)) != nullptr) {
            const std::string name = safe_str(api.get_str(item, ucapi::kName));
            if (!name.empty()) test_names_.push_back(name);
        }
        api.release(names);
    }
    if (test_names_.empty()) {
        throw Error("VDB_OPEN_FAILED", "coverage database has no tests",
                    {{"vdb", vdb_}});
    }
    api.clear_error();
    test_ = api.load(ucapi::kTestObj, design_, test_names_.front().c_str());
    if (test_ == nullptr) {
        const std::string ucapi_error = api.last_error();
        if (debug_enabled() && !ucapi_error.empty()) {
            std::fprintf(stderr, "ucapi test load failed: %s\n",
                         ucapi_error.c_str());
        }
        throw Error("VDB_OPEN_FAILED", "failed to load coverage test",
                    {{"vdb", vdb_}, {"test", test_names_.front()}});
    }
    for (std::size_t index = 1; index < test_names_.size(); ++index) {
        ucapi::Handle merged =
            api.load_merge(ucapi::kTestObj, test_, test_names_[index].c_str());
        if (merged == nullptr) {
            throw Error("VDB_OPEN_FAILED", "failed to merge coverage test",
                        {{"vdb", vdb_}, {"test", test_names_[index]}});
        }
        test_ = merged;
    }
    test_name_ = test_names_.size() == 1 ? test_names_.front() : "merged";
}

void UcapiBackend::load_metric_handles() {
    const UcapiLibrary& api = UcapiLibrary::instance();
    metric_handles_.fill(nullptr);
    ucapi::Handle metrics = api.iterate(test_, ucapi::kMetrics);
    if (metrics == nullptr) return;
    ucapi::Handle metric;
    while ((metric = api.scan(metrics)) != nullptr) {
        if (api.is_path_metric != nullptr && api.is_path_metric(metric)) {
            continue;
        }
        MetricKind kind;
        bool matched = true;
        if (api.is_line_metric(metric)) {
            kind = MetricKind::Line;
        } else if (api.is_tgl_metric(metric)) {
            kind = MetricKind::Toggle;
        } else if (api.is_branch_metric(metric)) {
            kind = MetricKind::Branch;
        } else if (api.is_cond_metric(metric)) {
            kind = MetricKind::Condition;
        } else if (api.is_fsm_metric(metric)) {
            kind = MetricKind::Fsm;
        } else if (api.is_assert_metric(metric)) {
            kind = MetricKind::Assert;
        } else if (api.is_testbench_metric(metric)) {
            kind = MetricKind::Functional;
        } else {
            matched = false;
        }
        if (matched && metric_handles_[static_cast<std::size_t>(kind)] == nullptr) {
            metric_handles_[static_cast<std::size_t>(kind)] =
                api.make_persistent(metric);
        }
    }
    api.release(metrics);
}

void UcapiBackend::walk_instances() {
    const UcapiLibrary& api = UcapiLibrary::instance();
    struct Pending {
        ucapi::Handle handle;
        std::string parent;
    };
    std::vector<Pending> stack;
    ucapi::Handle roots = api.iterate(design_, ucapi::kInstances);
    if (roots != nullptr) {
        ucapi::Handle item;
        while ((item = api.scan(roots)) != nullptr) {
            ucapi::Handle persistent = api.make_persistent(item);
            instance_handles_.push_back(persistent);
            stack.push_back({persistent, std::string()});
        }
        api.release(roots);
    }
    while (!stack.empty()) {
        Pending current = std::move(stack.back());
        stack.pop_back();
        ScopeInfo scope;
        scope.handle = current.handle;
        scope.full_name =
            safe_str(api.get_str(current.handle, ucapi::kFullName));
        if (scope.full_name.empty()) {
            scope.full_name =
                safe_str(api.get_str(current.handle, ucapi::kName));
        }
        const std::size_t last_dot = scope.full_name.rfind('.');
        scope.name = last_dot == std::string::npos
                         ? scope.full_name
                         : scope.full_name.substr(last_dot + 1);
        scope.parent = current.parent;
        scope.has_parent = !current.parent.empty();
        scope.index = scopes_.size();
        if (!scope.has_parent) top_scopes_.push_back(scope.full_name);
        if (scope.has_parent) children_[current.parent].push_back(scope.full_name);
        scope_positions_[scope.full_name] = scope.index;
        scopes_.push_back(std::move(scope));

        const std::string& parent_full = scopes_.back().full_name;
        ucapi::Handle kids = api.iterate(current.handle, ucapi::kInstances);
        if (kids != nullptr) {
            std::vector<ucapi::Handle> pending;
            ucapi::Handle kid;
            while ((kid = api.scan(kids)) != nullptr) {
                ucapi::Handle persistent = api.make_persistent(kid);
                instance_handles_.push_back(persistent);
                pending.push_back(persistent);
            }
            api.release(kids);
            for (auto it = pending.rbegin(); it != pending.rend(); ++it) {
                stack.push_back({*it, parent_full});
            }
        }
    }
}

// URG reports generate blocks as scopes; UCAPI may fold them into their
// children. Recreate the missing intermediate levels once at open time and
// precompute parent indices, child indices, and bottom-up order.
void UcapiBackend::fill_missing_scopes() {
    std::vector<std::string> missing;
    std::unordered_set<std::string> missing_seen;
    for (const auto& scope : scopes_) {
        std::size_t dot = scope.full_name.find('.');
        while (dot != std::string::npos) {
            const std::string prefix = scope.full_name.substr(0, dot);
            if (scope_positions_.find(prefix) == scope_positions_.end() &&
                missing_seen.insert(prefix).second) {
                missing.push_back(prefix);
            }
            dot = scope.full_name.find('.', dot + 1);
        }
    }
    std::sort(missing.begin(), missing.end(),
              [](const std::string& a, const std::string& b) {
                  return a.size() < b.size();
              });
    for (const auto& full : missing) {
        ScopeInfo scope;
        const std::size_t dot = full.rfind('.');
        scope.full_name = full;
        scope.name = dot == std::string::npos ? full : full.substr(dot + 1);
        if (dot != std::string::npos) {
            scope.parent = full.substr(0, dot);
            scope.has_parent = true;
        }
        scope.handle = nullptr;
        scope.index = scopes_.size();
        scope_positions_[full] = scope.index;
        scopes_.push_back(std::move(scope));
        if (scopes_.back().has_parent) {
            children_[scopes_.back().parent].push_back(full);
        } else {
            top_scopes_.push_back(full);
        }
    }
    // Re-parent real instances under the deepest existing full_name prefix so
    // the hierarchy matches URG's generate-block view.
    for (auto& scope : scopes_) {
        if (scope.handle == nullptr || !scope.has_parent) continue;
        std::string best;
        std::size_t pos = scope.full_name.find('.');
        while (pos != std::string::npos) {
            const std::string prefix = scope.full_name.substr(0, pos);
            if (scope_positions_.count(prefix) > 0) best = prefix;
            pos = scope.full_name.find('.', pos + 1);
        }
        if (best.empty() || best == scope.parent) continue;
        auto& old_siblings = children_[scope.parent];
        old_siblings.erase(
            std::remove(old_siblings.begin(), old_siblings.end(),
                        scope.full_name),
            old_siblings.end());
        children_[best].push_back(scope.full_name);
        scope.parent = best;
    }
    // Deep aggregation skips synthetic levels: point every real scope at its
    // nearest real ancestor and resolve the integer index once.
    child_indices_.assign(scopes_.size(), {});
    for (auto& scope : scopes_) {
        scope.metric_parent = scope.parent;
        if (scope.handle != nullptr) {
            std::string node = scope.parent;
            while (!node.empty()) {
                auto pos = scope_positions_.find(node);
                if (pos == scope_positions_.end()) break;
                if (scopes_[pos->second].handle != nullptr) {
                    scope.metric_parent = node;
                    break;
                }
                node = scopes_[pos->second].parent;
            }
        }
        scope.metric_parent_index = ScopeInfo::kNoIndex;
        if (scope.has_parent) {
            const std::string& agg_parent =
                scope.metric_parent.empty() ? scope.parent : scope.metric_parent;
            auto pos = scope_positions_.find(agg_parent);
            if (pos != scope_positions_.end()) {
                scope.metric_parent_index = pos->second;
            }
        }
        auto kids_it = children_.find(scope.full_name);
        if (kids_it != children_.end()) {
            auto& idx_vec = child_indices_[scope.index];
            idx_vec.reserve(kids_it->second.size());
            for (const auto& child_name : kids_it->second) {
                auto cpos = scope_positions_.find(child_name);
                if (cpos != scope_positions_.end()) {
                    idx_vec.push_back(cpos->second);
                }
            }
        }
    }
    bottom_up_order_.resize(scopes_.size());
    for (std::size_t i = 0; i < scopes_.size(); ++i) bottom_up_order_[i] = i;
    std::sort(bottom_up_order_.begin(), bottom_up_order_.end(),
              [&](std::size_t a, std::size_t b) {
                  return scopes_[a].full_name.size() >
                         scopes_[b].full_name.size();
              });
}

std::size_t UcapiBackend::owning_instance_index(
    const std::string& scope_name) const {
    std::string node = scope_name;
    while (!node.empty()) {
        auto pos = scope_positions_.find(node);
        if (pos != scope_positions_.end() &&
            scopes_[pos->second].handle != nullptr) {
            return pos->second;
        }
        const std::size_t dot = node.rfind('.');
        if (dot == std::string::npos) break;
        node.resize(dot);
    }
    return ScopeInfo::kNoIndex;
}

std::vector<std::size_t> UcapiBackend::subtree_scope_indices(
    const std::string& scope_name, bool recursive, bool real_only) const {
    std::vector<std::size_t> out;
    auto root_it = scope_positions_.find(scope_name);
    if (root_it == scope_positions_.end()) return out;
    if (!recursive) {
        if (!real_only || scopes_[root_it->second].handle != nullptr) {
            out.push_back(root_it->second);
        }
        return out;
    }
    std::vector<std::size_t> stack;
    stack.push_back(root_it->second);
    while (!stack.empty()) {
        const std::size_t idx = stack.back();
        stack.pop_back();
        if (!real_only || scopes_[idx].handle != nullptr) {
            out.push_back(idx);
        }
        const auto& kids = child_indices_[idx];
        for (auto it = kids.rbegin(); it != kids.rend(); ++it) {
            stack.push_back(*it);
        }
    }
    return out;
}

std::vector<const ScopeInfo*> UcapiBackend::subtree_scopes(
    const std::string& full_name, bool recursive, bool real_only) const {
    const auto indices = subtree_scope_indices(full_name, recursive, real_only);
    std::vector<const ScopeInfo*> out;
    out.reserve(indices.size());
    for (std::size_t idx : indices) out.push_back(&scopes_[idx]);
    return out;
}

void UcapiBackend::mark_scope_dirty(std::size_t scope_index) {
    if (scope_index >= scopes_.size()) return;
    scopes_[scope_index].self_code_valid = false;
    if (code_assert_metrics_valid_) {
        dirty_scope_indices_.insert(scope_index);
        if (dirty_scope_indices_.size() > kIncrementalScopeLimit) {
            code_assert_metrics_valid_ = false;
            dirty_scope_indices_.clear();
        }
    }
}

void UcapiBackend::mark_scopes_dirty(
    const std::vector<std::size_t>& scope_indices) {
    for (std::size_t idx : scope_indices) {
        if (idx < scopes_.size()) scopes_[idx].self_code_valid = false;
    }
    if (!code_assert_metrics_valid_) return;
    if (dirty_scope_indices_.size() + scope_indices.size() >
        kIncrementalScopeLimit) {
        code_assert_metrics_valid_ = false;
        dirty_scope_indices_.clear();
        return;
    }
    for (std::size_t idx : scope_indices) {
        if (idx < scopes_.size()) dirty_scope_indices_.insert(idx);
    }
}

void UcapiBackend::invalidate_code_and_assert_all() {
    code_assert_metrics_valid_ = false;
    dirty_scope_indices_.clear();
    for (auto& scope : scopes_) scope.self_code_valid = false;
    assertion_cache_valid_ = false;
}

void UcapiBackend::invalidate_functional_caches() {
    functional_summary_valid_ = false;
    functional_scope_applied_ = false;
    functional_gap_cache_valid_ = false;
}

void UcapiBackend::invalidate_all_caches() {
    invalidate_code_and_assert_all();
    invalidate_functional_caches();
}

void UcapiBackend::ensure_code_and_assert_metrics() {
    if (code_assert_metrics_valid_ && dirty_scope_indices_.empty()) return;
    const UcapiLibrary& api = UcapiLibrary::instance();

    auto read_six_metrics = [&](ucapi::Handle inst,
                                std::array<MetricAggregate, 6>* out) {
        (*out)[0] = read_direct_region(api, inst, metric_handle(MetricKind::Line), test_);
        (*out)[1] = read_direct_region(api, inst, metric_handle(MetricKind::Toggle), test_);
        (*out)[2] = read_direct_region(api, inst, metric_handle(MetricKind::Branch), test_);
        (*out)[3] = read_direct_region(api, inst, metric_handle(MetricKind::Condition), test_);
        (*out)[4] = read_fsm_region(api, inst, metric_handle(MetricKind::Fsm), test_);
        (*out)[5] = read_direct_region(api, inst, metric_handle(MetricKind::Assert), test_);
    };

    if (code_assert_metrics_valid_) {
        // Incremental O(dirty * depth) refresh.
        std::array<MetricAggregate, 6> fresh;
        for (std::size_t idx : dirty_scope_indices_) {
            ScopeInfo& scope = scopes_[idx];
            if (scope.handle == nullptr) continue;
            read_six_metrics(scope.handle, &fresh);
            for (std::size_t m = 0; m < kNonFunctionalMetrics.size(); ++m) {
                const MetricKind kind = kNonFunctionalMetrics[m];
                const MetricAggregate old_self = scope.metrics[kind];
                const MetricAggregate& new_self = fresh[m];
                scope.metrics[kind] = new_self;
                if (new_self.covered > 0 || new_self.coverable > 0) {
                    scope.present_metrics.insert(kind);
                } else {
                    scope.present_metrics.erase(kind);
                }
                const long dcov = new_self.covered - old_self.covered;
                const long dable = new_self.coverable - old_self.coverable;
                if (dcov == 0 && dable == 0) continue;
                std::size_t cur = idx;
                while (cur != ScopeInfo::kNoIndex) {
                    MetricAggregate& entry = scopes_[cur].deep_metrics[kind];
                    entry.covered += dcov;
                    entry.coverable += dable;
                    if (entry.covered > 0 || entry.coverable > 0) {
                        scopes_[cur].deep_present.insert(kind);
                    } else {
                        scopes_[cur].deep_present.erase(kind);
                    }
                    cur = scopes_[cur].metric_parent_index;
                }
            }
            scope.self_code_valid = true;
        }
        dirty_scope_indices_.clear();
        return;
    }

    // Full rebuild: one direct-region self pass + O(S) C++ bottom-up sum.
    std::array<MetricAggregate, 6> fresh;
    for (auto& scope : scopes_) {
        for (MetricKind kind : kNonFunctionalMetrics) {
            scope.metrics.erase(kind);
            scope.deep_metrics.erase(kind);
            scope.present_metrics.erase(kind);
            scope.deep_present.erase(kind);
        }
        if (scope.handle == nullptr) continue;
        read_six_metrics(scope.handle, &fresh);
        for (std::size_t m = 0; m < kNonFunctionalMetrics.size(); ++m) {
            const MetricKind kind = kNonFunctionalMetrics[m];
            const MetricAggregate& agg = fresh[m];
            scope.metrics[kind] = agg;
            scope.deep_metrics[kind] = agg;
            if (agg.covered > 0 || agg.coverable > 0) {
                scope.present_metrics.insert(kind);
                scope.deep_present.insert(kind);
            }
        }
        scope.self_code_valid = true;
    }
    for (std::size_t idx : bottom_up_order_) {
        const ScopeInfo& scope = scopes_[idx];
        if (scope.metric_parent_index == ScopeInfo::kNoIndex) continue;
        ScopeInfo& parent = scopes_[scope.metric_parent_index];
        for (MetricKind kind : kNonFunctionalMetrics) {
            auto it = scope.deep_metrics.find(kind);
            if (it == scope.deep_metrics.end()) continue;
            if (it->second.covered == 0 && it->second.coverable == 0) continue;
            MetricAggregate& entry = parent.deep_metrics[kind];
            entry.covered += it->second.covered;
            entry.coverable += it->second.coverable;
            parent.deep_present.insert(kind);
        }
    }
    dirty_scope_indices_.clear();
    code_assert_metrics_valid_ = true;
}

void UcapiBackend::ensure_scope_code_self(const ScopeInfo& scope) {
    if (scope.handle == nullptr) return;
    if (code_assert_metrics_valid_) {
        if (dirty_scope_indices_.find(scope.index) !=
            dirty_scope_indices_.end()) {
            ensure_code_and_assert_metrics();
        }
        return;
    }
    if (scope.self_code_valid) return;
    const UcapiLibrary& api = UcapiLibrary::instance();
    ScopeInfo& target = scopes_[scope.index];
    for (MetricKind kind : {MetricKind::Line, MetricKind::Toggle,
                            MetricKind::Branch, MetricKind::Condition}) {
        target.metrics[kind] =
            read_direct_region(api, target.handle, metric_handle(kind), test_);
    }
    target.metrics[MetricKind::Fsm] =
        read_fsm_region(api, target.handle, metric_handle(MetricKind::Fsm), test_);
    target.self_code_valid = true;
}

void UcapiBackend::ensure_functional_summary() const {
    if (functional_summary_valid_) return;
    const UcapiLibrary& api = UcapiLibrary::instance();
    functional_cache_.clear();
    functional_cp_rows_cache_.clear();
    functional_cross_rows_cache_.clear();
    functional_scope_totals_cache_.clear();

    ucapi::Handle tb_metric = metric_handle(MetricKind::Functional);
    if (tb_metric == nullptr) {
        functional_summary_valid_ = true;
        return;
    }

    std::map<std::string, FunctionalLevelRow> cp_rows;
    std::map<std::string, FunctionalLevelRow> cross_rows;

    ucapi::Handle groups =
        api.qualified_iterate(test_, tb_metric, ucapi::kDefinitions);
    if (groups != nullptr) {
        ucapi::Handle group;
        while ((group = api.scan(groups)) != nullptr) {
            ucapi::Handle persistent_group = api.make_persistent(group);
            ucapi::Handle variants = api.qualified_iterate(
                persistent_group, tb_metric, ucapi::kDefinitions);
            if (variants != nullptr) {
                ucapi::Handle variant;
                while ((variant = api.scan(variants)) != nullptr) {
                    ucapi::Handle persistent_variant =
                        api.make_persistent(variant);
                    const std::string variant_full = safe_str(
                        api.get_str(persistent_variant, ucapi::kFullName));
                    const std::size_t marker = variant_full.find("::");
                    const std::string level_scope =
                        marker == std::string::npos
                            ? std::string()
                            : variant_full.substr(0, marker);
                    const std::string totals_scope =
                        marker == std::string::npos
                            ? variant_full
                            : variant_full.substr(0, marker);
                    const bool in_scope_positions =
                        scope_positions_.find(totals_scope) !=
                        scope_positions_.end();

                    std::vector<ucapi::Handle> regions;
                    ucapi::Handle instances =
                        api.iterate(persistent_variant, ucapi::kInstances);
                    if (instances != nullptr) {
                        ucapi::Handle instance;
                        while ((instance = api.scan(instances)) != nullptr) {
                            regions.push_back(api.make_persistent(instance));
                        }
                        api.release(instances);
                    }
                    if (regions.empty()) regions.push_back(persistent_variant);

                    double score_sum = 0.0;
                    int score_regions = 0;
                    std::map<std::string, std::pair<long, long>> union_counts;
                    MetricAggregate* scope_total =
                        in_scope_positions
                            ? &functional_scope_totals_cache_[totals_scope]
                            : nullptr;

                    for (ucapi::Handle region : regions) {
                        double region_score_pct = 0.0;
                        int region_score_items = 0;
                        ucapi::Handle cps =
                            api.iterate(region, ucapi::kObjects);
                        ucapi::Handle cp;
                        while (cps != nullptr &&
                               (cp = api.scan(cps)) != nullptr) {
                            if (api.get(cp, region, test_, ucapi::kType) !=
                                ucapi::kContainer) {
                                continue;
                            }
                            // Effective URG weight lives on each per-instance
                            // coverpoint/cross; zero-weight items contribute
                            // neither counts nor score items.
                            if (api.get(cp, region, test_, ucapi::kWeight) <=
                                0) {
                                continue;
                            }
                            const std::string cp_name =
                                safe_str(api.get_str(cp, ucapi::kName));
                            const long covered =
                                api.get(cp, region, test_, ucapi::kCovered);
                            const long coverable =
                                api.get(cp, region, test_, ucapi::kCoverable);
                            if (coverable > 0) {
                                region_score_pct +=
                                    100.0 * static_cast<double>(covered) /
                                    static_cast<double>(coverable);
                                ++region_score_items;
                            }
                            auto& u = union_counts[cp_name];
                            u.first = std::max(u.first, covered);
                            u.second = std::max(u.second, coverable);

                            if (scope_total != nullptr) {
                                scope_total->covered += covered;
                                scope_total->coverable += coverable;
                            }

                            const int object_type =
                                api.get_object_type != nullptr
                                    ? api.get_object_type(cp)
                                    : -1;
                            bool has_cross = false;
                            if (object_type == ucapi::kCrossPointCovDefObject ||
                                object_type == ucapi::kCrossPointCovInstObject) {
                                has_cross = true;
                            } else if (object_type !=
                                           ucapi::kCoverPointCovDefObject &&
                                       object_type !=
                                           ucapi::kCoverPointCovInstObject) {
                                has_cross =
                                    safe_str(api.get_annotation(cp, "isCross")) ==
                                    "1";
                            }
                            const std::string level_key =
                                level_scope + "\x1f" + cp_name;
                            FunctionalLevelRow& lrow =
                                has_cross ? cross_rows[level_key]
                                          : cp_rows[level_key];
                            lrow.scope = level_scope;
                            lrow.full_name = cp_name;
                            lrow.covered += covered;
                            lrow.coverable += coverable;
                        }
                        if (cps != nullptr) api.release(cps);
                        if (region_score_items > 0) {
                            score_sum += region_score_pct / region_score_items;
                            ++score_regions;
                        }
                        if (region != persistent_variant) api.release(region);
                    }

                    FunctionalGroup row;
                    row.full_name = variant_full;
                    for (const auto& entry : union_counts) {
                        row.covered += entry.second.first;
                        row.coverable += entry.second.second;
                    }
                    row.score_pct =
                        score_regions > 0 ? score_sum / score_regions : 0.0;
                    row.score_item_count = score_regions > 0 ? 1 : 0;
                    functional_cache_.push_back(std::move(row));
                    api.release(persistent_variant);
                }
                api.release(variants);
            }
            api.release(persistent_group);
        }
        api.release(groups);
    }

    functional_cp_rows_cache_.reserve(cp_rows.size());
    for (auto& entry : cp_rows) {
        if (entry.second.coverable > 0) {
            functional_cp_rows_cache_.push_back(std::move(entry.second));
        }
    }
    functional_cross_rows_cache_.reserve(cross_rows.size());
    for (auto& entry : cross_rows) {
        if (entry.second.coverable > 0) {
            functional_cross_rows_cache_.push_back(std::move(entry.second));
        }
    }
    functional_summary_valid_ = true;
}

void UcapiBackend::ensure_functional_scope_metrics() {
    ensure_functional_summary();
    if (functional_scope_applied_) return;
    for (auto& scope : scopes_) {
        scope.metrics[MetricKind::Functional] = MetricAggregate{};
        scope.deep_metrics[MetricKind::Functional] = MetricAggregate{};
        scope.present_metrics.erase(MetricKind::Functional);
        scope.deep_present.erase(MetricKind::Functional);
    }
    for (const auto& entry : functional_scope_totals_cache_) {
        auto pos = scope_positions_.find(entry.first);
        if (pos == scope_positions_.end()) continue;
        ScopeInfo& scope = scopes_[pos->second];
        scope.metrics[MetricKind::Functional] = entry.second;
        scope.deep_metrics[MetricKind::Functional] = entry.second;
        if (entry.second.covered > 0 || entry.second.coverable > 0) {
            scope.present_metrics.insert(MetricKind::Functional);
            scope.deep_present.insert(MetricKind::Functional);
        }
    }
    // VDBs such as large_summary put every group on leaf scopes; URG still
    // publishes a test-level functional total at the testbench top ("top").
    auto top = scope_positions_.find("top");
    if (top != scope_positions_.end() &&
        functional_scope_totals_cache_.find("top") ==
            functional_scope_totals_cache_.end()) {
        const MetricAggregate total = functional_totals();
        if (total.covered > 0 || total.coverable > 0) {
            ScopeInfo& scope = scopes_[top->second];
            scope.metrics[MetricKind::Functional] = total;
            scope.deep_metrics[MetricKind::Functional] = total;
            scope.present_metrics.insert(MetricKind::Functional);
            scope.deep_present.insert(MetricKind::Functional);
        }
    }
    functional_scope_applied_ = true;
}

void UcapiBackend::refresh_metrics() {
    ensure_code_and_assert_metrics();
    ensure_functional_scope_metrics();
}

MetricAggregate UcapiBackend::functional_totals() const {
    MetricAggregate aggregate;
    for (const auto& group : functional_groups()) {
        aggregate.covered += group.covered;
        aggregate.coverable += group.coverable;
    }
    return aggregate;
}

const std::vector<UcapiBackend::FunctionalGroup>&
UcapiBackend::functional_groups() const {
    ensure_functional_summary();
    return functional_cache_;
}

const std::vector<UcapiBackend::FunctionalLevelRow>&
UcapiBackend::functional_level_rows(const std::string& group_by) const {
    static const std::vector<FunctionalLevelRow> kEmpty;
    if (group_by != "coverpoint" && group_by != "cross") return kEmpty;
    ensure_functional_summary();
    return group_by == "coverpoint" ? functional_cp_rows_cache_
                                    : functional_cross_rows_cache_;
}

const std::vector<UcapiBackend::AssertionRow>& UcapiBackend::assertions() const {
    if (assertion_cache_valid_) return assertion_cache_;
    const UcapiLibrary& api = UcapiLibrary::instance();
    std::vector<AssertionRow> out;
    ucapi::Handle assert_metric = metric_handle(MetricKind::Assert);
    if (assert_metric != nullptr) {
        ucapi::Handle objects =
            api.qualified_iterate(test_, assert_metric, ucapi::kObjects);
        if (objects != nullptr) {
            ucapi::Handle object;
            while ((object = api.scan(objects)) != nullptr) {
                ucapi::Handle persistent = api.make_persistent(object);
                AssertionRow row;
                row.full_name =
                    safe_str(api.get_str(persistent, ucapi::kFullName));
                row.name = safe_str(api.get_str(persistent, ucapi::kName));
                const std::size_t name_dot = row.name.rfind('.');
                if (name_dot != std::string::npos) {
                    row.name = row.name.substr(name_dot + 1);
                }
                row.type = api.get_assert_type(persistent);
                const int status =
                    api.get(persistent, nullptr, test_, ucapi::kCovStatus);
                if (status >= 0 &&
                    (status & ucapi::kStatusExcludedAtReportTime) != 0) {
                    row.excluded = true;
                } else {
                    ucapi::Handle blocks =
                        api.iterate(persistent, ucapi::kObjects);
                    if (blocks != nullptr) {
                        ucapi::Handle block;
                        while ((block = api.scan(blocks)) != nullptr) {
                            const char* bname =
                                api.get_str(block, ucapi::kName);
                            if (bname == nullptr) continue;
                            if (std::strcmp(bname, "attempts") == 0) {
                                row.attempts = api.get(block, persistent, test_,
                                                       ucapi::kCovCount);
                            } else if (std::strcmp(bname, "realsuccesses") ==
                                       0) {
                                row.real_successes = api.get(
                                    block, persistent, test_, ucapi::kCovCount);
                            } else if (std::strcmp(bname, "allsuccesses") ==
                                       0) {
                                row.all_successes = api.get(
                                    block, persistent, test_, ucapi::kCovCount);
                            } else if (std::strcmp(bname, "failures") == 0) {
                                row.failures = api.get(block, persistent, test_,
                                                       ucapi::kCovCount);
                            } else if (std::strcmp(bname, "incompletes") == 0) {
                                row.incomplete = api.get(
                                    block, persistent, test_, ucapi::kCovCount);
                            }
                        }
                        api.release(blocks);
                    }
                }
                out.push_back(std::move(row));
                api.release(persistent);
            }
            api.release(objects);
        }
    }
    assertion_cache_ = std::move(out);
    assertion_cache_valid_ = true;
    return assertion_cache_;
}

std::vector<UcapiBackend::FunctionalGap> UcapiBackend::collect_functional_gaps(
    const std::string& scope_filter) const {
    const UcapiLibrary& api = UcapiLibrary::instance();
    std::vector<FunctionalGap> out;
    ucapi::Handle tb_metric = metric_handle(MetricKind::Functional);
    if (tb_metric == nullptr) return out;

    auto emit = [&](const std::string& variant_full,
                    const std::string& variant_scope,
                    const std::string& cp_name, const std::string& cross,
                    const std::string& bin_name) {
        FunctionalGap gap;
        gap.scope = variant_scope;
        gap.covergroup = variant_full;
        gap.coverpoint = cross.empty() ? cp_name : std::string();
        gap.cross = cross;
        gap.bin = bin_name;
        gap.full_name = variant_full + "." + cp_name + "." + bin_name;
        out.push_back(std::move(gap));
    };

    auto status_excluded = [&](ucapi::Handle node, ucapi::Handle region) {
        const long status = api.get(node, region, test_, ucapi::kCovStatus);
        return status > 0 &&
               (status & (ucapi::kStatusExcludedAtReportTime |
                          ucapi::kStatusExcludedAtCompileTime)) != 0;
    };

    ucapi::Handle groups =
        api.qualified_iterate(test_, tb_metric, ucapi::kDefinitions);
    if (groups == nullptr) return out;
    ucapi::Handle group;
    while ((group = api.scan(groups)) != nullptr) {
        ucapi::Handle persistent_group = api.make_persistent(group);
        ucapi::Handle variants = api.qualified_iterate(
            persistent_group, tb_metric, ucapi::kDefinitions);
        ucapi::Handle variant;
        while (variants != nullptr && (variant = api.scan(variants)) != nullptr) {
            const std::string variant_full =
                safe_str(api.get_str(variant, ucapi::kFullName));
            const std::size_t marker = variant_full.find("::");
            const std::string variant_scope =
                marker == std::string::npos
                    ? std::string()
                    : variant_full.substr(0, marker);
            if (!scope_filter.empty() &&
                !is_scope_descendant(variant_scope, scope_filter)) {
                continue;
            }
            ucapi::Handle persistent_variant = api.make_persistent(variant);
            if (api.get(persistent_variant, nullptr, test_, ucapi::kCoverable) ==
                0) {
                api.release(persistent_variant);
                continue;
            }

            std::vector<ucapi::Handle> regions;
            ucapi::Handle instances =
                api.iterate(persistent_variant, ucapi::kInstances);
            if (instances != nullptr) {
                ucapi::Handle instance;
                while ((instance = api.scan(instances)) != nullptr) {
                    regions.push_back(api.make_persistent(instance));
                }
                api.release(instances);
            }
            if (regions.empty()) regions.push_back(persistent_variant);

            // Build active coverpoint set once per variant: O(M * K) instead of
            // O(M * K^2).
            std::unordered_set<std::string> active_cps;
            for (ucapi::Handle reg : regions) {
                ucapi::Handle cps = api.iterate(reg, ucapi::kObjects);
                ucapi::Handle cp;
                while (cps != nullptr && (cp = api.scan(cps)) != nullptr) {
                    if (api.get(cp, reg, test_, ucapi::kType) !=
                        ucapi::kContainer) {
                        continue;
                    }
                    if (api.get(cp, reg, test_, ucapi::kWeight) <= 0) continue;
                    if (status_excluded(cp, reg)) continue;
                    active_cps.insert(safe_str(api.get_str(cp, ucapi::kName)));
                }
                if (cps != nullptr) api.release(cps);
            }

            if (!active_cps.empty()) {
                ucapi::Handle region = persistent_variant;
                ucapi::Handle coverpoints = api.iterate(region, ucapi::kObjects);
                ucapi::Handle cp;
                while (coverpoints != nullptr &&
                       (cp = api.scan(coverpoints)) != nullptr) {
                    const std::string cp_name =
                        safe_str(api.get_str(cp, ucapi::kName));
                    if (active_cps.find(cp_name) == active_cps.end()) continue;
                    const long cp_cov =
                        api.get(cp, region, test_, ucapi::kCovered);
                    const long cp_able =
                        api.get(cp, region, test_, ucapi::kCoverable);
                    if (cp_able <= cp_cov) continue;

                    const int cp_ot = api.get_object_type != nullptr
                                          ? api.get_object_type(cp)
                                          : -1;
                    bool cp_is_cross = false;
                    if (cp_ot == ucapi::kCrossPointCovDefObject ||
                        cp_ot == ucapi::kCrossPointCovInstObject) {
                        cp_is_cross = true;
                    } else if (cp_ot != ucapi::kCoverPointCovDefObject &&
                               cp_ot != ucapi::kCoverPointCovInstObject) {
                        cp_is_cross =
                            safe_str(api.get_annotation(cp, "isCross")) == "1";
                    }

                    ucapi::Handle bin_groups = api.iterate(cp, ucapi::kObjects);
                    ucapi::Handle bin_group;
                    while (bin_groups != nullptr &&
                           (bin_group = api.scan(bin_groups)) != nullptr) {
                        ucapi::Handle bins =
                            api.iterate(bin_group, ucapi::kObjects);
                        ucapi::Handle bin;
                        while (bins != nullptr &&
                               (bin = api.scan(bins)) != nullptr) {
                            if (status_excluded(bin, region)) continue;
                            const long covered =
                                api.get(bin, region, test_, ucapi::kCovered);
                            const long coverable =
                                api.get(bin, region, test_, ucapi::kCoverable);
                            if (coverable <= covered) continue;
                            const int bin_type =
                                api.get(bin, region, nullptr, ucapi::kType);
                            if (cp_is_cross || bin_type == ucapi::kCrossObj) {
                                emit(variant_full, variant_scope, cp_name,
                                     cp_name, cross_bin_label(api, bin));
                            } else {
                                emit(variant_full, variant_scope, cp_name, "",
                                     safe_str(api.get_str(bin, ucapi::kName)));
                            }
                        }
                        if (bins != nullptr) api.release(bins);
                    }
                    if (bin_groups != nullptr) api.release(bin_groups);
                }
                if (coverpoints != nullptr) api.release(coverpoints);
            }

            for (ucapi::Handle item : regions) {
                if (item != persistent_variant) api.release(item);
            }
            api.release(persistent_variant);
        }
        if (variants != nullptr) api.release(variants);
        api.release(persistent_group);
    }
    api.release(groups);
    return out;
}

const std::vector<UcapiBackend::FunctionalGap>&
UcapiBackend::functional_gaps() const {
    if (!functional_gap_cache_valid_) {
        functional_gap_cache_ = collect_functional_gaps(std::string());
        functional_gap_cache_valid_ = true;
    }
    return functional_gap_cache_;
}

std::vector<UcapiBackend::FunctionalGap>
UcapiBackend::functional_gaps_for_scope(
    const std::string& scope_filter) const {
    if (scope_filter.empty()) {
        return functional_gaps();
    }
    if (functional_gap_cache_valid_) {
        std::vector<FunctionalGap> filtered;
        for (const auto& item : functional_gap_cache_) {
            if (is_scope_descendant(item.scope, scope_filter)) {
                filtered.push_back(item);
            }
        }
        return filtered;
    }
    return collect_functional_gaps(scope_filter);
}

void UcapiBackend::register_ref(const std::string& coverage_ref_value,
                                const std::string& scope,
                                const std::string& metric,
                                const std::string& name) {
    auto add_scope_hint = [&](const std::string& ref,
                              const std::string& hinted_scope) {
        if (ref_hint_limit_ == 0) return;
        RefHashKey key;
        if (!ref_hash_key(ref, &key)) return;
        auto position = scope_positions_.find(hinted_scope);
        if (position == scope_positions_.end()) return;
        if (ref_scope_hints_.size() >= ref_hint_limit_ &&
            ref_scope_hints_.find(key) == ref_scope_hints_.end()) {
            ref_scope_hints_.erase(ref_scope_hints_.begin());
        }
        ref_scope_hints_[key] = static_cast<std::uint32_t>(position->second);
    };
    if (ref_locator_limit_ == 0) {
        add_scope_hint(coverage_ref_value, scope);
        return;
    }
    const auto existing = ref_locators_.find(coverage_ref_value);
    if (existing == ref_locators_.end()) {
        while (ref_locators_.size() >= ref_locator_limit_ &&
               !ref_locator_order_.empty()) {
            const std::string evicted = ref_locator_order_.front();
            auto evicted_it = ref_locators_.find(evicted);
            if (evicted_it != ref_locators_.end()) {
                add_scope_hint(evicted, std::get<0>(evicted_it->second));
                ref_locators_.erase(evicted_it);
            }
            toggle_refs_.erase(evicted);
            ref_locator_order_.pop_front();
        }
        ref_locator_order_.push_back(coverage_ref_value);
    }
    ref_locators_[coverage_ref_value] = std::make_tuple(scope, metric, name);
}

void UcapiBackend::register_toggle_ref(const std::string& coverage_ref,
                                       const std::string& scope,
                                       const std::string& object,
                                       const std::vector<std::string>& edges) {
    if (ref_locator_limit_ == 0) return;
    ToggleRef ref;
    ref.scope = scope;
    ref.object = object;
    ref.edges = edges;
    if (toggle_refs_.size() >= ref_locator_limit_ &&
        toggle_refs_.find(coverage_ref) == toggle_refs_.end()) {
        toggle_refs_.erase(toggle_refs_.begin());
    }
    toggle_refs_[coverage_ref] = std::move(ref);
}

bool UcapiBackend::locator_for_ref(const std::string& coverage_ref_value,
                                   std::string* scope, std::string* metric,
                                   std::string* name) const {
    auto it = ref_locators_.find(coverage_ref_value);
    if (it == ref_locators_.end()) return false;
    *scope = std::get<0>(it->second);
    *metric = std::get<1>(it->second);
    *name = std::get<2>(it->second);
    return true;
}

ExclusionResult UcapiBackend::apply_exclusion(
    const std::string& coverage_ref_value, bool excluded,
    const std::string& reason) {
    const UcapiLibrary& api = UcapiLibrary::instance();

    // Toggle signal refs represent a set of edges rather than one leaf.
    auto toggle = toggle_refs_.find(coverage_ref_value);
    if (toggle != toggle_refs_.end()) {
        bool any_applied = false;
        bool any_changed = false;
        for (const auto& edge : toggle->second.edges) {
            bool edge_changed = false;
            if (set_toggle_edge(toggle->second.scope, toggle->second.object,
                                edge, excluded, reason, &edge_changed)) {
                any_applied = true;
                any_changed |= edge_changed;
            }
        }
        if (!any_applied) return ExclusionResult::Failed;
        return any_changed ? ExclusionResult::Changed
                           : ExclusionResult::AlreadyInState;
    }

    auto locator = ref_locators_.find(coverage_ref_value);
    if (locator != ref_locators_.end() &&
        std::get<1>(locator->second) == "assert") {
        const std::string& full_name = std::get<2>(locator->second);
        ucapi::Handle assert_metric = metric_handle(MetricKind::Assert);
        if (assert_metric == nullptr) return ExclusionResult::NotFound;
        ucapi::Handle objects =
            api.qualified_iterate(test_, assert_metric, ucapi::kObjects);
        if (objects == nullptr) return ExclusionResult::NotFound;
        ExclusionResult result = ExclusionResult::NotFound;
        ucapi::Handle object;
        while ((object = api.scan(objects)) != nullptr) {
            ucapi::Handle persistent = api.make_persistent(object);
            if (safe_str(api.get_str(persistent, ucapi::kFullName)) ==
                full_name) {
                const int status =
                    api.get(persistent, nullptr, test_, ucapi::kCovStatus);
                const bool was_excluded =
                    status >= 0 &&
                    (status & ucapi::kStatusExcludedAtReportTime) != 0;
                if (was_excluded == excluded) {
                    if (excluded && !reason.empty()) {
                        write_persistent_annotation(api, persistent, nullptr,
                                                    test_, reason, true);
                    }
                    result = ExclusionResult::AlreadyInState;
                } else if (excluded && exclusion_policy_ == "strict" &&
                           api.get(persistent, nullptr, test_,
                                   ucapi::kCovered) > 0) {
                    result = ExclusionResult::Failed;
                } else {
                    const int updated =
                        status < 0
                            ? (excluded ? ucapi::kStatusExcludedAtReportTime : 0)
                            : (excluded
                                   ? status | ucapi::kStatusExcludedAtReportTime
                                   : status &
                                         ~ucapi::kStatusExcludedAtReportTime);
                    const int rc = api.set(persistent, nullptr, test_,
                                           ucapi::kCovStatus, updated);
                    if (rc == 0) {
                        if (excluded && !reason.empty()) {
                            write_persistent_annotation(api, persistent,
                                                        nullptr, test_, reason,
                                                        true);
                        }
                        const std::size_t dot = full_name.rfind('.');
                        const std::string as_scope =
                            dot == std::string::npos
                                ? std::string()
                                : full_name.substr(0, dot);
                        const std::size_t owner = owning_instance_index(as_scope);
                        if (owner != ScopeInfo::kNoIndex) {
                            mark_scope_dirty(owner);
                        } else {
                            invalidate_code_and_assert_all();
                        }
                        assertion_cache_valid_ = false;
                        result = ExclusionResult::Changed;
                    } else {
                        result = ExclusionResult::Failed;
                    }
                }
                api.release(persistent);
                break;
            }
            api.release(persistent);
        }
        api.release(objects);
        return result;
    }

    ucapi::Handle object = nullptr;
    ucapi::Handle region = nullptr;
    std::string resolved_scope;
    bool resolved_is_assert = false;

    if (locator != ref_locators_.end()) {
        const std::string& scope_name = std::get<0>(locator->second);
        const std::string& metric_name = std::get<1>(locator->second);
        const std::string& full_name = std::get<2>(locator->second);
        const ScopeInfo* scope = find_scope(scope_name);
        MetricKind mkind;
        if (scope != nullptr && metric_kind_from_key(metric_name, &mkind)) {
            if (find_leaf_by_locator(api, metric_handle(mkind), *scope,
                                     full_name, &object, &region)) {
                resolved_scope = scope_name;
            }
        }
    }

    if (object == nullptr) {
        // Fallback for evicted or cold refs: search hinted scope first.
        int hinted_scope = -1;
        RefHashKey hint_key;
        if (ref_hash_key(coverage_ref_value, &hint_key)) {
            auto hint = ref_scope_hints_.find(hint_key);
            if (hint != ref_scope_hints_.end()) {
                hinted_scope = static_cast<int>(hint->second);
            }
        }
        std::vector<const ScopeInfo*> scopes_to_scan;
        if (hinted_scope >= 0 &&
            static_cast<std::size_t>(hinted_scope) < scopes_.size() &&
            scopes_[static_cast<std::size_t>(hinted_scope)].handle != nullptr) {
            scopes_to_scan.push_back(
                &scopes_[static_cast<std::size_t>(hinted_scope)]);
        } else {
            scopes_to_scan.reserve(scopes_.size());
            for (const auto& s : scopes_) scopes_to_scan.push_back(&s);
        }

        // Check assertions first if not constrained to a non-assert scope hint,
        // or always check code metrics + assert metric.
        bool found = false;
        nlohmann::json matched_row;
        for (MetricKind kind : kCodeMetrics) {
            ucapi::Handle mh = metric_handle(kind);
            if (mh == nullptr) continue;
            const std::string mkey = metric_key(kind);
            const std::string mtype = coverage_type_for_metric(mkey);
            for (const ScopeInfo* scope_ptr : scopes_to_scan) {
                if (scope_ptr->handle == nullptr) continue;
                ucapi::Handle reg = api.get_qualified_handle(
                    scope_ptr->handle, mh, ucapi::kIdentity);
                if (reg == nullptr) continue;
                ucapi::Handle objects = api.iterate(reg, ucapi::kObjects);
                if (objects != nullptr) {
                    std::function<bool(ucapi::Handle, const std::string&, int,
                                       const std::string&)>
                        visit = [&](ucapi::Handle node,
                                    const std::string& parent_path,
                                    int inherited_line,
                                    const std::string& inherited_file) -> bool {
                        const int type =
                            api.get(node, reg, nullptr, ucapi::kType);
                        const std::string name =
                            safe_str(api.get_str(node, ucapi::kName));
                        const std::string path =
                            parent_path.empty() ? name
                                                : parent_path + "." + name;
                        const int ot = api.get_object_type != nullptr
                                           ? api.get_object_type(node)
                                           : -1;
                        if (is_leaf_type(type)) {
                            nlohmann::json row = nlohmann::json::object();
                            row["metric"] = mkey;
                            row["scope"] = scope_ptr->full_name;
                            row["type"] = mtype;
                            row["name"] = name;
                            row["full_name"] = scope_ptr->full_name + "." + path;
                            bool hit = ref_matches(row, coverage_ref_value);
                            if (!hit) {
                                std::string file = inherited_file;
                                int line_no = inherited_line;
                                if (kind == MetricKind::Toggle) {
                                    if (file.empty()) {
                                        const std::string raw = safe_str(
                                            api.get_str(node, ucapi::kFileName));
                                        if (raw.rfind("File name not available",
                                                      0) != 0) {
                                            file = raw;
                                        }
                                    }
                                } else {
                                    file = safe_str(
                                        api.get_str(node, ucapi::kFileName));
                                    int own_line = 0;
                                    if (kind == MetricKind::Line ||
                                        (kind == MetricKind::Branch &&
                                         is_branch_located_object(ot)) ||
                                        (kind == MetricKind::Condition &&
                                         is_cond_located_object(ot)) ||
                                        (kind == MetricKind::Fsm &&
                                         is_fsm_located_object(ot))) {
                                        own_line = api.get(node, reg, test_,
                                                           ucapi::kLineNo);
                                    }
                                    if (own_line > 0) line_no = own_line;
                                }
                                if (!file.empty() || line_no > 0) {
                                    row["evidence"] = {{"file", file},
                                                       {"line", line_no}};
                                    hit = ref_matches(row, coverage_ref_value);
                                }
                            }
                            if (hit) {
                                object = api.make_persistent(node);
                                region = api.make_persistent(reg);
                                matched_row = std::move(row);
                                resolved_scope = scope_ptr->full_name;
                                return true;
                            }
                            return false;
                        }
                        if (type != ucapi::kContainer) return false;
                        int child_line = inherited_line;
                        std::string child_file = inherited_file;
                        if (kind == MetricKind::Toggle) {
                            if (is_toggle_signal_object(ot)) {
                                const int l =
                                    api.get(node, reg, test_, ucapi::kLineNo);
                                if (l > 0) child_line = l;
                                const std::string f = safe_str(
                                    api.get_str(node, ucapi::kFileName));
                                if (!f.empty() &&
                                    f.rfind("File name not available", 0) != 0) {
                                    child_file = f;
                                }
                            }
                        } else if (kind == MetricKind::Line ||
                                   (kind == MetricKind::Branch &&
                                    is_branch_located_object(ot)) ||
                                   (kind == MetricKind::Condition &&
                                    is_cond_located_object(ot)) ||
                                   (kind == MetricKind::Fsm &&
                                    is_fsm_located_object(ot))) {
                            const int l =
                                api.get(node, reg, test_, ucapi::kLineNo);
                            if (l > 0) child_line = l;
                        }
                        ucapi::Handle kids = api.iterate(node, ucapi::kObjects);
                        if (kids == nullptr) return false;
                        ucapi::Handle kid;
                        bool hit = false;
                        while (!hit && (kid = api.scan(kids)) != nullptr) {
                            hit = visit(kid, path, child_line, child_file);
                        }
                        api.release(kids);
                        return hit;
                    };
                    ucapi::Handle item;
                    while (!found && (item = api.scan(objects)) != nullptr) {
                        found = visit(item, "", 0, "");
                    }
                    api.release(objects);
                }
                api.release(reg);
                if (found) break;
            }
            if (found) break;
        }
        if (!found) {
            ucapi::Handle am = metric_handle(MetricKind::Assert);
            if (am != nullptr) {
                ucapi::Handle objects =
                    api.qualified_iterate(test_, am, ucapi::kObjects);
                if (objects != nullptr) {
                    ucapi::Handle item;
                    while (!found && (item = api.scan(objects)) != nullptr) {
                        ucapi::Handle persistent = api.make_persistent(item);
                        const std::string full =
                            safe_str(api.get_str(persistent, ucapi::kFullName));
                        const std::size_t dot = full.rfind('.');
                        nlohmann::json row = nlohmann::json::object();
                        row["metric"] = "assert";
                        row["scope"] = dot == std::string::npos
                                           ? std::string()
                                           : full.substr(0, dot);
                        row["type"] = "assert";
                        row["name"] =
                            safe_str(api.get_str(persistent, ucapi::kName));
                        row["full_name"] = full;
                        if (ref_matches(row, coverage_ref_value)) {
                            object = persistent;
                            region = nullptr;
                            resolved_scope = row["scope"].get<std::string>();
                            resolved_is_assert = true;
                            matched_row = std::move(row);
                            found = true;
                        } else {
                            api.release(persistent);
                        }
                    }
                    api.release(objects);
                }
            }
        }
        if (!found) return ExclusionResult::NotFound;
        if (matched_row.contains("scope") && matched_row.contains("metric") &&
            matched_row.contains("full_name")) {
            register_ref(coverage_ref_value,
                         matched_row.at("scope").get<std::string>(),
                         matched_row.at("metric").get<std::string>(),
                         matched_row.at("full_name").get<std::string>());
        }
    }

    const int status = api.get(object, region, test_, ucapi::kCovStatus);
    const bool was_excluded =
        status >= 0 && (status & ucapi::kStatusExcludedAtReportTime) != 0;
    if (was_excluded == excluded) {
        if (excluded && !reason.empty()) {
            write_persistent_annotation(api, object, region, test_, reason,
                                        true);
        }
        api.release(object);
        if (region != nullptr) api.release(region);
        return ExclusionResult::AlreadyInState;
    }

    const int updated =
        status < 0
            ? (excluded ? ucapi::kStatusExcludedAtReportTime : 0)
            : (excluded ? (status | ucapi::kStatusExcludedAtReportTime)
                        : (status & ~ucapi::kStatusExcludedAtReportTime));
    const int rc = api.set(object, region, test_, ucapi::kCovStatus, updated);
    if (rc == 0) {
        if (excluded && !reason.empty()) {
            write_persistent_annotation(api, object, region, test_, reason,
                                        true);
        }
        const std::size_t owner = owning_instance_index(resolved_scope);
        if (owner != ScopeInfo::kNoIndex) {
            mark_scope_dirty(owner);
        } else {
            invalidate_code_and_assert_all();
        }
        if (resolved_is_assert) assertion_cache_valid_ = false;
    }
    api.release(object);
    if (region != nullptr) api.release(region);
    return rc == 0 ? ExclusionResult::Changed : ExclusionResult::Failed;
}

bool UcapiBackend::set_exclusion(const std::string& coverage_ref_value,
                                 bool excluded, const std::string& reason) {
    const ExclusionResult res =
        apply_exclusion(coverage_ref_value, excluded, reason);
    return res == ExclusionResult::Changed ||
           res == ExclusionResult::AlreadyInState;
}

bool UcapiBackend::exclude_assertion(const std::string& full_name,
                                     bool excluded, const std::string& reason,
                                     bool* changed_out,
                                     ResolvedLeafInfo* resolved_out) {
    if (changed_out != nullptr) *changed_out = false;
    const UcapiLibrary& api = UcapiLibrary::instance();
    ucapi::Handle assert_metric = metric_handle(MetricKind::Assert);
    if (assert_metric == nullptr) return false;
    ucapi::Handle objects =
        api.qualified_iterate(test_, assert_metric, ucapi::kObjects);
    if (objects == nullptr) return false;
    bool done = false;
    ucapi::Handle object;
    while ((object = api.scan(objects)) != nullptr) {
        ucapi::Handle persistent = api.make_persistent(object);
        if (safe_str(api.get_str(persistent, ucapi::kFullName)) == full_name) {
            if (excluded && exclusion_policy_ == "strict") {
                const long covered =
                    api.get(persistent, nullptr, test_, ucapi::kCovered);
                if (covered > 0) {
                    api.release(persistent);
                    done = false;
                    break;
                }
            }
            const int status =
                api.get(persistent, nullptr, test_, ucapi::kCovStatus);
            const int updated =
                status < 0
                    ? (excluded ? ucapi::kStatusExcludedAtReportTime : 0)
                    : (excluded ? (status | ucapi::kStatusExcludedAtReportTime)
                                : (status & ~ucapi::kStatusExcludedAtReportTime));
            const int rc =
                updated == status
                    ? 0
                    : api.set(persistent, nullptr, test_, ucapi::kCovStatus,
                              updated);
            if (rc == 0) {
                if (resolved_out != nullptr) {
                    resolved_out->name =
                        safe_str(api.get_str(persistent, ucapi::kName));
                    resolved_out->full_name = full_name;
                    resolved_out->type = "assert";
                }
                if (excluded && !reason.empty()) {
                    write_persistent_annotation(api, persistent, nullptr, test_,
                                                reason, true);
                }
                if (updated != status) {
                    if (changed_out != nullptr) *changed_out = true;
                    const std::size_t dot = full_name.rfind('.');
                    const std::string as_scope =
                        dot == std::string::npos ? std::string()
                                                 : full_name.substr(0, dot);
                    const std::size_t owner = owning_instance_index(as_scope);
                    if (owner != ScopeInfo::kNoIndex) {
                        mark_scope_dirty(owner);
                    } else {
                        invalidate_code_and_assert_all();
                    }
                    assertion_cache_valid_ = false;
                }
                done = true;
            }
            api.release(persistent);
            break;
        }
        api.release(persistent);
    }
    api.release(objects);
    return done;
}

bool UcapiBackend::exclude_leaf(const std::string& scope_name,
                                const std::string& metric,
                                const std::string& name,
                                const std::string& reason,
                                bool* changed_out,
                                ResolvedLeafInfo* resolved_out) {
    if (changed_out != nullptr) *changed_out = false;
    const UcapiLibrary& api = UcapiLibrary::instance();
    const ScopeInfo* scope = find_scope(scope_name);
    if (scope == nullptr || scope->handle == nullptr) return false;
    MetricKind mkind;
    if (!metric_kind_from_key(metric, &mkind)) return false;
    ucapi::Handle object = nullptr;
    ucapi::Handle region = nullptr;
    std::string resolved_full;
    if (!find_leaf_by_locator(api, metric_handle(mkind), *scope, name, &object,
                              &region, &resolved_full)) {
        return false;
    }
    if (exclusion_policy_ == "strict") {
        const long covered = api.get(object, region, test_, ucapi::kCovered);
        if (covered > 0) {
            api.release(object);
            api.release(region);
            return false;
        }
    }
    const int status = api.get(object, region, test_, ucapi::kCovStatus);
    const int updated = status | ucapi::kStatusExcludedAtReportTime;
    const int rc =
        updated == status
            ? 0
            : api.set(object, region, test_, ucapi::kCovStatus, updated);
    if (rc == 0) {
        if (resolved_out != nullptr) {
            resolved_out->name = safe_str(api.get_str(object, ucapi::kName));
            resolved_out->full_name = resolved_full;
            const std::string raw_file =
                safe_str(api.get_str(object, ucapi::kFileName));
            if (!raw_file.empty() &&
                raw_file.rfind("File name not available", 0) != 0) {
                resolved_out->file = raw_file;
            }
            const int ot =
                api.get_object_type != nullptr ? api.get_object_type(object) : -1;
            const bool can_query_line =
                (metric == "line") ||
                (metric == "branch" && is_branch_located_object(ot)) ||
                (metric == "condition" && is_cond_located_object(ot)) ||
                (metric == "fsm" && is_fsm_located_object(ot));
            if (can_query_line) {
                const int ln = api.get(object, region, test_, ucapi::kLineNo);
                if (ln > 0) resolved_out->line_no = ln;
            }
            if (metric == "fsm") {
                const bool is_state =
                    ot == ucapi::kFsmStateObject ||
                    resolved_full.find(".states.") != std::string::npos;
                resolved_out->type =
                    is_state ? "npiCovStateBin" : "npiCovTransBin";
            } else {
                resolved_out->type = coverage_type_for_metric(metric);
            }
        }
        if (!reason.empty()) {
            write_persistent_annotation(api, object, region, test_, reason,
                                        true);
        }
        if (updated != status) {
            if (changed_out != nullptr) *changed_out = true;
            mark_scope_dirty(scope->index);
        }
    }
    api.release(object);
    api.release(region);
    return rc == 0;
}

bool UcapiBackend::set_toggle_edge(const std::string& scope_name,
                                   const std::string& object,
                                   const std::string& edge, bool excluded,
                                   const std::string& reason,
                                   bool* changed_out,
                                   ResolvedLeafInfo* resolved_out) {
    if (changed_out != nullptr) *changed_out = false;
    const UcapiLibrary& api = UcapiLibrary::instance();
    const ScopeInfo* scope = find_scope(scope_name);
    ucapi::Handle tgl_metric = metric_handle(MetricKind::Toggle);
    if (scope == nullptr || scope->handle == nullptr || tgl_metric == nullptr) {
        return false;
    }
    auto normalize = [](const std::string& value) {
        std::string out;
        out.reserve(value.size());
        for (char ch : value) {
            if (ch != ' ') out.push_back(ch);
        }
        return out;
    };
    const std::string& base = object;
    const std::string wanted_edge = normalize(edge);
    bool handled = false;
    bool mutated = false;

    ucapi::Handle region =
        api.get_qualified_handle(scope->handle, tgl_metric, ucapi::kIdentity);
    if (region == nullptr) return false;

    const bool base_has_index = base.find('[') != std::string::npos;
    auto base_matches = [&](const std::string& p) {
        if (base.empty()) return false;
        std::size_t pos = 0;
        while ((pos = p.find(base, pos)) != std::string::npos) {
            const bool left_ok =
                (pos == 0 || p[pos - 1] == '.' || p[pos - 1] == '/');
            const std::size_t end = pos + base.size();
            const bool right_ok =
                (end == p.size() || p[end] == '.' || p[end] == '/' ||
                 (!base_has_index && p[end] == '['));
            if (left_ok && right_ok) return true;
            pos += 1;
        }
        return false;
    };

    std::function<void(ucapi::Handle, const std::string&, int,
                       const std::string&)>
        walk = [&](ucapi::Handle node, const std::string& parent,
                   int inherited_line, const std::string& inherited_file) {
            if (handled) return;
            const int type = api.get(node, region, test_, ucapi::kType);
            const std::string name = safe_str(api.get_str(node, ucapi::kName));
            if (is_leaf_type(type) && normalize(name) == wanted_edge &&
                base_matches(parent)) {
                const long covered =
                    api.get(node, region, test_, ucapi::kCovered);
                if (excluded && exclusion_policy_ == "strict" && covered > 0) {
                    return;
                }
                const int status =
                    api.get(node, region, test_, ucapi::kCovStatus);
                const int updated =
                    excluded
                        ? (status | ucapi::kStatusExcludedAtReportTime)
                        : (status & ~ucapi::kStatusExcludedAtReportTime);
                bool ok = false;
                if (updated != status) {
                    if (api.set(node, region, test_, ucapi::kCovStatus,
                                updated) == 0) {
                        if (excluded && !reason.empty()) {
                            write_persistent_annotation(api, node, region,
                                                        test_, reason, false);
                        }
                        ok = true;
                        mutated = true;
                    }
                } else {
                    if (excluded && !reason.empty()) {
                        write_persistent_annotation(api, node, region, test_,
                                                    reason, false);
                    }
                    ok = true;
                }
                if (ok) {
                    handled = true;
                    if (resolved_out != nullptr) {
                        resolved_out->name = name;
                        resolved_out->full_name =
                            parent.empty()
                                ? scope_name + "." + name
                                : scope_name + "." + parent + "." + name;
                        const std::size_t dot = parent.rfind('.');
                        resolved_out->object_name =
                            dot == std::string::npos ? parent
                                                     : parent.substr(dot + 1);
                        if (!inherited_file.empty()) {
                            resolved_out->file = inherited_file;
                        } else {
                            const std::string raw_file =
                                safe_str(api.get_str(node, ucapi::kFileName));
                            if (raw_file.rfind("File name not available", 0) !=
                                0) {
                                resolved_out->file = raw_file;
                            }
                        }
                        resolved_out->line_no = inherited_line;
                        resolved_out->type = "npiCovToggleBin";
                    }
                }
                return;
            }
            if (type != ucapi::kContainer) return;
            int child_line = inherited_line;
            std::string child_file = inherited_file;
            if (child_line <= 0 || child_file.empty()) {
                const int object_type = api.get_object_type != nullptr
                                            ? api.get_object_type(node)
                                            : -1;
                if (is_toggle_signal_object(object_type)) {
                    if (child_line <= 0) {
                        const int ln =
                            api.get(node, region, test_, ucapi::kLineNo);
                        if (ln > 0) child_line = ln;
                    }
                    if (child_file.empty()) {
                        const std::string raw_file =
                            safe_str(api.get_str(node, ucapi::kFileName));
                        if (!raw_file.empty() &&
                            raw_file.rfind("File name not available", 0) != 0) {
                            child_file = raw_file;
                        }
                    }
                }
            }
            ucapi::Handle kids = api.iterate(node, ucapi::kObjects);
            if (kids == nullptr) return;
            const std::string child_parent =
                parent.empty() ? name : parent + "." + name;
            ucapi::Handle kid;
            while (!handled && (kid = api.scan(kids)) != nullptr) {
                walk(kid, child_parent, child_line, child_file);
            }
            api.release(kids);
        };

    ucapi::Handle objects = api.iterate(region, ucapi::kObjects);
    if (objects != nullptr) {
        ucapi::Handle object_handle;
        while (!handled && (object_handle = api.scan(objects)) != nullptr) {
            walk(object_handle, "", 0, "");
        }
        api.release(objects);
    }
    api.release(region);
    if (mutated) {
        if (changed_out != nullptr) *changed_out = true;
        mark_scope_dirty(scope->index);
    }
    return handled;
}

bool UcapiBackend::restore_leaf(const std::string& scope_name,
                                const std::string& metric,
                                const std::string& name) {
    const UcapiLibrary& api = UcapiLibrary::instance();
    const ScopeInfo* scope = find_scope(scope_name);
    if (scope == nullptr || scope->handle == nullptr) return false;
    MetricKind mkind;
    if (!metric_kind_from_key(metric, &mkind)) return false;
    ucapi::Handle object = nullptr;
    ucapi::Handle region = nullptr;
    if (!find_leaf_by_locator(api, metric_handle(mkind), *scope, name, &object,
                              &region)) {
        return false;
    }
    const int status = api.get(object, region, test_, ucapi::kCovStatus);
    const int updated = status & ~ucapi::kStatusExcludedAtReportTime;
    const int rc =
        updated == status
            ? 0
            : api.set(object, region, test_, ucapi::kCovStatus, updated);
    api.release(object);
    api.release(region);
    if (rc == 0 && updated != status) mark_scope_dirty(scope->index);
    return rc == 0;
}

std::size_t UcapiBackend::exclude_line(const std::string& scope_name,
                                       int line_no, const std::string& reason,
                                       const std::string& source_file,
                                       bool* changed_out,
                                       ResolvedLeafInfo* resolved_out) {
    if (changed_out != nullptr) *changed_out = false;
    const UcapiLibrary& api = UcapiLibrary::instance();
    const ScopeInfo* scope = find_scope(scope_name);
    ucapi::Handle line_metric = metric_handle(MetricKind::Line);
    if (scope == nullptr || scope->handle == nullptr || line_no <= 0 ||
        line_metric == nullptr) {
        return 0;
    }
    ucapi::Handle region =
        api.get_qualified_handle(scope->handle, line_metric, ucapi::kIdentity);
    if (region == nullptr) return 0;

    struct MatchedLineLeaf {
        ucapi::Handle handle = nullptr;
        std::string name;
        std::string full_name;
        std::string file;
    };
    std::vector<MatchedLineLeaf> leaves;
    std::function<void(ucapi::Handle, const std::string&)> collect =
        [&](ucapi::Handle obj, const std::string& parent_path) {
            const int type = api.get(obj, region, nullptr, ucapi::kType);
            const std::string name = safe_str(api.get_str(obj, ucapi::kName));
            const std::string path =
                parent_path.empty() ? name : parent_path + "." + name;
            if (is_leaf_type(type)) {
                const int object_line =
                    api.get(obj, region, test_, ucapi::kLineNo);
                if (object_line != line_no) return;
                const std::string object_file =
                    safe_str(api.get_str(obj, ucapi::kFileName));
                const bool file_matches =
                    source_file.empty() || object_file == source_file ||
                    (object_file.size() > source_file.size() &&
                     object_file.compare(
                         object_file.size() - source_file.size(),
                         source_file.size(), source_file) == 0 &&
                     object_file[object_file.size() - source_file.size() - 1] ==
                         '/');
                if (file_matches) {
                    leaves.push_back(
                        MatchedLineLeaf{api.make_persistent(obj), name,
                                        scope->full_name + "." + path,
                                        object_file});
                }
                return;
            }
            if (type != ucapi::kContainer) return;
            ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
            if (kids == nullptr) return;
            ucapi::Handle kid;
            while ((kid = api.scan(kids)) != nullptr) collect(kid, path);
            api.release(kids);
        };

    ucapi::Handle objects = api.iterate(region, ucapi::kObjects);
    if (objects != nullptr) {
        ucapi::Handle object;
        while ((object = api.scan(objects)) != nullptr) collect(object, "");
        api.release(objects);
    }

    bool strict_skipped = false;
    if (exclusion_policy_ == "strict") {
        for (const auto& leaf : leaves) {
            if (api.get(leaf.handle, region, test_, ucapi::kCovered) > 0) {
                strict_skipped = true;
                break;
            }
        }
    }

    std::size_t changed = 0;
    std::size_t matched = 0;
    bool annotation_written = false;
    if (strict_skipped) {
        for (const auto& leaf : leaves) api.release(leaf.handle);
    } else {
        for (const auto& leaf : leaves) {
            ++matched;
            if (matched == 1 && resolved_out != nullptr) {
                resolved_out->name = leaf.name;
                resolved_out->full_name = leaf.full_name;
                resolved_out->file = leaf.file;
                resolved_out->line_no = line_no;
                resolved_out->type = "npiCovStmtBin";
            }
            const int status =
                api.get(leaf.handle, region, test_, ucapi::kCovStatus);
            const int updated = status | ucapi::kStatusExcludedAtReportTime;
            if (updated != status &&
                api.set(leaf.handle, region, test_, ucapi::kCovStatus,
                        updated) == 0) {
                ++changed;
                if (!reason.empty() && !annotation_written) {
                    write_persistent_annotation(api, leaf.handle, region, test_,
                                                reason, true);
                    annotation_written = true;
                }
            }
            api.release(leaf.handle);
        }
    }
    api.release(region);
    if (changed > 0) {
        if (changed_out != nullptr) *changed_out = true;
        mark_scope_dirty(scope->index);
    }
    if (strict_skipped) return 0;
    return changed > 0 ? changed : matched;
}

std::vector<std::string> UcapiBackend::line_leaf_full_names(
    const std::string& scope_name, int line_no,
    const std::string& source_file) {
    const UcapiLibrary& api = UcapiLibrary::instance();
    const ScopeInfo* scope = find_scope(scope_name);
    std::vector<std::string> out;
    ucapi::Handle line_metric = metric_handle(MetricKind::Line);
    if (scope == nullptr || scope->handle == nullptr || line_no <= 0 ||
        line_metric == nullptr) {
        return out;
    }
    ucapi::Handle region =
        api.get_qualified_handle(scope->handle, line_metric, ucapi::kIdentity);
    if (region == nullptr) return out;

    std::function<void(ucapi::Handle, const std::string&)> visit =
        [&](ucapi::Handle obj, const std::string& parent_path) {
            const int type = api.get(obj, region, nullptr, ucapi::kType);
            const std::string name = safe_str(api.get_str(obj, ucapi::kName));
            const std::string path =
                parent_path.empty() ? name : parent_path + "." + name;
            if (is_leaf_type(type)) {
                if (api.get(obj, region, test_, ucapi::kLineNo) != line_no) {
                    return;
                }
                const std::string object_file =
                    safe_str(api.get_str(obj, ucapi::kFileName));
                const bool file_matches =
                    source_file.empty() || object_file == source_file ||
                    (object_file.size() > source_file.size() &&
                     object_file.compare(
                         object_file.size() - source_file.size(),
                         source_file.size(), source_file) == 0 &&
                     object_file[object_file.size() - source_file.size() - 1] ==
                         '/');
                if (file_matches) {
                    out.push_back(scope->full_name + "." + path);
                }
                return;
            }
            if (type != ucapi::kContainer) return;
            ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
            if (kids == nullptr) return;
            ucapi::Handle kid;
            while ((kid = api.scan(kids)) != nullptr) visit(kid, path);
            api.release(kids);
        };

    ucapi::Handle objects = api.iterate(region, ucapi::kObjects);
    if (objects != nullptr) {
        ucapi::Handle object;
        while ((object = api.scan(objects)) != nullptr) visit(object, "");
        api.release(objects);
    }
    api.release(region);
    return out;
}

bool UcapiBackend::scope_has_covered_objects(const std::string& scope_name,
                                             bool recursive) const {
    const UcapiLibrary& api = UcapiLibrary::instance();
    const ScopeInfo* root = find_scope(scope_name);
    if (root == nullptr) return false;

    auto region_has_covered = [&](ucapi::Handle inst, int prop) {
        for (MetricKind kind : kNonFunctionalMetrics) {
            ucapi::Handle mh = metric_handle(kind);
            if (mh == nullptr) continue;
            ucapi::Handle region =
                api.get_qualified_handle(inst, mh, ucapi::kIdentity);
            if (region == nullptr) continue;
            const long cov = api.get(region, nullptr, test_, prop);
            api.release(region);
            if (cov > 0) return true;
        }
        return false;
    };

    if (!recursive) {
        if (root->handle == nullptr) return false;
        return region_has_covered(root->handle, ucapi::kCovered);
    }

    if (root->handle != nullptr) {
        // O(6) check across all 6 metrics (including generate-block asserts
        // and FSM states) via UCAPI deep covered.
        return region_has_covered(root->handle, ucapi::kDeepCovered);
    }

    // Synthetic root (e.g. generate block): check nearest real descendants.
    std::vector<std::size_t> stack = child_indices_[root->index];
    while (!stack.empty()) {
        const std::size_t idx = stack.back();
        stack.pop_back();
        if (scopes_[idx].handle != nullptr) {
            if (region_has_covered(scopes_[idx].handle, ucapi::kDeepCovered)) {
                return true;
            }
        } else {
            const auto& kids = child_indices_[idx];
            stack.insert(stack.end(), kids.begin(), kids.end());
        }
    }
    return false;
}

std::size_t UcapiBackend::exclude_scope(
    const std::string& scope_name, bool recursive, const std::string& reason,
    std::vector<std::string>* changed_scopes) {
    const UcapiLibrary& api = UcapiLibrary::instance();
    const std::vector<std::size_t> targets =
        subtree_scope_indices(scope_name, recursive, /*real_only=*/true);
    if (targets.empty()) return 0;

    const int excluded_bit = ucapi::kStatusExcludedAtReportTime;
    const bool strict = (exclusion_policy_ == "strict");

    auto six_metric_totals = [&](ucapi::Handle inst, long* out_cov,
                                 long* out_able) {
        long cov_sum = 0;
        long able_sum = 0;
        for (MetricKind kind : kNonFunctionalMetrics) {
            ucapi::Handle mh = metric_handle(kind);
            if (mh == nullptr) continue;
            ucapi::Handle region =
                api.get_qualified_handle(inst, mh, ucapi::kIdentity);
            if (region == nullptr) continue;
            if (out_cov != nullptr) {
                const long cov =
                    api.get(region, nullptr, test_, ucapi::kCovered);
                if (cov > 0) cov_sum += cov;
            }
            if (out_able != nullptr) {
                const long able =
                    api.get(region, nullptr, test_, ucapi::kCoverable);
                if (able > 0) able_sum += able;
            }
            api.release(region);
        }
        if (out_cov != nullptr) *out_cov = cov_sum;
        if (out_able != nullptr) *out_able = able_sum;
    };

    std::size_t total_changed = 0;
    std::vector<std::size_t> mutated_indices;
    mutated_indices.reserve(targets.size());

    for (std::size_t idx : targets) {
        const ScopeInfo& scope = scopes_[idx];
        if (scope.handle == nullptr) continue;
        const int scope_status =
            api.get(scope.handle, nullptr, test_, ucapi::kCovStatus);
        if (scope_status >= 0 && (scope_status & excluded_bit) != 0) {
            continue;
        }
        long before_cov = 0;
        long before_able = 0;
        six_metric_totals(scope.handle, strict ? &before_cov : nullptr,
                          &before_able);
        if (before_able <= 0) continue;
        if (strict && before_cov > 0) continue;

        const int updated =
            scope_status < 0 ? excluded_bit : (scope_status | excluded_bit);
        const int rc =
            api.set(scope.handle, nullptr, test_, ucapi::kCovStatus, updated);
        if (rc != 0) continue;

        long after_able = 0;
        six_metric_totals(scope.handle, nullptr, &after_able);
        const std::size_t delta =
            before_able > after_able
                ? static_cast<std::size_t>(before_able - after_able)
                : 0;
        if (delta == 0) continue;

        if (!reason.empty()) {
            write_persistent_annotation(api, scope.handle, nullptr, test_,
                                        reason, true);
        }
        total_changed += delta;
        mutated_indices.push_back(idx);
        if (changed_scopes != nullptr) {
            changed_scopes->push_back(scope.full_name);
        }
    }

    if (!mutated_indices.empty()) {
        mark_scopes_dirty(mutated_indices);
        assertion_cache_valid_ = false;
    }
    return total_changed;
}

std::size_t UcapiBackend::restore_scope(const std::string& scope_name,
                                        bool recursive) {
    const UcapiLibrary& api = UcapiLibrary::instance();
    const std::vector<std::size_t> targets =
        subtree_scope_indices(scope_name, recursive, /*real_only=*/true);
    if (targets.empty()) return 0;

    const int excluded_bit = ucapi::kStatusExcludedAtReportTime;
    const int partial_bit = ucapi::kStatusPartiallyExcluded;

    auto six_metric_able = [&](ucapi::Handle inst) {
        long able_sum = 0;
        for (MetricKind kind : kNonFunctionalMetrics) {
            ucapi::Handle mh = metric_handle(kind);
            if (mh == nullptr) continue;
            ucapi::Handle region =
                api.get_qualified_handle(inst, mh, ucapi::kIdentity);
            if (region == nullptr) continue;
            const long able =
                api.get(region, nullptr, test_, ucapi::kCoverable);
            api.release(region);
            if (able > 0) able_sum += able;
        }
        return able_sum;
    };

    std::size_t total_changed = 0;
    std::vector<std::size_t> mutated_indices;
    std::unordered_set<std::size_t> partial_assert_scopes;

    for (std::size_t idx : targets) {
        const ScopeInfo& scope = scopes_[idx];
        if (scope.handle == nullptr) continue;
        const int scope_status =
            api.get(scope.handle, nullptr, test_, ucapi::kCovStatus);
        std::size_t scope_delta = 0;
        if (scope_status >= 0 && (scope_status & excluded_bit) != 0) {
            const long before_able = six_metric_able(scope.handle);
            if (api.set(scope.handle, nullptr, test_, ucapi::kCovStatus,
                        scope_status & ~excluded_bit) == 0) {
                const long after_able = six_metric_able(scope.handle);
                if (after_able > before_able) {
                    scope_delta +=
                        static_cast<std::size_t>(after_able - before_able);
                }
            }
        }
        const int post_status =
            api.get(scope.handle, nullptr, test_, ucapi::kCovStatus);
        if (post_status >= 0 && (post_status & partial_bit) != 0) {
            for (MetricKind kind : kCodeMetrics) {
                ucapi::Handle mh = metric_handle(kind);
                if (mh == nullptr) continue;
                ucapi::Handle region = api.get_qualified_handle(
                    scope.handle, mh, ucapi::kIdentity);
                if (region == nullptr) continue;
                ucapi::Handle objects = api.iterate(region, ucapi::kObjects);
                if (objects != nullptr) {
                    ucapi::Handle obj;
                    while ((obj = api.scan(objects)) != nullptr) {
                        scope_delta +=
                            clear_subtree_leaves(api, obj, region, test_);
                    }
                    api.release(objects);
                }
                api.release(region);
            }
            partial_assert_scopes.insert(idx);
        }
        if (scope_delta > 0) {
            total_changed += scope_delta;
            mutated_indices.push_back(idx);
        }
    }

    if (!partial_assert_scopes.empty()) {
        ucapi::Handle am = metric_handle(MetricKind::Assert);
        if (am != nullptr) {
            ucapi::Handle objects =
                api.qualified_iterate(test_, am, ucapi::kObjects);
            if (objects != nullptr) {
                ucapi::Handle obj;
                while ((obj = api.scan(objects)) != nullptr) {
                    ucapi::Handle persistent = api.make_persistent(obj);
                    const int st =
                        api.get(persistent, nullptr, test_, ucapi::kCovStatus);
                    if (st >= 0 && (st & excluded_bit) != 0) {
                        const std::string full =
                            safe_str(api.get_str(persistent, ucapi::kFullName));
                        const std::size_t dot = full.rfind('.');
                        const std::string as_scope =
                            dot == std::string::npos ? std::string()
                                                     : full.substr(0, dot);
                        const std::size_t owner =
                            owning_instance_index(as_scope);
                        if (partial_assert_scopes.find(owner) !=
                            partial_assert_scopes.end()) {
                            if (api.set(persistent, nullptr, test_,
                                        ucapi::kCovStatus,
                                        st & ~excluded_bit) == 0) {
                                ++total_changed;
                                mutated_indices.push_back(owner);
                            }
                        }
                    }
                    api.release(persistent);
                }
                api.release(objects);
            }
        }
    }

    if (!mutated_indices.empty()) {
        mark_scopes_dirty(mutated_indices);
        assertion_cache_valid_ = false;
    }
    return total_changed;
}

std::string UcapiBackend::functional_target_kind(
    const std::string& scope, const std::string& covergroup,
    const std::string& item) const {
    if (item.empty()) return std::string();
    const UcapiLibrary& api = UcapiLibrary::instance();
    ucapi::Handle tb_metric = metric_handle(MetricKind::Functional);
    if (tb_metric == nullptr) return std::string();
    std::string result;
    ucapi::Handle groups =
        api.qualified_iterate(test_, tb_metric, ucapi::kDefinitions);
    if (groups == nullptr) return result;
    ucapi::Handle group;
    while (result.empty() && (group = api.scan(groups)) != nullptr) {
        ucapi::Handle persistent_group = api.make_persistent(group);
        ucapi::Handle variants = api.qualified_iterate(
            persistent_group, tb_metric, ucapi::kDefinitions);
        ucapi::Handle variant;
        while (result.empty() && variants != nullptr &&
               (variant = api.scan(variants)) != nullptr) {
            const std::string full_name =
                safe_str(api.get_str(variant, ucapi::kFullName));
            const bool name_match =
                full_name == covergroup ||
                (!scope.empty() && full_name == scope + "::" + covergroup);
            if (!name_match) continue;
            ucapi::Handle persistent_variant = api.make_persistent(variant);
            ucapi::Handle kids =
                api.iterate(persistent_variant, ucapi::kObjects);
            ucapi::Handle kid;
            while (kids != nullptr && (kid = api.scan(kids)) != nullptr) {
                if (safe_str(api.get_str(kid, ucapi::kName)) != item) continue;
                const int object_type = api.get_object_type != nullptr
                                            ? api.get_object_type(kid)
                                            : -1;
                if (object_type == ucapi::kCoverPointCovDefObject ||
                    object_type == ucapi::kCoverPointCovInstObject) {
                    result = "coverpoint";
                } else if (object_type == ucapi::kCrossPointCovDefObject ||
                           object_type == ucapi::kCrossPointCovInstObject) {
                    result = "cross";
                }
                break;
            }
            if (kids != nullptr) api.release(kids);
            api.release(persistent_variant);
        }
        if (variants != nullptr) api.release(variants);
        api.release(persistent_group);
    }
    api.release(groups);
    return result;
}

bool UcapiBackend::functional_target_exists(const std::string& scope,
                                            const std::string& covergroup,
                                            const std::string& target_kind,
                                            const std::string& item) const {
    const UcapiLibrary& api = UcapiLibrary::instance();
    ucapi::Handle tb_metric = metric_handle(MetricKind::Functional);
    if (tb_metric == nullptr) return false;
    bool found = false;
    ucapi::Handle groups =
        api.qualified_iterate(test_, tb_metric, ucapi::kDefinitions);
    if (groups == nullptr) return false;
    ucapi::Handle group;
    while (!found && (group = api.scan(groups)) != nullptr) {
        ucapi::Handle persistent_group = api.make_persistent(group);
        ucapi::Handle variants = api.qualified_iterate(
            persistent_group, tb_metric, ucapi::kDefinitions);
        if (variants != nullptr) {
            ucapi::Handle variant;
            while (!found && (variant = api.scan(variants)) != nullptr) {
                const std::string full_name =
                    safe_str(api.get_str(variant, ucapi::kFullName));
                const bool name_match =
                    full_name == covergroup ||
                    (!scope.empty() && full_name == scope + "::" + covergroup);
                if (!name_match) continue;
                if (target_kind == "covergroup") {
                    found = true;
                } else if (target_kind == "bin") {
                    std::string bin_qualifier;
                    std::string wanted = item;
                    const std::size_t separator = item.find('\x1f');
                    if (separator != std::string::npos) {
                        bin_qualifier = item.substr(0, separator);
                        wanted = item.substr(separator + 1);
                    }
                    const std::string wanted_cross_key =
                        canonical_cross_bin_key(wanted);
                    ucapi::Handle persistent_variant =
                        api.make_persistent(variant);
                    std::function<void(ucapi::Handle, const std::string&)>
                        walk_exists = [&](ucapi::Handle node,
                                          const std::string& ancestor) {
                            if (found) return;
                            const int node_type = api.get(
                                node, persistent_variant, test_, ucapi::kType);
                            const std::string node_name =
                                safe_str(api.get_str(node, ucapi::kName));
                            if (node_type != ucapi::kContainer) {
                                if ((bin_qualifier.empty() ||
                                     ancestor == bin_qualifier) &&
                                    functional_bin_matches(
                                        api, node, node_type, node_name, wanted,
                                        wanted_cross_key)) {
                                    found = true;
                                }
                                return;
                            }
                            if (ancestor.empty() && !bin_qualifier.empty() &&
                                node_name != bin_qualifier) {
                                return;
                            }
                            ucapi::Handle nested =
                                api.iterate(node, ucapi::kObjects);
                            if (nested == nullptr) return;
                            ucapi::Handle child;
                            while (!found &&
                                   (child = api.scan(nested)) != nullptr) {
                                walk_exists(
                                    child,
                                    ancestor.empty() ? node_name : ancestor);
                            }
                            api.release(nested);
                        };
                    ucapi::Handle kids =
                        api.iterate(persistent_variant, ucapi::kObjects);
                    if (kids != nullptr) {
                        ucapi::Handle kid;
                        while (!found && (kid = api.scan(kids)) != nullptr) {
                            walk_exists(kid, std::string());
                        }
                        api.release(kids);
                    }
                    api.release(persistent_variant);
                } else {
                    ucapi::Handle persistent_variant =
                        api.make_persistent(variant);
                    ucapi::Handle kids =
                        api.iterate(persistent_variant, ucapi::kObjects);
                    if (kids != nullptr) {
                        ucapi::Handle kid;
                        while ((kid = api.scan(kids)) != nullptr) {
                            if (safe_str(api.get_str(kid, ucapi::kName)) ==
                                item) {
                                found = true;
                                break;
                            }
                        }
                        api.release(kids);
                    }
                    api.release(persistent_variant);
                }
            }
            api.release(variants);
        }
        api.release(persistent_group);
    }
    api.release(groups);
    return found;
}

std::size_t UcapiBackend::exclude_functional(const std::string& scope,
                                             const std::string& covergroup,
                                             const std::string& target_kind,
                                             const std::string& item,
                                             const std::string& reason,
                                             bool excluded,
                                             bool* matched_out) {
    if (matched_out != nullptr) *matched_out = false;
    const UcapiLibrary& api = UcapiLibrary::instance();
    ucapi::Handle tb_metric = metric_handle(MetricKind::Functional);
    if (tb_metric == nullptr) return 0;

    std::size_t changed = 0;
    const bool strict = (exclusion_policy_ == "strict");

    ScopedHandle groups_guard(
        api, api.qualified_iterate(test_, tb_metric, ucapi::kDefinitions));
    if (groups_guard.handle == nullptr) return 0;

    ucapi::Handle group;
    while ((group = api.scan(groups_guard.handle)) != nullptr) {
        ScopedHandle persistent_group_guard(api, api.make_persistent(group));
        ScopedHandle variants_guard(
            api, api.qualified_iterate(persistent_group_guard.handle, tb_metric,
                                       ucapi::kDefinitions));
        ucapi::Handle variant;
        while (variants_guard.handle != nullptr &&
               (variant = api.scan(variants_guard.handle)) != nullptr) {
            const std::string full_name =
                safe_str(api.get_str(variant, ucapi::kFullName));
            const bool name_match =
                full_name == covergroup ||
                (!scope.empty() && full_name == scope + "::" + covergroup);
            if (!name_match) continue;

            ScopedHandle persistent_variant_guard(
                api, api.make_persistent(variant));
            if (target_kind == "covergroup") {
                if (matched_out != nullptr) *matched_out = true;
                changed += exclude_leaf_node(
                    api, persistent_variant_guard.handle, nullptr, test_,
                    reason, excluded, strict, /*obj_is_persistent=*/true);
                continue;
            }
            std::string bin_qualifier;
            std::string bin_item = item;
            if (target_kind == "bin") {
                const std::size_t separator = item.find('\x1f');
                if (separator != std::string::npos) {
                    bin_qualifier = item.substr(0, separator);
                    bin_item = item.substr(separator + 1);
                }
            }
            const std::string wanted = target_kind == "bin" ? bin_item : item;
            const std::string wanted_cross_key =
                target_kind == "bin" ? canonical_cross_bin_key(wanted)
                                     : std::string();
            auto visit = [&](ucapi::Handle region) {
                std::function<void(ucapi::Handle, const std::string&)> walk =
                    [&](ucapi::Handle node, const std::string& ancestor) {
                        const int node_type =
                            api.get(node, region, test_, ucapi::kType);
                        const std::string node_name =
                            safe_str(api.get_str(node, ucapi::kName));
                        const bool is_match =
                            target_kind == "bin"
                                ? (node_type != ucapi::kContainer &&
                                   (bin_qualifier.empty() ||
                                    ancestor == bin_qualifier) &&
                                   functional_bin_matches(
                                       api, node, node_type, node_name, wanted,
                                       wanted_cross_key))
                                : (node_name == wanted);
                        if (is_match) {
                            if (excluded && strict &&
                                api.get(node, region, test_, ucapi::kCovered) >
                                    0) {
                                throw Error(
                                    "EXCLUSION_APPLY_FAILED",
                                    "strict policy rejects covered "
                                    "functional target",
                                    {{"scope", scope},
                                     {"covergroup", covergroup},
                                     {"target_kind", target_kind},
                                     {"item", item},
                                     {"strict_covered_target", true}});
                            }
                            if (matched_out != nullptr) *matched_out = true;
                            if (target_kind != "bin" &&
                                node_type == ucapi::kContainer) {
                                changed += set_direct_exclusion(
                                    api, node, region, test_, reason, excluded,
                                    strict);
                            } else {
                                changed += exclude_leaf_node(
                                    api, node, region, test_, reason, excluded,
                                    strict, /*obj_is_persistent=*/false);
                            }
                            return;
                        }
                        if (target_kind != "bin") return;
                        if (node_type != ucapi::kContainer) {
                            return;
                        }
                        if (ancestor.empty() && !bin_qualifier.empty() &&
                            node_name != bin_qualifier) {
                            return;
                        }
                        ScopedHandle nested_guard(
                            api, api.iterate(node, ucapi::kObjects));
                        ucapi::Handle nested_child;
                        while (nested_guard.handle != nullptr &&
                               (nested_child = api.scan(nested_guard.handle)) !=
                                   nullptr) {
                            walk(nested_child,
                                 ancestor.empty() ? node_name : ancestor);
                        }
                    };
                ScopedHandle kids_guard(api,
                                        api.iterate(region, ucapi::kObjects));
                ucapi::Handle kid;
                while (kids_guard.handle != nullptr &&
                       (kid = api.scan(kids_guard.handle)) != nullptr) {
                    walk(kid, std::string());
                }
            };
            ScopedHandle instances_guard(
                api, api.iterate(persistent_variant_guard.handle,
                                 ucapi::kInstances));
            bool used_instance = false;
            if (instances_guard.handle != nullptr) {
                ucapi::Handle instance;
                while ((instance = api.scan(instances_guard.handle)) !=
                       nullptr) {
                    used_instance = true;
                    visit(instance);
                }
            }
            if (!used_instance) visit(persistent_variant_guard.handle);
        }
    }
    if (changed > 0) invalidate_functional_caches();
    return changed;
}

void UcapiBackend::save_exclusions(const std::string& path) const {
    const UcapiLibrary& api = UcapiLibrary::instance();
    api.clear_error();
    const int rc = api.save_exclude_file(test_, path.c_str(), "w");
    if (rc != 0) {
        throw Error("EXCLUSION_SAVE_FAILED", "failed to save exclusion file",
                    {{"path", path}, {"returncode", rc < 0 ? 0 : rc}});
    }
    if (exclusion_policy_ == "strict" && api.save_attempted_file != nullptr) {
        const std::string attempted = path + ".attempted.tmp";
        const int attempted_rc =
            api.save_attempted_file(test_, attempted.c_str(), "w");
        std::string text;
        if (attempted_rc == 0) {
            try {
                text = read_file(attempted);
            } catch (...) {
                text.clear();
            }
        }
        std::remove(attempted.c_str());
        const std::size_t marker = text.find("INSTANCE:");
        if (marker != std::string::npos &&
            text.find_first_not_of(" \t\r\n", marker) != std::string::npos) {
            std::remove(path.c_str());
            throw Error(
                "STRICT_ATTEMPTED_EXCLUSION",
                "strict exclusion attempted covered objects; refusing to "
                "write an EL that a default session could reapply",
                {{"path", path},
                 {"attempted_entries",
                  static_cast<long>(
                      std::count(text.begin(), text.end(), '\n'))}});
        }
    }
}

void UcapiBackend::load_exclusions(const std::string& path) {
    const UcapiLibrary& api = UcapiLibrary::instance();
    api.clear_error();
    const int rc = api.load_exclude_file(test_, path.c_str());
    if (rc != 0) {
        throw Error("EXCLUSION_LOAD_FAILED", "failed to load exclusion file",
                    {{"path", path}, {"returncode", rc < 0 ? 0 : rc}});
    }
    invalidate_all_caches();
}

void UcapiBackend::unload_exclusions() {
    invalidate_all_caches();
    const UcapiLibrary& api = UcapiLibrary::instance();
    // UCAPI applies report-time exclusion bits on the test handle; unloading
    // from the design handle alone silently does nothing.
    if (test_ != nullptr) api.unload_exclusion(test_);
    if (design_ != nullptr) api.unload_exclusion(design_);
}

UcapiBackend::CodeScan UcapiBackend::scan_code(
    const ScopeInfo& scope, const std::set<std::string>& metrics) const {
    const UcapiLibrary& api = UcapiLibrary::instance();
    CodeScan scan;
    if (scope.handle == nullptr) return scan;

    for (MetricKind kind : kCodeMetrics) {
        const char* mkey = metric_key(kind);
        if (metrics.find(mkey) == metrics.end()) continue;
        ucapi::Handle mh = metric_handle(kind);
        if (mh == nullptr) continue;
        ucapi::Handle region =
            api.get_qualified_handle(scope.handle, mh, ucapi::kIdentity);
        if (region == nullptr) continue;

        // O(1) region short-circuit: if every coverable object in this metric
        // region is already covered (or coverable == 0), there are no gaps and
        // no uncovered line/branch/condition groups.
        const long reg_cov = api.get(region, nullptr, test_, ucapi::kCovered);
        const long reg_able =
            api.get(region, nullptr, test_, ucapi::kCoverable);
        if (reg_able > reg_cov) {
            ucapi::Handle objects = api.iterate(region, ucapi::kObjects);
            if (objects != nullptr) {
                ucapi::Handle object;
                while ((object = api.scan(objects)) != nullptr) {
                    switch (kind) {
                        case MetricKind::Line:
                            collect_line_node(api, object, region, test_,
                                              scope.full_name, "", &scan, 0,
                                              "", -1, "");
                            break;
                        case MetricKind::Toggle:
                            collect_toggle_node(api, object, region, test_,
                                                scope.full_name, "", &scan, 0,
                                                "");
                            break;
                        case MetricKind::Branch:
                            collect_branch_node(api, object, region, test_,
                                                scope.full_name, "", &scan, 0,
                                                /*collect_groups=*/true,
                                                nullptr);
                            break;
                        case MetricKind::Condition:
                            collect_condition_node(api, object, region, test_,
                                                   scope.full_name, "", &scan,
                                                   0, /*emit_gaps=*/true);
                            break;
                        case MetricKind::Fsm:
                            collect_fsm_node(api, object, region, test_,
                                             scope.full_name, "", &scan, 0);
                            break;
                        default:
                            break;
                    }
                }
                api.release(objects);
            }
        }
        api.release(region);
    }

    // URG reports one toggle gap per signal/bit with a missing_edges array.
    if (metrics.find("toggle") != metrics.end()) {
        std::map<std::string, std::size_t> by_signal;
        std::vector<CodeGap> grouped;
        grouped.reserve(scan.gaps.size());
        for (auto& gap : scan.gaps) {
            if (gap.metric != "toggle") {
                grouped.push_back(std::move(gap));
                continue;
            }
            const std::string suffix = "." + gap.name;
            std::string signal = gap.full_name;
            if (signal.size() > suffix.size() &&
                signal.compare(signal.size() - suffix.size(), suffix.size(),
                               suffix) == 0) {
                signal.resize(signal.size() - suffix.size());
            }
            const std::size_t dot = signal.rfind('.');
            const std::string bit_leaf =
                dot == std::string::npos ? signal : signal.substr(dot + 1);
            auto it = by_signal.find(signal);
            if (it == by_signal.end()) {
                by_signal[signal] = grouped.size();
                gap.object_name = bit_leaf;
                gap.missing_edges.push_back(gap.name);
                grouped.push_back(std::move(gap));
            } else {
                auto& target = grouped[it->second];
                target.missing_edges.push_back(gap.name);
                target.coverable += gap.coverable;
                if (target.missing_edges.size() > 1) {
                    target.full_name = signal;
                    target.name = bit_leaf;
                }
            }
        }
        scan.gaps = std::move(grouped);
    }
    return scan;
}

nlohmann::json UcapiBackend::summary() const {
    nlohmann::json data = nlohmann::json::object();
    data["test_count"] = test_names_.size();
    data["top_scope_count"] = top_scopes_.size();
    return data;
}

std::vector<std::string> UcapiBackend::top_scopes() const {
    return top_scopes_;
}

const ScopeInfo* UcapiBackend::find_scope(const std::string& full_name) const {
    auto pos = scope_positions_.find(full_name);
    if (pos == scope_positions_.end()) return nullptr;
    return &scopes_[pos->second];
}

std::vector<const ScopeInfo*> UcapiBackend::children(
    const std::string& full_name) const {
    std::vector<const ScopeInfo*> out;
    auto it = scope_positions_.find(full_name);
    if (it == scope_positions_.end()) return out;
    const auto& kids = child_indices_[it->second];
    out.reserve(kids.size());
    for (std::size_t idx : kids) out.push_back(&scopes_[idx]);
    return out;
}

} // namespace xcov
