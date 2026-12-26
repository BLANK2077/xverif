// Reproducible UCAPI ABI probes for the xcov capability-parity work.
//
// This file deliberately does not read historical tmp probe results. Every
// conclusion must be reproduced from this source against the current VDB.
//
// Build: see README.md in this directory.
// Usage: probe_ucapi_abi <alliter|instance|functional|regions> <vdb> <output-prefix>

#include "coverage/ucapi_loader.h"

#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <vector>

using namespace xcov;

namespace {

using SetExcludeAllFn = int (*)(void*, void*, void*, int);
using GetExcludeAllFn = int (*)(void*, void*, void*);

constexpr int kExcludedAtReportTime = 64;

struct ScopeHandles {
    ucapi::Handle design = nullptr;
    ucapi::Handle test = nullptr;
    std::vector<ucapi::Handle> instances;
};

bool is_leaf_type(int type) {
    return type == ucapi::kBlock || type == ucapi::kSequence ||
           type == ucapi::kCrossObj || type == ucapi::kIntegerValue ||
           type == ucapi::kScalarValue || type == ucapi::kVectorValue ||
           type == ucapi::kValueSet;
}

ScopeHandles open_vdb(const UcapiLibrary& api, const char* vdb) {
    ScopeHandles out;
    out.design = api.load(ucapi::kDesignObj, nullptr, vdb);
    if (out.design == nullptr) {
        std::printf("load_failed loaded=%d path=%s err=%s\n",
                    api.loaded() ? 1 : 0, api.library_path().c_str(),
                    api.last_error().c_str());
        return out;
    }
    std::vector<std::string> names;
    ucapi::Handle names_it = api.iterate(out.design, ucapi::kAvailableTests);
    ucapi::Handle name_handle;
    while (names_it != nullptr && (name_handle = api.scan(names_it)) != nullptr) {
        const char* name = api.get_str(name_handle, ucapi::kName);
        if (name != nullptr && *name != '\0') names.push_back(name);
    }
    if (names_it != nullptr) api.release(names_it);
    if (names.empty()) return out;
    out.test = api.load(ucapi::kTestObj, out.design, names.front().c_str());
    for (std::size_t index = 1; index < names.size(); ++index) {
        ucapi::Handle merged = api.load_merge(ucapi::kTestObj, out.test,
                                              names[index].c_str());
        if (merged != nullptr) out.test = merged;
    }
    ucapi::Handle roots = api.iterate(out.design, ucapi::kInstances);
    ucapi::Handle root;
    while (roots != nullptr && (root = api.scan(roots)) != nullptr) {
        out.instances.push_back(api.make_persistent(root));
    }
    if (roots != nullptr) api.release(roots);
    for (std::size_t index = 0; index < out.instances.size(); ++index) {
        ucapi::Handle kids = api.iterate(out.instances[index], ucapi::kInstances);
        ucapi::Handle kid;
        while (kids != nullptr && (kid = api.scan(kids)) != nullptr) {
            out.instances.push_back(api.make_persistent(kid));
        }
        if (kids != nullptr) api.release(kids);
    }
    return out;
}

ucapi::Handle find_instance(const UcapiLibrary& api,
                            const ScopeHandles& handles,
                            const std::string& full_name) {
    for (ucapi::Handle instance : handles.instances) {
        const char* name = api.get_str(instance, ucapi::kFullName);
        if (name != nullptr && full_name == name) return instance;
    }
    return nullptr;
}

ucapi::Handle find_line_region(const UcapiLibrary& api,
                               const ScopeHandles& handles,
                               ucapi::Handle instance,
                               ucapi::Handle* metric_out) {
    ucapi::Handle metrics = api.iterate(handles.test, ucapi::kMetrics);
    ucapi::Handle metric;
    while (metrics != nullptr && (metric = api.scan(metrics)) != nullptr) {
        if (!api.is_line_metric(metric)) continue;
        ucapi::Handle persistent_metric = api.make_persistent(metric);
        ucapi::Handle region = api.get_qualified_handle(
            instance, persistent_metric, ucapi::kIdentity);
        if (region != nullptr) {
            if (metric_out != nullptr) *metric_out = persistent_metric;
            return region;
        }
        api.release(persistent_metric);
    }
    if (metrics != nullptr) api.release(metrics);
    return nullptr;
}

void collect_leaves(const UcapiLibrary& api, ucapi::Handle obj,
                    ucapi::Handle region, ucapi::Handle test,
                    std::vector<ucapi::Handle>* leaves, int depth = 0) {
    const int type = api.get(obj, region, test, ucapi::kType);
    if (is_leaf_type(type)) {
        leaves->push_back(api.make_persistent(obj));
        return;
    }
    if (type != ucapi::kContainer || depth > 8) return;
    ucapi::Handle kids = api.iterate(obj, ucapi::kObjects);
    ucapi::Handle kid;
    while (kids != nullptr && (kid = api.scan(kids)) != nullptr) {
        collect_leaves(api, kid, region, test, leaves, depth + 1);
    }
    if (kids != nullptr) api.release(kids);
}

int count_excluded(const UcapiLibrary& api,
                   const std::vector<ucapi::Handle>& leaves,
                   ucapi::Handle region, ucapi::Handle test) {
    int excluded = 0;
    for (ucapi::Handle leaf : leaves) {
        if (api.get(leaf, region, test, ucapi::kCovStatus) &
            kExcludedAtReportTime) {
            ++excluded;
        }
    }
    return excluded;
}

void probe_alliter(const UcapiLibrary& api, const ScopeHandles& handles,
                   const std::string& prefix) {
    void* library = dlopen(api.library_path().c_str(), RTLD_NOW);
    auto set_all = reinterpret_cast<SetExcludeAllFn>(
        dlsym(library, "covdb_set_exclude_all_iter"));
    auto get_all = reinterpret_cast<GetExcludeAllFn>(
        dlsym(library, "covdb_get_exclude_all_iter"));
    std::printf("symbols set=%p get=%p\n", (void*)set_all, (void*)get_all);
    ucapi::Handle scope = find_instance(
        api, handles, "top.u_core0.g_pipe.u_proc.u_reg_a");
    if (scope == nullptr) {
        std::printf("FAIL scope_missing\n");
        return;
    }
    ucapi::Handle metric = nullptr;
    ucapi::Handle region = find_line_region(api, handles, scope, &metric);
    if (region == nullptr) {
        std::printf("FAIL line_region_missing\n");
        return;
    }
    ucapi::Handle objects = api.iterate(region, ucapi::kObjects);
    if (objects == nullptr) {
        std::printf("FAIL line_objects_missing\n");
        return;
    }
    std::vector<ucapi::Handle> leaves;
    ucapi::Handle container = nullptr;
    ucapi::Handle object;
    while ((object = api.scan(objects)) != nullptr) {
        if (container == nullptr) container = api.make_persistent(object);
        collect_leaves(api, object, region, handles.test, &leaves);
    }
    api.release(objects);
    if (leaves.empty()) {
        std::printf("FAIL no_leaf\n");
        return;
    }
    ucapi::Handle leaf = leaves.front();
    auto state = [&](const char* label) {
        const int status = api.get(leaf, region, handles.test, ucapi::kCovStatus);
        const int flag = get_all != nullptr
                             ? get_all(region, handles.test, leaf)
                             : -1;
        std::printf("%s status=%d get_all=%d\n", label, status, flag);
    };
    state("before");
    const int value1 = set_all(region, handles.test, leaf, 1);
    state("set_value_1");
    const int value64 = set_all(region, handles.test, leaf, 64);
    state("set_value_64");
    const int again = set_all(region, handles.test, leaf, 64);
    state("set_value_64_again");
    const int unset = set_all(region, handles.test, leaf, 0);
    state("set_value_0");
    std::printf("rc value1=%d value64=%d again=%d value0=%d\n",
                value1, value64, again, unset);
    const std::string path = prefix + "-alliter.el";
    std::printf("save=%d path=%s\n",
                api.save_exclude_file(handles.test, path.c_str(), "w"),
                path.c_str());
    const int status = api.get(leaf, region, handles.test, ucapi::kCovStatus);
    api.set(leaf, region, handles.test, ucapi::kCovStatus,
            status & ~kExcludedAtReportTime);
    state("after_clear");
    if (container != nullptr) {
        const int before_container =
            get_all(region, handles.test, container);
        const int container_rc =
            set_all(region, handles.test, container, kExcludedAtReportTime);
        const int after_container =
            get_all(region, handles.test, container);
        std::printf("container set rc=%d get %d->%d\n", container_rc,
                    before_container, after_container);
        state("after_container_set");
    }
}

void probe_instance(const UcapiLibrary& api, const ScopeHandles& handles,
                    const std::string& prefix) {
    ucapi::Handle parent = find_instance(
        api, handles, "top.u_core0.g_pipe.u_proc");
    ucapi::Handle child = find_instance(
        api, handles, "top.u_core0.g_pipe.u_proc.u_reg_a");
    if (parent == nullptr || child == nullptr) {
        std::printf("FAIL instance_missing\n");
        return;
    }
    ucapi::Handle parent_region = nullptr;
    ucapi::Handle child_region = nullptr;
    parent_region = find_line_region(api, handles, parent, nullptr);
    child_region = find_line_region(api, handles, child, nullptr);
    if (parent_region == nullptr || child_region == nullptr) {
        std::printf("FAIL region_missing\n");
        return;
    }
    std::vector<ucapi::Handle> parent_leaves;
    std::vector<ucapi::Handle> child_leaves;
    ucapi::Handle objects = api.iterate(parent_region, ucapi::kObjects);
    ucapi::Handle object;
    while (objects != nullptr && (object = api.scan(objects)) != nullptr) {
        collect_leaves(api, object, parent_region, handles.test,
                       &parent_leaves);
    }
    if (objects != nullptr) api.release(objects);
    objects = api.iterate(child_region, ucapi::kObjects);
    while (objects != nullptr && (object = api.scan(objects)) != nullptr) {
        collect_leaves(api, object, child_region, handles.test, &child_leaves);
    }
    if (objects != nullptr) api.release(objects);
    std::printf("parent_leaves=%zu child_leaves=%zu\n",
                parent_leaves.size(), child_leaves.size());
    std::printf("before parent_ex=%d child_ex=%d\n",
                count_excluded(api, parent_leaves, parent_region, handles.test),
                count_excluded(api, child_leaves, child_region, handles.test));
    const int before =
        api.get(parent, nullptr, handles.test, ucapi::kCovStatus);
    const int set_rc = api.set(parent, nullptr, handles.test,
                               ucapi::kCovStatus,
                               before | kExcludedAtReportTime);
    std::printf("set_parent rc=%d parent_status=%d\n", set_rc,
                api.get(parent, nullptr, handles.test, ucapi::kCovStatus));
    std::printf("after parent_ex=%d child_ex=%d\n",
                count_excluded(api, parent_leaves, parent_region, handles.test),
                count_excluded(api, child_leaves, child_region, handles.test));
    int missed_coverable = 0;
    int compile_time_excluded = 0;
    for (ucapi::Handle leaf : parent_leaves) {
        const int st = api.get(leaf, parent_region, handles.test, ucapi::kCovStatus);
        const int able = api.get(leaf, parent_region, handles.test, ucapi::kCoverable);
        if ((st & kExcludedAtReportTime) == 0) {
            if ((st & ucapi::kStatusExcludedAtCompileTime) != 0) {
                ++compile_time_excluded;
            } else if (able > 0) {
                ++missed_coverable;
            }
        }
    }
    std::printf("parent_unexcluded compile_time=%d missed_coverable=%d\n",
                compile_time_excluded, missed_coverable);
    std::printf("el=%d\n",
                api.save_exclude_file(handles.test,
                                      (prefix + "-instance.el").c_str(), "w"));
    const int after =
        api.get(parent, nullptr, handles.test, ucapi::kCovStatus);
    std::printf("clear_parent rc=%d\n",
                api.set(parent, nullptr, handles.test, ucapi::kCovStatus,
                        after & ~kExcludedAtReportTime));
    std::printf("clear parent_ex=%d child_ex=%d\n",
                count_excluded(api, parent_leaves, parent_region, handles.test),
                count_excluded(api, child_leaves, child_region, handles.test));
}

void print_type(const UcapiLibrary& api, ucapi::Handle object,
                ucapi::Handle region, ucapi::Handle test, int depth) {
    const int type = api.get(object, region, test, ucapi::kType);
    const char* name = api.get_str(object, ucapi::kName);
    std::printf("%*stype=%d name=%s\n", depth * 2, "", type,
                name != nullptr ? name : "(null)");
    if (type != ucapi::kContainer && type != ucapi::kSourceDefinition) return;
    ucapi::Handle kids = api.iterate(object, ucapi::kObjects);
    ucapi::Handle kid;
    while (kids != nullptr && (kid = api.scan(kids)) != nullptr) {
        print_type(api, kid, region, test, depth + 1);
    }
    if (kids != nullptr) api.release(kids);
}

void probe_functional(const UcapiLibrary& api, const ScopeHandles& handles,
                      const std::string& prefix) {
    ucapi::Handle metrics = api.iterate(handles.test, ucapi::kMetrics);
    ucapi::Handle metric;
    int groups_seen = 0;
    while (metrics != nullptr && (metric = api.scan(metrics)) != nullptr) {
        if (!api.is_testbench_metric(metric)) continue;
        std::printf("testbench_metric=%s\n",
                    api.get_str(metric, ucapi::kName) ?: "(null)");
        ucapi::Handle groups =
            api.qualified_iterate(handles.test, metric, ucapi::kDefinitions);
        ucapi::Handle group;
        while (groups != nullptr && (group = api.scan(groups)) != nullptr) {
            ++groups_seen;
            group = api.make_persistent(group);
            const char* group_name = api.get_str(group, ucapi::kFullName);
            std::printf("group[%d]=%s type=%d\n", groups_seen,
                        group_name != nullptr ? group_name : "(null)",
                        api.get(group, nullptr, handles.test, ucapi::kType));
            ucapi::Handle variants = api.qualified_iterate(
                group, metric, ucapi::kDefinitions);
            ucapi::Handle variant;
            while (variants != nullptr && (variant = api.scan(variants)) != nullptr) {
                variant = api.make_persistent(variant);
                std::printf("  variant type=%d name=%s\n",
                            api.get(variant, nullptr, handles.test, ucapi::kType),
                            api.get_str(variant, ucapi::kFullName) ?: "(null)");
                print_type(api, variant, nullptr, handles.test, 2);
                ucapi::Handle fobjs = api.iterate(variant, ucapi::kObjects);
                ucapi::Handle fobj;
                while (fobjs != nullptr && (fobj = api.scan(fobjs)) != nullptr) {
                    const std::string fname =
                        api.get_str(fobj, ucapi::kName) ?: "";
                    if (fname != "cp_data" && fname != "cr_result") continue;
                    const int before = api.get(fobj, variant, handles.test,
                                               ucapi::kCovStatus);
                    const int rc = api.set(fobj, variant, handles.test,
                                           ucapi::kCovStatus,
                                           before | kExcludedAtReportTime);
                    ucapi::Handle persistent_fobj = api.make_persistent(fobj);
                    api.set_annotation(persistent_fobj, "cov_comment",
                                       "probe_functional_reason");
                    api.set_durable(variant, handles.test, persistent_fobj, 1);
                    api.release(persistent_fobj);
                    const int after = api.get(fobj, variant, handles.test,
                                              ucapi::kCovStatus);
                    std::printf("  set functional %s rc=%d status %d->%d\n",
                                fname.c_str(), rc, before, after);
                }
                if (fobjs != nullptr) api.release(fobjs);
                const std::string functional_el = prefix + "-functional.el";
                std::printf("  functional_el=%d path=%s\n",
                            api.save_exclude_file(
                                handles.test, functional_el.c_str(), "w"),
                            functional_el.c_str());
                api.release(variant);
            }
            if (variants != nullptr) api.release(variants);
            api.release(group);
            if (groups_seen >= 3) break;
        }
        if (groups != nullptr) api.release(groups);
        break;
    }
    if (metrics != nullptr) api.release(metrics);
    std::printf("groups_seen=%d\n", groups_seen);
}

void probe_regions(const UcapiLibrary& api, const ScopeHandles& handles) {
    api.reset_error_count();
    ucapi::Handle metrics = api.iterate(handles.test, ucapi::kMetrics);
    std::vector<std::pair<std::string, ucapi::Handle>> metric_list;
    ucapi::Handle m;
    while (metrics != nullptr && (m = api.scan(metrics)) != nullptr) {
        if (api.is_testbench_metric(m) || api.is_path_metric(m)) continue;
        const char* name = api.get_str(m, ucapi::kName);
        if (name != nullptr) {
            metric_list.emplace_back(name, api.make_persistent(m));
        }
    }
    if (metrics != nullptr) api.release(metrics);
    for (const auto& entry : metric_list) {
        long total_cov = 0;
        long total_able = 0;
        int non_empty_scopes = 0;
        for (ucapi::Handle inst : handles.instances) {
            ucapi::Handle reg =
                api.get_qualified_handle(inst, entry.second, ucapi::kIdentity);
            if (reg == nullptr) continue;
            const long cov = api.get(reg, nullptr, handles.test, ucapi::kCovered);
            const long able =
                api.get(reg, nullptr, handles.test, ucapi::kCoverable);
            api.release(reg);
            if (cov > 0) total_cov += cov;
            if (able > 0) {
                total_able += able;
                ++non_empty_scopes;
            }
        }
        std::printf("region_metric=%s scopes=%d self_sum=%ld/%ld\n",
                    entry.first.c_str(), non_empty_scopes, total_cov,
                    total_able);
        api.release(entry.second);
    }
    std::printf("ucapi_error_count=%llu\n",
                static_cast<unsigned long long>(api.error_count()));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr,
                     "usage: %s <alliter|instance|functional|regions> <vdb> "
                     "<output-prefix>\n",
                     argv[0]);
        return 2;
    }
    UcapiLibrary& api = const_cast<UcapiLibrary&>(UcapiLibrary::instance());
    ScopeHandles handles = open_vdb(api, argv[2]);
    if (handles.design == nullptr || handles.test == nullptr) {
        std::printf("FAIL open\n");
        return 1;
    }
    std::printf("test=%s\n", api.get_str(handles.test, ucapi::kName) ?: "?");
    try {
        if (std::strcmp(argv[1], "alliter") == 0) {
            probe_alliter(api, handles, argv[3]);
        } else if (std::strcmp(argv[1], "instance") == 0) {
            probe_instance(api, handles, argv[3]);
        } else if (std::strcmp(argv[1], "functional") == 0) {
            probe_functional(api, handles, argv[3]);
        } else if (std::strcmp(argv[1], "regions") == 0) {
            probe_regions(api, handles);
        } else {
            std::printf("FAIL unknown_mode\n");
            return 2;
        }
    } catch (const std::exception& error) {
        std::printf("FAIL exception=%s\n", error.what());
        return 1;
    }
    return 0;
}
