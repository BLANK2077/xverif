// UCAPI traversal-capability probe for xcov necessity audit.
// Builds against the real $VCS_HOME/linux64/include/covdb_user.h + libucapi.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "covdb_user.h"

namespace {

struct TestCtx {
    covdbHandle design = nullptr;
    covdbHandle test = nullptr;
    std::vector<std::string> tests;
};

std::string s(char* p) { return p ? std::string(p) : std::string(); }
std::string name(covdbHandle h) { return s(covdb_get_str(h, covdbName)); }
std::string full(covdbHandle h) { return s(covdb_get_str(h, covdbFullName)); }
std::string file(covdbHandle h) { return s(covdb_get_str(h, covdbFileName)); }

const char* objtype_name(int t) {
    switch (t) {
        case covdbNullHandle: return "Null";
        case covdbInternal: return "Internal";
        case covdbDesign: return "Design";
        case covdbIterator: return "Iterator";
        case covdbContainer: return "Container";
        case covdbMetric: return "Metric";
        case covdbSourceInstance: return "SourceInstance";
        case covdbSourceDefinition: return "SourceDefinition";
        case covdbBlock: return "Block";
        case covdbIntegerValue: return "IntegerValue";
        case covdbScalarValue: return "ScalarValue";
        case covdbVectorValue: return "VectorValue";
        case covdbIntervalValue: return "IntervalValue";
        case covdbBDDValue: return "BDDValue";
        case covdbCross: return "Cross";
        case covdbSequence: return "Sequence";
        case covdbAnnotation: return "Annotation";
        case covdbTest: return "Test";
        case covdbTestName: return "TestName";
        case covdbTable: return "Table";
        case covdbValueSet: return "ValueSet";
        default: return "?";
    }
}

const char* exobj_name(int t) {
    switch (t) {
        case CovDbElementObject: return "Element";
        case LineStatementObject: return "LineStatement";
        case LineBasicBlockObject: return "LineBasicBlock";
        case TglNodeObject: return "TglNode";
        case TglVectorObject: return "TglVector";
        case FsmTransitionObject: return "FsmTransition";
        case CondCovContainerImplObject: return "CondContainerImpl";
        case ExprMonitoredObject: return "ExprMonitored";
        case ExprNotMonitoredObject: return "ExprNotMonitored";
        case CoverGroupCovDefObject: return "CoverGroupCovDef";
        case CoverGroupCovInstObject: return "CoverGroupCovInst";
        case CoverPointCovDefObject: return "CoverPointCovDef";
        case CoverPointCovInstObject: return "CoverPointCovInst";
        case CrossPointCovDefObject: return "CrossPointCovDef";
        case CrossPointCovInstObject: return "CrossPointCovInst";
        case UcapiUserBinObject: return "UserBin";
        case UcapiAutoBinObject: return "AutoBin";
        case UcapiCrossBinObject: return "CrossBin";
        case UcapiBinExclObject: return "BinExcl";
        case AssertCovInstObject: return "AssertCovInst";
        default: return "?";
    }
}

int otype(covdbHandle h) {
    if (!h) return -1;
    return static_cast<int>(covdb_get_object_type(h));
}

bool load_all(const char* vdb, TestCtx* ctx, bool strict) {
    ctx->design = covdb_load(covdbDesign, nullptr, vdb);
    if (!ctx->design) {
        std::fprintf(stderr, "load design failed: %s\n", vdb);
        return false;
    }
    if (strict) {
        covdb_qualified_configure(ctx->design, covdbExcludeMode, "strict");
    }
    covdbHandle names = covdb_iterate(ctx->design, covdbAvailableTests);
    if (!names) {
        std::fprintf(stderr, "no available tests\n");
        return false;
    }
    covdbHandle tn;
    while ((tn = covdb_scan(names)) != nullptr) {
        ctx->tests.push_back(name(tn));
    }
    covdb_release_handle(names);
    if (ctx->tests.empty()) return false;
    ctx->test = covdb_load(covdbTest, ctx->design, ctx->tests.front().c_str());
    for (std::size_t i = 1; i < ctx->tests.size(); ++i) {
        ctx->test = covdb_loadmerge(covdbTest, ctx->test, ctx->tests[i].c_str());
    }
    if (!ctx->test) {
        std::fprintf(stderr, "load test failed\n");
        return false;
    }
    return true;
}

struct GroupInfo {
    std::string full_name;
    covdbHandle grp = nullptr;
    covdbHandle variant = nullptr;
    int grp_objtype = -1;
    int var_objtype = -1;
    int var_type = -1;
    std::vector<covdbHandle> instances;
    std::vector<covdbHandle> regions;  // instances when present else variant
    std::string scope;
};

std::vector<GroupInfo> collect_groups(covdbHandle test, covdbHandle tb_metric) {
    std::vector<GroupInfo> out;
    covdbHandle groups = covdb_qualified_iterate(test, tb_metric, covdbDefinitions);
    if (!groups) return out;
    covdbHandle grp;
    while ((grp = covdb_scan(groups)) != nullptr) {
        covdbHandle pgrp = covdb_make_persistent_handle(grp);
        covdbHandle variants =
            covdb_qualified_iterate(pgrp, tb_metric, covdbDefinitions);
        if (variants) {
            covdbHandle var;
            while ((var = covdb_scan(variants)) != nullptr) {
                covdbHandle pvar = covdb_make_persistent_handle(var);
                GroupInfo gi;
                gi.grp = pgrp;
                gi.variant = pvar;
                gi.full_name = full(pvar);
                gi.grp_objtype = otype(pgrp);
                gi.var_objtype = otype(pvar);
                gi.var_type = covdb_get(pvar, nullptr, nullptr, covdbType);
                const std::size_t colon = gi.full_name.find("::");
                gi.scope = colon == std::string::npos
                               ? std::string()
                               : gi.full_name.substr(0, colon);
                covdbHandle insts = covdb_iterate(pvar, covdbInstances);
                if (insts) {
                    covdbHandle inst;
                    while ((inst = covdb_scan(insts)) != nullptr) {
                        gi.instances.push_back(covdb_make_persistent_handle(inst));
                    }
                    covdb_release_handle(insts);
                }
                gi.regions = gi.instances;
                if (gi.regions.empty()) gi.regions.push_back(pvar);
                out.push_back(std::move(gi));
            }
            covdb_release_handle(variants);
        }
    }
    covdb_release_handle(groups);
    return out;
}

struct CpRow {
    std::string name;
    int get_type = -1;
    int obj_type = -1;
    std::string is_cross;
    long covered = 0;
    long coverable = 0;
    long weight = 0;
    long deep_covered = 0;
    long deep_coverable = 0;
    int bins = 0;
    long bins_coverable = 0;
};

bool is_leafish(int t) {
    return t == covdbBlock || t == covdbSequence || t == covdbCross ||
           t == covdbIntegerValue || t == covdbScalarValue ||
           t == covdbVectorValue || t == covdbValueSet;
}

void walk_bins(covdbHandle obj, covdbHandle region, covdbHandle test, int depth,
               int* bins, long* bins_coverable) {
    int t = covdb_get(obj, region, nullptr, covdbType);
    if (is_leafish(t)) {
        ++*bins;
        *bins_coverable += covdb_get(obj, region, test, covdbCoverable);
        return;
    }
    if (t != covdbContainer) return;
    covdbHandle kids = covdb_iterate(obj, covdbObjects);
    covdbHandle kid;
    while (kids && (kid = covdb_scan(kids)) != nullptr) {
        walk_bins(kid, region, test, depth + 1, bins, bins_coverable);
    }
    if (kids) covdb_release_handle(kids);
}

void dumpfunc(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    std::printf("TESTS %zu:", ctx.tests.size());
    for (auto& t : ctx.tests) std::printf(" %s", t.c_str());
    std::printf("\n");
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        std::printf("TBMETRIC %s\n", name(met).c_str());
        auto groups = collect_groups(ctx.test, met);
        std::printf("GROUP_COUNT %zu\n", groups.size());
        for (auto& g : groups) {
            std::printf("GROUP %s obj=%s/%d var_type=%s/%d insts=%zu\n",
                        g.full_name.c_str(), exobj_name(g.grp_objtype),
                        g.grp_objtype, objtype_name(g.var_type), g.var_type,
                        g.instances.size());
            int rindex = 0;
            for (covdbHandle region : g.regions) {
                int inst_obj = otype(region);
                long total_cov = 0;
                long total_able = 0;
                int score_items = 0;
                double score_sum = 0.0;
                std::printf("  REGION[%d] %s obj=%s/%d type=%s\n", rindex,
                            full(region).c_str(), exobj_name(inst_obj),
                            inst_obj,
                            objtype_name(covdb_get(region, nullptr, nullptr,
                                                   covdbType)));
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                std::set<std::string> seen_names;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    CpRow row;
                    row.name = name(cp);
                    row.get_type = covdb_get(cp, region, ctx.test, covdbType);
                    row.obj_type = otype(cp);
                    row.is_cross = s(covdb_get_annotation(cp, IS_CROSS));
                    row.covered = covdb_get(cp, region, ctx.test, covdbCovered);
                    row.coverable =
                        covdb_get(cp, region, ctx.test, covdbCoverable);
                    row.weight = covdb_get(cp, region, ctx.test, covdbWeight);
                    row.deep_covered = -1;
                    row.deep_coverable = -1;
                    int bins = 0;
                    long bins_coverable = 0;
                    walk_bins(cp, region, ctx.test, 0, &bins, &bins_coverable);
                    row.bins = bins;
                    row.bins_coverable = bins_coverable;
                    std::printf(
                        "    CP name=%s get_type=%d obj=%s(%d) isCross=%s "
                        "cov=%ld/%ld deep=%ld/%ld w=%ld bins=%d/%ld\n",
                        row.name.c_str(), row.get_type,
                        exobj_name(row.obj_type), row.obj_type,
                        row.is_cross.c_str(),
                        row.covered, row.coverable, row.deep_covered,
                        row.deep_coverable, row.weight, row.bins,
                        row.bins_coverable);
                    if (row.get_type == covdbContainer && row.weight > 0) {
                        total_cov += row.covered;
                        total_able += row.coverable;
                        if (row.coverable > 0) {
                            score_sum +=
                                100.0 * static_cast<double>(row.covered) /
                                static_cast<double>(row.coverable);
                            ++score_items;
                        }
                    }
                    if (!seen_names.insert(row.name).second) {
                        std::printf("    DUP_CP_NAME %s in %s\n",
                                    row.name.c_str(), full(region).c_str());
                    }
                }
                if (cps) covdb_release_handle(cps);
                std::printf("  REGION[%d] TOTAL %ld/%ld score_items=%d pct=%.4f\n",
                            rindex, total_cov, total_able, score_items,
                            score_items ? score_sum / score_items : 0.0);
                ++rindex;
            }
        }
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

void dumpinst(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        auto groups = collect_groups(ctx.test, met);
        for (auto& g : groups) {
            for (covdbHandle inst : g.instances) {
                std::printf("INSTANCE %s type=%s/%d obj=%s scope=%s\n",
                            full(inst).c_str(),
                            objtype_name(covdb_get(inst, nullptr, nullptr,
                                                   covdbType)),
                            covdb_get(inst, nullptr, nullptr, covdbType),
                            exobj_name(otype(inst)),
                            s(covdb_get_str(inst, covdbScopeName)).c_str());
            }
        }
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

// Per coverpoint/cross, dump annotations used for identity.
void dumpids(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        auto groups = collect_groups(ctx.test, met);
        for (auto& g : groups) {
            for (covdbHandle region : g.regions) {
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    std::printf(
                        "CP region=%s name=%s obj=%s id=%d low=%d high=%d "
                        "index=%d isCross=%s stable=%s\n",
                        full(region).c_str(), name(cp).c_str(),
                        exobj_name(otype(cp)),
                        covdb_get_integer_annotation(cp, "id"),
                        covdb_get_integer_annotation(cp, "low_id"),
                        covdb_get_integer_annotation(cp, "high_id"),
                        covdb_get_integer_annotation(cp, "index"),
                        s(covdb_get_annotation(cp, IS_CROSS)).c_str(),
                        s(covdb_get_annotation(cp, "stable_name")).c_str());
                    // Walk bins two levels (containers -> leaf bins).
                    covdbHandle conts = covdb_iterate(cp, covdbObjects);
                    covdbHandle cont;
                    while (conts && (cont = covdb_scan(conts)) != nullptr) {
                        std::printf(
                            "  BIN container=%s obj=%s id=%d low=%d high=%d "
                            "index=%d\n",
                            name(cont).c_str(), exobj_name(otype(cont)),
                            covdb_get_integer_annotation(cont, "id"),
                            covdb_get_integer_annotation(cont, "low_id"),
                            covdb_get_integer_annotation(cont, "high_id"),
                            covdb_get_integer_annotation(cont, "index"));
                        covdbHandle bins =
                            covdb_iterate(cont, covdbObjects);
                        covdbHandle bin;
                        while (bins && (bin = covdb_scan(bins)) != nullptr) {
                            int ids[8] = {0};
                            int n = 0;
                            int low = covdb_get_integer_annotation(
                                bin, "low_id");
                            int high = covdb_get_integer_annotation(
                                bin, "high_id");
                            if (low != -1) ids[n++] = low;
                            if (high != -1) ids[n++] = high;
                            covdbHandle via_ids = nullptr;
                            if (n > 0) {
                                via_ids = covdb_get_handle_from_ids(
                                    region, cp, ids, n);
                            }
                            std::printf(
                                "    LEAF name=%s type=%s obj=%s id=%d "
                                "low=%d high=%d via_ids=%s same=%d\n",
                                name(bin).c_str(),
                                objtype_name(covdb_get(bin, region, nullptr,
                                                      covdbType)),
                                exobj_name(otype(bin)),
                                covdb_get_integer_annotation(bin, "id"),
                                low, high,
                                via_ids ? "hit" : "NULL",
                                via_ids == bin ? 1 : 0);
                            if (via_ids) covdb_release_handle(via_ids);
                            // Also try the documented annotation key "id".
                            int id = covdb_get_integer_annotation(bin, "id");
                            if (id != -1) {
                                int one[1] = {id};
                                covdbHandle h2 = covdb_get_handle_from_ids(
                                    region, cp, one, 1);
                                std::printf(
                                    "      VIA_ID id=%d -> %s same=%d\n", id,
                                    h2 ? "hit" : "NULL", h2 == bin ? 1 : 0);
                                if (h2) covdb_release_handle(h2);
                            }
                        }
                        if (bins) covdb_release_handle(bins);
                    }
                    if (conts) covdb_release_handle(conts);
                }
                if (cps) covdb_release_handle(cps);
            }
        }
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

void walk_counts(covdbHandle obj, covdbHandle region, covdbHandle test,
                 int* leaves, int* covered, int* excluded, int* attempted) {
    int t = covdb_get(obj, region, nullptr, covdbType);
    if (is_leafish(t)) {
        ++*leaves;
        long c = covdb_get(obj, region, test, covdbCovered);
        if (c > 0) ++*covered;
        int st = covdb_get(obj, region, test, covdbCovStatus);
        if (st > 0) {
            if (st & covdbStatusExcludedAtReportTime) ++*excluded;
            if (st & covdbStatusAttempted) ++*attempted;
        }
        return;
    }
    if (t != covdbContainer) return;
    covdbHandle kids = covdb_iterate(obj, covdbObjects);
    covdbHandle kid;
    while (kids && (kid = covdb_scan(kids)) != nullptr) {
        walk_counts(kid, region, test, leaves, covered, excluded, attempted);
    }
    if (kids) covdb_release_handle(kids);
}

void dumpmetric(const char* tag, covdbHandle obj, covdbHandle region,
                covdbHandle test) {
    int leaves = 0, covered = 0, excluded = 0, attempted = 0;
    walk_counts(obj, region, test, &leaves, &covered, &excluded, &attempted);
    std::printf("%s leaves=%d covered=%d excluded=%d attempted=%d\n", tag,
                leaves, covered, excluded, attempted);
}

// Instance-container exclusion semantics + coverpoint/cross extent change.
void containers(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    // Pick the first code metric instance with leaves.
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (isAssertMetric(met) || isTestbenchMetric(met) || isPathMetric(met))
            continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        covdbHandle tops = covdb_iterate(ctx.design, covdbInstances);
        covdbHandle top;
        while (tops && (top = covdb_scan(tops)) != nullptr) {
            covdbHandle ptop = covdb_make_persistent_handle(top);
            std::string topname = full(ptop);
            covdbHandle region = covdb_get_qualified_handle(
                ptop, pmet, covdbIdentity);
            if (!region) continue;
            int before_leaves = 0, before_covered = 0, before_excluded = 0,
                before_attempted = 0;
            walk_counts(region, region, ctx.test, &before_leaves,
                        &before_covered, &before_excluded, &before_attempted);
            std::printf("CONTAINER scope=%s metric=%s leaves=%d covered=%d\n",
                        topname.c_str(), name(met).c_str(), before_leaves,
                        before_covered);
            std::printf("  get_exclude_all_iter=%d exclude_all_prop=%d\n",
                        covdb_get_exclude_all_iter(region, ctx.test, region),
                        covdb_get(region, region, ctx.test, covdbExcludeAll));
            int st = covdb_get(region, nullptr, ctx.test, covdbCovStatus);
            std::printf("  instance_status=%d set_rc=%d\n", st,
                        covdb_set(region, nullptr, ctx.test, covdbCovStatus,
                                  st | covdbStatusExcludedAtReportTime));
            covdbHandle kids = covdb_iterate(region, covdbObjects);
            covdbHandle kid;
            int after_leaves = 0, after_covered = 0, after_excluded = 0,
                after_attempted = 0;
            while (kids && (kid = covdb_scan(kids)) != nullptr) {
                walk_counts(kid, region, ctx.test, &after_leaves, &after_covered,
                            &after_excluded, &after_attempted);
            }
            if (kids) covdb_release_handle(kids);
            std::printf("  after_instance_set leaves=%d covered=%d excluded=%d attempted=%d\n",
                        after_leaves, after_covered, after_excluded,
                        after_attempted);
            // include the direct root objects again (walk_counts on region
            // counts direct objects only; children instances are not covered)
            covdbHandle objects = covdb_iterate(region, covdbObjects);
            covdbHandle obj;
            int root_leaves = 0, root_excluded = 0, root_attempted = 0;
            int root_covered = 0;
            while (objects && (obj = covdb_scan(objects)) != nullptr) {
                walk_counts(obj, region, ctx.test, &root_leaves, &root_covered,
                            &root_excluded, &root_attempted);
            }
            if (objects) covdb_release_handle(objects);
            std::printf("  root_objects leaves=%d covered=%d excluded=%d attempted=%d\n",
                        root_leaves, root_covered, root_excluded, root_attempted);
            // Try set_exclude_all_iter (native container "excluded by all").
            int all_rc = covdb_set_exclude_all_iter(region, ctx.test, region, 1);
            int all_get = covdb_get_exclude_all_iter(region, ctx.test, region);
            std::printf("  set_exclude_all_iter rc=%d get=%d\n", all_rc, all_get);
            covdbHandle objects2 = covdb_iterate(region, covdbObjects);
            int l2 = 0, c2 = 0, e2 = 0, a2 = 0;
            while (objects2 && (obj = covdb_scan(objects2)) != nullptr) {
                walk_counts(obj, region, ctx.test, &l2, &c2, &e2, &a2);
            }
            if (objects2) covdb_release_handle(objects2);
            std::printf("  after_exclude_all leaves=%d covered=%d excluded=%d attempted=%d\n",
                        l2, c2, e2, a2);
            // reset for a clean database state
            covdb_set(region, nullptr, ctx.test, covdbCovStatus, st);
            covdb_set_exclude_all_iter(region, ctx.test, region, 0);
            covdb_release_handle(ptop);
            break;
        }
        if (tops) covdb_release_handle(tops);
        covdb_release_handle(pmet);
        break;
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

// strict attempted-exclusion semantics.
void strict(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, true)) {
        std::fprintf(stderr, "strict load failed\n");
        return;
    }
    // Find a covered code leaf and a container with covered leaves.
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    covdbHandle covered_leaf = nullptr;
    covdbHandle covered_region = nullptr;
    covdbHandle covered_metric = nullptr;
    int covered_line = -1;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (isAssertMetric(met) || isTestbenchMetric(met) || isPathMetric(met))
            continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        covdbHandle tops = covdb_iterate(ctx.design, covdbInstances);
        covdbHandle top;
        while (tops && (top = covdb_scan(tops)) != nullptr) {
            covdbHandle ptop = covdb_make_persistent_handle(top);
            covdbHandle region = covdb_get_qualified_handle(
                ptop, pmet, covdbIdentity);
            if (region) {
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    if (covdb_get(cp, region, ctx.test, covdbType) ==
                            covdbContainer &&
                        covdb_get(cp, region, ctx.test, covdbCovered) > 0) {
                        covered_leaf = covdb_make_persistent_handle(cp);
                        covered_region = covdb_make_persistent_handle(region);
                        covered_metric = pmet;
                        covered_line =
                            covdb_get(cp, region, nullptr, covdbLineNo);
                        break;
                    }
                }
                if (cps) covdb_release_handle(cps);
                if (covered_leaf) break;
                covdb_release_handle(region);
            }
            covdb_release_handle(ptop);
        }
        if (tops) covdb_release_handle(tops);
        if (!covered_leaf) covdb_release_handle(pmet);
        if (covered_leaf) break;
    }
    if (covered_leaf) {
        int st = covdb_get(covered_leaf, covered_region, ctx.test, covdbCovStatus);
        int covered =
            covdb_get(covered_leaf, covered_region, ctx.test, covdbCovered);
        std::printf("STRICT leaf metric=%s line=%d status=%d covered=%d\n",
                    name(covered_metric).c_str(), covered_line, st, covered);
        int rc = covdb_set(covered_leaf, covered_region, ctx.test,
                           covdbCovStatus,
                           st | covdbStatusExcludedAtReportTime);
        int st2 = covdb_get(covered_leaf, covered_region, ctx.test,
                            covdbCovStatus);
        std::printf("STRICT set_rc=%d status_after=%d attempted_bit=%d "
                    "excluded_bit=%d\n",
                    rc, st2, (st2 & covdbStatusAttempted) ? 1 : 0,
                    (st2 & covdbStatusExcludedAtReportTime) ? 1 : 0);
        // Try a whole container (instance region) too.
        int rst = covdb_get(covered_region, nullptr, ctx.test, covdbCovStatus);
        int rrc = covdb_set(covered_region, nullptr, ctx.test, covdbCovStatus,
                            rst | covdbStatusExcludedAtReportTime);
        std::printf("STRICT instance_set rc=%d\n", rrc);
        const char* attempted_path = "ucapi-probe-attempted.el";
        int arc = covdb_save_attempted_file(ctx.test, attempted_path, "w");
        std::printf("STRICT save_attempted rc=%d\n", arc);
    } else {
        std::printf("STRICT no covered leaf found\n");
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

void elread(const char* path) {
    covdbHandle ex = covdb_get_exclusions(path);
    if (!ex) {
        std::printf("GET_EXCLUSIONS NULL\n");
        return;
    }
    std::printf("GET_EXCLUSIONS ok\n");
    covdbHandle obj;
    int n = 0;
    while ((obj = covdb_scan(ex)) != nullptr) {
        ++n;
        std::printf(
            "ELOBJ[%d] type=%s/%d obj=%s name=%s full=%s scope=%s file=%s "
            "line=%d excl=%d metric=%d annotation=%s\n",
            n, objtype_name(covdb_get(obj, nullptr, nullptr, covdbType)),
            covdb_get(obj, nullptr, nullptr, covdbType),
            exobj_name(otype(obj)), name(obj).c_str(), full(obj).c_str(),
            s(covdb_get_str(obj, covdbScopeName)).c_str(),
            file(obj).c_str(), covdb_get(obj, nullptr, nullptr, covdbLineNo),
            covdb_get(obj, nullptr, nullptr, covdbExcl),
            covdb_get_integer_annotation(obj, "metricType"),
            s(covdb_get_annotation(obj, COV_COMMENT)).c_str());
        if (n > 40) {
            std::printf("ELOBJ ... truncated\n");
            break;
        }
    }
    std::printf("ELOBJ_COUNT(<=40) %d\n", n);
    covdb_release_handle(ex);
}


// ---- functional exclusion effect on UCAPI-reported metrics -----------------
void funcexcl(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    bool done = false;
    while (!done && metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        for (auto& g : groups) {
            if (g.full_name != "top::traffic_cg") continue;
            for (covdbHandle region : g.regions) {
                std::printf("REGION %s\n", full(region).c_str());
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    long c0 = covdb_get(cp, region, ctx.test, covdbCovered);
                    long a0 = covdb_get(cp, region, ctx.test, covdbCoverable);
                    int st0 = covdb_get(cp, region, ctx.test, covdbCovStatus);
                    int ex0 = covdb_get(cp, region, ctx.test, covdbExcl);
                    std::printf(
                        "BEFORE cp=%s type=%s cov=%ld/%ld status=%d excl=%d\n",
                        name(cp).c_str(), exobj_name(otype(cp)), c0, a0, st0,
                        ex0);
                    if (name(cp) == "cp_a_data") {
                        int rc = covdb_set(cp, region, ctx.test, covdbCovStatus,
                                           st0 |
                                               covdbStatusExcludedAtReportTime);
                        long c1 = covdb_get(cp, region, ctx.test, covdbCovered);
                        long a1 =
                            covdb_get(cp, region, ctx.test, covdbCoverable);
                        int st1 =
                            covdb_get(cp, region, ctx.test, covdbCovStatus);
                        std::printf(
                            "AFTER_SET rc=%d cp=%s cov=%ld/%ld status=%d "
                            "excluded_bit=%d\n",
                            rc, name(cp).c_str(), c1, a1, st1,
                            (st1 & covdbStatusExcludedAtReportTime) ? 1 : 0);
                        covdb_synchronize_cov_status(ctx.test, 0);
                        long c2 = covdb_get(cp, region, ctx.test, covdbCovered);
                        long a2 =
                            covdb_get(cp, region, ctx.test, covdbCoverable);
                        std::printf(
                            "AFTER_SYNC cp=%s cov=%ld/%ld\n",
                            name(cp).c_str(), c2, a2);
                        // Exclude one named bin inside the coverpoint.
                        covdbHandle conts = covdb_iterate(cp, covdbObjects);
                        covdbHandle cont;
                        while (conts &&
                               (cont = covdb_scan(conts)) != nullptr) {
                            covdbHandle bins =
                                covdb_iterate(cont, covdbObjects);
                            covdbHandle bin;
                            while (bins && (bin = covdb_scan(bins)) != nullptr) {
                                int bst = covdb_get(bin, region, ctx.test,
                                                    covdbCovStatus);
                                long bc = covdb_get(bin, region, ctx.test,
                                                    covdbCovered);
                                long ba = covdb_get(bin, region, ctx.test,
                                                    covdbCoverable);
                                std::printf(
                                    "  BIN %s cov=%ld/%ld status=%d\n",
                                    name(bin).c_str(), bc, ba, bst);
                                if (bc == 0) {
                                    int brc = covdb_set(
                                        bin, region, ctx.test, covdbCovStatus,
                                        bst | covdbStatusExcludedAtReportTime);
                                    std::printf("  BIN_SET rc=%d\n", brc);
                                }
                            }
                            if (bins) covdb_release_handle(bins);
                        }
                        if (conts) covdb_release_handle(conts);
                        long c3 = covdb_get(cp, region, ctx.test, covdbCovered);
                        long a3 =
                            covdb_get(cp, region, ctx.test, covdbCoverable);
                        std::printf("AFTER_BINS cp=%s cov=%ld/%ld\n",
                                    name(cp).c_str(), c3, a3);
                        covdb_synchronize_cov_status(ctx.test, 0);
                        long c4 = covdb_get(cp, region, ctx.test, covdbCovered);
                        long a4 =
                            covdb_get(cp, region, ctx.test, covdbCoverable);
                        std::printf("AFTER_BINS_SYNC cp=%s cov=%ld/%ld\n",
                                    name(cp).c_str(), c4, a4);
                        done = true;
                    }
                }
                if (cps) covdb_release_handle(cps);
                if (done) break;
            }
            if (done) break;
        }
        if (!done) covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

// ---- instance/container status propagation ---------------------------------
void collect_paths(covdbHandle obj, covdbHandle region, covdbHandle test,
                   const std::string& prefix,
                   std::map<std::string, int>* out) {
    int t = covdb_get(obj, region, nullptr, covdbType);
    const std::string nm = name(obj);
    const std::string path = prefix.empty() ? nm : prefix + "." + nm;
    if (is_leafish(t)) {
        (*out)[path] = covdb_get(obj, region, test, covdbCovStatus);
        return;
    }
    if (t != covdbContainer) return;
    covdbHandle kids = covdb_iterate(obj, covdbObjects);
    covdbHandle kid;
    while (kids && (kid = covdb_scan(kids)) != nullptr) {
        collect_paths(kid, region, test, path, out);
    }
    if (kids) covdb_release_handle(kids);
}

void containerprop(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (isAssertMetric(met) || isTestbenchMetric(met) || isPathMetric(met))
            continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        covdbHandle tops = covdb_iterate(ctx.design, covdbInstances);
        covdbHandle top;
        while (tops && (top = covdb_scan(tops)) != nullptr) {
            covdbHandle ptop = covdb_make_persistent_handle(top);
            covdbHandle region = covdb_get_qualified_handle(
                ptop, pmet, covdbIdentity);
            if (!region) {
                covdb_release_handle(ptop);
                continue;
            }
            std::map<std::string, int> before;
            covdbHandle objs = covdb_iterate(region, covdbObjects);
            covdbHandle o;
            while (objs && (o = covdb_scan(objs)) != nullptr) {
                collect_paths(o, region, ctx.test, "", &before);
            }
            if (objs) covdb_release_handle(objs);
            std::printf("PROP scope=%s metric=%s leaves=%zu\n",
                        full(ptop).c_str(), name(met).c_str(), before.size());
            int already = 0;
            for (auto& kv : before) {
                if (kv.second & covdbStatusExcludedAtReportTime) ++already;
            }
            std::printf("  before_excluded=%d\n", already);
            int st = covdb_get(region, nullptr, ctx.test, covdbCovStatus);
            int rc = covdb_set(region, nullptr, ctx.test, covdbCovStatus,
                               st | covdbStatusExcludedAtReportTime);
            std::map<std::string, int> after;
            objs = covdb_iterate(region, covdbObjects);
            while (objs && (o = covdb_scan(objs)) != nullptr) {
                collect_paths(o, region, ctx.test, "", &after);
            }
            if (objs) covdb_release_handle(objs);
            int changed = 0;
            int newly = 0;
            int missing = 0;
            for (auto& kv : after) {
                auto it = before.find(kv.first);
                if (it == before.end()) {
                    ++missing;
                    continue;
                }
                if (it->second != kv.second) ++changed;
                if ((kv.second & covdbStatusExcludedAtReportTime) &&
                    !(it->second & covdbStatusExcludedAtReportTime)) {
                    ++newly;
                } else if (!(kv.second & covdbStatusExcludedAtReportTime)) {
                    std::printf("  NOINHERIT path=%s before=%d after=%d\n",
                                kv.first.c_str(), it->second, kv.second);
                }
            }
            std::printf(
                "  instance_set rc=%d after_leaves=%zu changed=%d newly=%d "
                "missing=%d\n",
                rc, after.size(), changed, newly, missing);
            // Restore and verify restore.
            covdb_set(region, nullptr, ctx.test, covdbCovStatus, st);
            std::map<std::string, int> restored;
            objs = covdb_iterate(region, covdbObjects);
            while (objs && (o = covdb_scan(objs)) != nullptr) {
                collect_paths(o, region, ctx.test, "", &restored);
            }
            if (objs) covdb_release_handle(objs);
            int back = 0;
            for (auto& kv : restored) {
                if (kv.second & covdbStatusExcludedAtReportTime) ++back;
            }
            std::printf("  after_restore_excluded=%d\n", back);
            covdb_release_handle(region);
            covdb_release_handle(ptop);
            if (!before.empty()) break;
        }
        if (tops) covdb_release_handle(tops);
        covdb_release_handle(pmet);
        if (met) break;
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

void strictload(const char* vdb, const char* el) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, true)) return;
    int lrc = covdb_load_exclude_file(ctx.test, el);
    std::printf("STRICT_LOAD rc=%d\n", lrc);
    const char* ap = "ucapi-probe-attempted-loaded.el";
    int arc = covdb_save_attempted_file(ctx.test, ap, "w");
    std::printf("SAVE_ATTEMPTED rc=%d\n", arc);
    const char* sp = "ucapi-probe-strict-save.el";
    int src = covdb_save_exclude_file(ctx.test, sp, "w");
    std::printf("SAVE_EXCLUDE rc=%d\n", src);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

void defaultload(const char* vdb, const char* el) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    int lrc = covdb_load_exclude_file(ctx.test, el);
    std::printf("DEFAULT_LOAD rc=%d\n", lrc);
    const char* ap = "ucapi-probe-attempted-default.el";
    int arc = covdb_save_attempted_file(ctx.test, ap, "w");
    std::printf("SAVE_ATTEMPTED rc=%d\n", arc);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

// ---- save/load an EL and read it back without a VDB ------------------------
void saveel(const char* vdb, const char* el) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    bool did_cp = false;
    bool did_instance = false;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (isTestbenchMetric(met) && !did_cp) {
            covdbHandle pmet = covdb_make_persistent_handle(met);
            auto groups = collect_groups(ctx.test, pmet);
            for (auto& g : groups) {
                if (g.full_name != "top::traffic_cg") continue;
                for (covdbHandle region : g.regions) {
                    covdbHandle cps = covdb_iterate(region, covdbObjects);
                    covdbHandle cp;
                    while (cps && (cp = covdb_scan(cps)) != nullptr) {
                        if (name(cp) != "cp_a_data") continue;
                        int st = covdb_get(cp, region, ctx.test,
                                           covdbCovStatus);
                        covdb_set_annotation(cp, COV_COMMENT,
                                             "probe-reason");
                        covdb_set_durable(region, ctx.test, cp, 1);
                        int rc = covdb_set(cp, region, ctx.test,
                                           covdbCovStatus,
                                           st |
                                               covdbStatusExcludedAtReportTime);
                        std::printf("SAVEEL cp rc=%d\n", rc);
                        did_cp = true;
                    }
                    if (cps) covdb_release_handle(cps);
                }
            }
            covdb_release_handle(pmet);
        }
        if (isLineMetric(met) && !did_instance) {
            covdbHandle pmet = covdb_make_persistent_handle(met);
            covdbHandle tops = covdb_iterate(ctx.design, covdbInstances);
            covdbHandle top;
            while (tops && (top = covdb_scan(tops)) != nullptr) {
                covdbHandle ptop = covdb_make_persistent_handle(top);
                int st = covdb_get(ptop, nullptr, ctx.test, covdbCovStatus);
                int rc = covdb_set(ptop, nullptr, ctx.test, covdbCovStatus,
                                   st | covdbStatusExcludedAtReportTime);
                std::printf("SAVEEL instance rc=%d name=%s\n", rc,
                            full(ptop).c_str());
                did_instance = true;
                covdb_release_handle(ptop);
                break;
            }
            if (tops) covdb_release_handle(tops);
            covdb_release_handle(pmet);
        }
    }
    if (metrics) covdb_release_handle(metrics);
    int rc = covdb_save_exclude_file(ctx.test, el, "w");
    std::printf("SAVEEL rc=%d\n", rc);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}


// Dump integer annotations on code leaves + cross-bin components.
void annot(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        std::printf("METRIC %s\n", name(met).c_str());
        if (isAssertMetric(met) || isTestbenchMetric(met) || isPathMetric(met))
            continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        covdbHandle tops = covdb_iterate(ctx.design, covdbInstances);
        covdbHandle top;
        while (tops && (top = covdb_scan(tops)) != nullptr) {
            covdbHandle ptop = covdb_make_persistent_handle(top);
            covdbHandle region = covdb_get_qualified_handle(
                ptop, pmet, covdbIdentity);
            if (region) {
                int printed = 0;
                std::function<void(covdbHandle, const std::string&)> walk =
                    [&](covdbHandle obj, const std::string& path) {
                    int t = covdb_get(obj, region, nullptr, covdbType);
                    const std::string nm = name(obj);
                    const std::string p =
                        path.empty() ? nm : path + "." + nm;
                    if (is_leafish(t)) {
                        if (printed < 8) {
                            ++printed;
                            std::printf(
                                " LEAF %s type=%s obj=%s line=%d file=%s "
                                "id=%d\n",
                                p.c_str(), objtype_name(t),
                                exobj_name(otype(obj)),
                                covdb_get(obj, region, nullptr, covdbLineNo),
                                file(obj).c_str(),
                                covdb_get_integer_annotation(obj, "id"));
                        }
                        return;
                    }
                    if (t != covdbContainer) return;
                    covdbHandle kids = covdb_iterate(obj, covdbObjects);
                    covdbHandle kid;
                    while (kids && (kid = covdb_scan(kids)) != nullptr) {
                        walk(kid, p);
                    }
                    if (kids) covdb_release_handle(kids);
                };
                covdbHandle objs = covdb_iterate(region, covdbObjects);
                covdbHandle o;
                while (objs && (o = covdb_scan(objs)) != nullptr) walk(o, "");
                if (objs) covdb_release_handle(objs);
                covdb_release_handle(region);
            }
            covdb_release_handle(ptop);
            if (region) break;
        }
        if (tops) covdb_release_handle(tops);
        covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
    // Cross bin details.
    metrics = covdb_iterate(ctx.test, covdbMetrics);
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        int printed = 0;
        for (auto& g : groups) {
            for (covdbHandle region : g.regions) {
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    if (s(covdb_get_annotation(cp, IS_CROSS)) != "1") continue;
                    std::printf("CROSS %s::%s\n", g.full_name.c_str(),
                                name(cp).c_str());
                    covdbHandle conts = covdb_iterate(cp, covdbObjects);
                    covdbHandle cont;
                    while (conts && (cont = covdb_scan(conts)) != nullptr) {
                        covdbHandle bins = covdb_iterate(cont, covdbObjects);
                        covdbHandle bin;
                        int shown = 0;
                        while (bins && (bin = covdb_scan(bins)) != nullptr &&
                               shown < 6) {
                            ++shown;
                            std::printf(
                                "  BIN %s type=%s obj=%s id=%d low=%d high=%d "
                                "idx=%d\n",
                                name(bin).c_str(),
                                objtype_name(covdb_get(bin, region, nullptr,
                                                      covdbType)),
                                exobj_name(otype(bin)),
                                covdb_get_integer_annotation(bin, "id"),
                                covdb_get_integer_annotation(bin, "low_id"),
                                covdb_get_integer_annotation(bin, "high_id"),
                                covdb_get_integer_annotation(bin, "index"));
                            covdbHandle comps =
                                covdb_iterate(bin, covdbComponents);
                            covdbHandle comp;
                            while (comps &&
                                   (comp = covdb_scan(comps)) != nullptr) {
                                std::printf(
                                    "    COMP %s type=%s obj=%s id=%d low=%d "
                                    "high=%d idx=%d\n",
                                    name(comp).c_str(),
                                    objtype_name(covdb_get(comp, region,
                                                           nullptr, covdbType)),
                                    exobj_name(otype(comp)),
                                    covdb_get_integer_annotation(comp, "id"),
                                    covdb_get_integer_annotation(comp, "low_id"),
                                    covdb_get_integer_annotation(comp,
                                                                 "high_id"),
                                    covdb_get_integer_annotation(comp,
                                                                 "index"));
                            }
                            if (comps) covdb_release_handle(comps);
                        }
                        if (bins) covdb_release_handle(bins);
                    }
                    if (conts) covdb_release_handle(conts);
                }
                if (cps) covdb_release_handle(cps);
                if (++printed > 2) break;
            }
            if (printed > 2) break;
        }
        covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}


void binmap(const char* vdb, const char* wanted) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        for (auto& g : groups) {
            if (g.full_name.find(wanted) == std::string::npos) continue;
            std::printf("GROUP %s insts=%zu\n", g.full_name.c_str(),
                        g.instances.size());
            for (covdbHandle region : g.regions) {
                std::printf(" REGION %s\n", full(region).c_str());
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    std::printf("  CP %s isCross=%s\n", name(cp).c_str(),
                                s(covdb_get_annotation(cp, IS_CROSS)).c_str());
                    covdbHandle conts = covdb_iterate(cp, covdbObjects);
                    covdbHandle cont;
                    while (conts && (cont = covdb_scan(conts)) != nullptr) {
                        std::printf("   CT %s\n", name(cont).c_str());
                        covdbHandle bins = covdb_iterate(cont, covdbObjects);
                        covdbHandle bin;
                        while (bins && (bin = covdb_scan(bins)) != nullptr) {
                            std::printf(
                                "    B %s type=%s obj=%s cov=%ld/%ld id=%d\n",
                                name(bin).c_str(),
                                objtype_name(covdb_get(bin, region, nullptr,
                                                      covdbType)),
                                exobj_name(otype(bin)),
                                covdb_get(bin, region, ctx.test, covdbCovered),
                                covdb_get(bin, region, ctx.test,
                                          covdbCoverable),
                                covdb_get_integer_annotation(bin, "id"));
                            covdbHandle comps =
                                covdb_iterate(bin, covdbComponents);
                            covdbHandle comp;
                            while (comps &&
                                   (comp = covdb_scan(comps)) != nullptr) {
                                std::printf(
                                    "      C %s valname=%s type=%s low=%d "
                                    "high=%d\n",
                                    name(comp).c_str(),
                                    s(covdb_get_str(comp, covdbValueName))
                                        .c_str(),
                                    objtype_name(covdb_get(comp, region,
                                                           nullptr,
                                                           covdbType)),
                                    covdb_get_integer_annotation(comp,
                                                                 "low_id"),
                                    covdb_get_integer_annotation(comp,
                                                                 "high_id"));
                            }
                            if (comps) covdb_release_handle(comps);
                        }
                        if (bins) covdb_release_handle(bins);
                    }
                    if (conts) covdb_release_handle(conts);
                }
                if (cps) covdb_release_handle(cps);
                break;
            }
            break;
        }
        covdb_release_handle(pmet);
        break;
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}


void crossexcl(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        for (auto& g : groups) {
            if (g.full_name != "top::traffic_cg") continue;
            for (covdbHandle region : g.regions) {
                std::printf("REGION %s\n", full(region).c_str());
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    if (name(cp) != "cross_a") continue;
                    long c0 = covdb_get(cp, region, ctx.test, covdbCovered);
                    long a0 = covdb_get(cp, region, ctx.test, covdbCoverable);
                    long w0 = covdb_get(cp, region, ctx.test, covdbWeight);
                    int st0 = covdb_get(cp, region, ctx.test, covdbCovStatus);
                    std::printf("CROSS before cov=%ld/%ld w=%ld status=%d\n",
                                c0, a0, w0, st0);
                    int rc = covdb_set(cp, region, ctx.test, covdbCovStatus,
                                       st0 | covdbStatusExcludedAtReportTime);
                    long c1 = covdb_get(cp, region, ctx.test, covdbCovered);
                    long a1 = covdb_get(cp, region, ctx.test, covdbCoverable);
                    long w1 = covdb_get(cp, region, ctx.test, covdbWeight);
                    int st1 = covdb_get(cp, region, ctx.test, covdbCovStatus);
                    std::printf("CROSS after rc=%d cov=%ld/%ld w=%ld status=%d\n",
                                rc, c1, a1, w1, st1);
                    int nb = 0, excl = 0, attempted = 0;
                    covdbHandle conts = covdb_iterate(cp, covdbObjects);
                    covdbHandle cont;
                    while (conts && (cont = covdb_scan(conts)) != nullptr) {
                        covdbHandle bins = covdb_iterate(cont, covdbObjects);
                        covdbHandle bin;
                        while (bins && (bin = covdb_scan(bins)) != nullptr) {
                            ++nb;
                            int bst = covdb_get(bin, region, ctx.test,
                                                covdbCovStatus);
                            if (bst & covdbStatusExcludedAtReportTime) ++excl;
                            if (bst & covdbStatusAttempted) ++attempted;
                            if (nb <= 4) {
                                std::printf(
                                    "  BIN %s cov=%ld/%ld st=%d type=%s "
                                    "obj=%s\n",
                                    name(bin).c_str(),
                                    covdb_get(bin, region, ctx.test,
                                              covdbCovered),
                                    covdb_get(bin, region, ctx.test,
                                              covdbCoverable), bst,
                                    objtype_name(covdb_get(bin, region, nullptr,
                                                          covdbType)),
                                    exobj_name(otype(bin)));
                            }
                        }
                        if (bins) covdb_release_handle(bins);
                    }
                    if (conts) covdb_release_handle(conts);
                    std::printf("CROSS bins=%d excluded=%d attempted=%d\n", nb,
                                excl, attempted);
                    return;
                }
                if (cps) covdb_release_handle(cps);
            }
        }
    }
    if (metrics) covdb_release_handle(metrics);
}


void varobj(const char* vdb, const char* wanted) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        for (auto& g : groups) {
            if (g.full_name.find(wanted) == std::string::npos) continue;
            std::printf("GROUP %s insts=%zu\n", g.full_name.c_str(),
                        g.instances.size());
            covdbHandle kids = covdb_iterate(g.variant, covdbObjects);
            covdbHandle kid;
            while (kids && (kid = covdb_scan(kids)) != nullptr) {
                std::printf("  VAROBJ name=%s type=%s obj=%s(%d) isCross=%s "
                            "cov=%ld/%ld w=%ld\n",
                            name(kid).c_str(),
                            objtype_name(covdb_get(kid, g.variant, ctx.test,
                                                  covdbType)),
                            exobj_name(otype(kid)), otype(kid),
                            s(covdb_get_annotation(kid, IS_CROSS)).c_str(),
                            covdb_get(kid, g.variant, ctx.test, covdbCovered),
                            covdb_get(kid, g.variant, ctx.test,
                                      covdbCoverable),
                            covdb_get(kid, g.variant, ctx.test, covdbWeight));
            }
            if (kids) covdb_release_handle(kids);
        }
        covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}


double ms_since(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(
               std::chrono::steady_clock::now() - t0)
        .count();
}

void timing(const char* vdb) {
    TestCtx ctx;
    auto t_all = std::chrono::steady_clock::now();
    if (!load_all(vdb, &ctx, false)) return;
    std::printf("load_ms=%.1f tests=%zu\n", ms_since(t_all), ctx.tests.size());
    // global definitions / instances
    {
        auto t0 = std::chrono::steady_clock::now();
        covdbHandle it = covdb_iterate(ctx.design, covdbDefinitions);
        int n = 0, inst = 0;
        covdbHandle o;
        while (it && (o = covdb_scan(it)) != nullptr) {
            ++n;
            int ty = covdb_get(o, nullptr, nullptr, covdbType);
            if (ty == covdbSourceInstance) ++inst;
        }
        if (it) covdb_release_handle(it);
        std::printf("design_definitions count=%d instances=%d ms=%.1f\n", n,
                    inst, ms_since(t0));
    }
    {
        auto t0 = std::chrono::steady_clock::now();
        covdbHandle it = covdb_iterate(ctx.design, covdbInstances);
        int n = 0;
        covdbHandle o;
        while (it && (o = covdb_scan(it)) != nullptr) ++n;
        if (it) covdb_release_handle(it);
        std::printf("design_top_instances count=%d ms=%.1f\n", n,
                    ms_since(t0));
    }
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        auto t0 = std::chrono::steady_clock::now();
        covdbHandle pmet = covdb_make_persistent_handle(met);
        covdbHandle groups = covdb_qualified_iterate(ctx.test, pmet,
                                                     covdbDefinitions);
        int gcount = 0, vcount = 0, icount = 0, cpcount = 0, bincount = 0;
        covdbHandle g;
        while (groups && (g = covdb_scan(groups)) != nullptr) {
            ++gcount;
            covdbHandle pg = covdb_make_persistent_handle(g);
            covdbHandle vars = covdb_qualified_iterate(pg, pmet,
                                                       covdbDefinitions);
            covdbHandle v;
            while (vars && (v = covdb_scan(vars)) != nullptr) {
                ++vcount;
                covdbHandle pv = covdb_make_persistent_handle(v);
                covdbHandle insts = covdb_iterate(pv, covdbInstances);
                covdbHandle inst;
                bool any = false;
                while (insts && (inst = covdb_scan(insts)) != nullptr) {
                    any = true;
                    ++icount;
                }
                if (insts) covdb_release_handle(insts);
                covdbHandle regions[2] = {pv, nullptr};
                int nregions = any ? 0 : 1;
                covdbHandle insts2 = any ? nullptr : nullptr;
                (void)insts2;
                if (any) {
                    // count objects from instance regions too
                    covdbHandle ii = covdb_iterate(pv, covdbInstances);
                    covdbHandle ih;
                    while (ii && (ih = covdb_scan(ii)) != nullptr) {
                        covdbHandle cps =
                            covdb_iterate(ih, covdbObjects);
                        covdbHandle cp;
                        while (cps && (cp = covdb_scan(cps)) != nullptr) {
                            ++cpcount;
                            int nb = 0;
                            long bc = 0;
                            walk_bins(cp, ih, ctx.test, 0, &nb, &bc);
                            bincount += nb;
                        }
                        if (cps) covdb_release_handle(cps);
                    }
                    if (ii) covdb_release_handle(ii);
                }
                for (int r = 0; r < nregions; ++r) {
                    covdbHandle cps = covdb_iterate(regions[r], covdbObjects);
                    covdbHandle cp;
                    while (cps && (cp = covdb_scan(cps)) != nullptr) {
                        ++cpcount;
                        int nb = 0;
                        long bc = 0;
                        walk_bins(cp, regions[r], ctx.test, 0, &nb, &bc);
                        bincount += nb;
                    }
                    if (cps) covdb_release_handle(cps);
                }
                covdb_release_handle(pv);
            }
            if (vars) covdb_release_handle(vars);
            covdb_release_handle(pg);
        }
        if (groups) covdb_release_handle(groups);
        covdb_release_handle(pmet);
        std::printf(
            "functional groups=%d variants=%d instances=%d cps=%d bins=%d "
            "ms=%.1f\n",
            gcount, vcount, icount, cpcount, bincount, ms_since(t0));
        break;
    }
    if (metrics) covdb_release_handle(metrics);
    std::printf("total_ms=%.1f\n", ms_since(t_all));
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}


struct WalkAgg { int leaves=0; int covered=0; long covered_sum=0; long coverable_sum=0; int excluded=0; };
void agg_walk(covdbHandle obj, covdbHandle region, covdbHandle test, WalkAgg* a) {
    int t = covdb_get(obj, region, nullptr, covdbType);
    if (is_leafish(t)) {
        ++a->leaves;
        long c = covdb_get(obj, region, test, covdbCovered);
        long n = covdb_get(obj, region, test, covdbCoverable);
        a->covered_sum += c;
        a->coverable_sum += n;
        if (c > 0) ++a->covered;
        int st = covdb_get(obj, region, test, covdbCovStatus);
        if (st & covdbStatusExcludedAtReportTime) ++a->excluded;
        return;
    }
    if (t != covdbContainer) return;
    covdbHandle kids = covdb_iterate(obj, covdbObjects);
    covdbHandle kid;
    while (kids && (kid = covdb_scan(kids)) != nullptr) agg_walk(kid, region, test, a);
    if (kids) covdb_release_handle(kids);
}

void deep_compare(covdbHandle inst, covdbHandle pmet, covdbHandle test,
                  int* checked, int* mismatch) {
    covdbHandle region = covdb_get_qualified_handle(inst, pmet, covdbIdentity);
    if (!region) return;
    WalkAgg a;
    covdbHandle objs = covdb_iterate(region, covdbObjects);
    covdbHandle o;
    while (objs && (o = covdb_scan(objs)) != nullptr)
        agg_walk(o, region, test, &a);
    if (objs) covdb_release_handle(objs);
    int dc = covdb_get(region, region, test, covdbDeepCovered);
    int da = covdb_get(region, region, test, covdbDeepCoverable);
    ++*checked;
    if (dc != a.covered_sum || da != a.coverable_sum) {
        ++*mismatch;
        std::printf("DEEP_MISMATCH scope=%s deep=%d/%d walk=%ld/%ld\\n",
                    full(inst).c_str(), dc, da, a.covered_sum,
                    a.coverable_sum);
    }
    covdbHandle kids = covdb_iterate(inst, covdbInstances);
    covdbHandle kid;
    while (kids && (kid = covdb_scan(kids)) != nullptr)
        deep_compare(kid, pmet, test, checked, mismatch);
    if (kids) covdb_release_handle(kids);
    covdb_release_handle(region);
}

void deep(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (isAssertMetric(met) || isTestbenchMetric(met) || isPathMetric(met))
            continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        covdbHandle tops = covdb_iterate(ctx.design, covdbInstances);
        covdbHandle top;
        int checked = 0, mismatch = 0;
        while (tops && (top = covdb_scan(tops)) != nullptr)
            deep_compare(top, pmet, ctx.test, &checked, &mismatch);
        if (tops) covdb_release_handle(tops);
        std::printf("DEEP metric=%s checked=%d mismatch=%d\\n",
                    name(met).c_str(), checked, mismatch);
        covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
}

void unload(const char* vdb, const char* el) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    int lrc = covdb_load_exclude_file(ctx.test, el);
    std::printf("LOAD rc=%d\n", lrc);
    covdbHandle top = covdb_scan(covdb_iterate(ctx.design, covdbInstances));
    covdbHandle kid = covdb_scan(covdb_iterate(top, covdbInstances));
    auto count_excluded = [&](const char* tag) {
        covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
        covdbHandle met;
        int total = 0;
        while (metrics && (met = covdb_scan(metrics)) != nullptr) {
            if (isAssertMetric(met) || isTestbenchMetric(met) || isPathMetric(met))
                continue;
            covdbHandle pmet = covdb_make_persistent_handle(met);
            covdbHandle region = covdb_get_qualified_handle(kid, pmet, covdbIdentity);
            if (region) {
                WalkAgg a;
                covdbHandle objs = covdb_iterate(region, covdbObjects);
                covdbHandle o;
                while (objs && (o = covdb_scan(objs)) != nullptr) agg_walk(o, region, ctx.test, &a);
                if (objs) covdb_release_handle(objs);
                total += a.excluded;
                covdb_release_handle(region);
            }
            covdb_release_handle(pmet);
        }
        if (metrics) covdb_release_handle(metrics);
        std::printf("%s excluded_code_leaves=%d\n", tag, total);
    };
    std::printf("child=%s\n", full(kid).c_str());
    count_excluded("after_load");
    covdb_unload_exclusion(ctx.design);
    count_excluded("after_unload_design");
    covdb_unload_exclusion(ctx.test);
    count_excluded("after_unload_test");
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}

void restore(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isLineMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        covdbHandle top = covdb_scan(covdb_iterate(ctx.design, covdbInstances));
        covdbHandle region = covdb_get_qualified_handle(top, pmet, covdbIdentity);
        if (region) {
            WalkAgg a;
            covdbHandle objs = covdb_iterate(region, covdbObjects);
            covdbHandle o;
            while (objs && (o = covdb_scan(objs)) != nullptr) agg_walk(o, region, ctx.test, &a);
            if (objs) covdb_release_handle(objs);
            int st = covdb_get(top, nullptr, ctx.test, covdbCovStatus);
            std::printf("RESTORE before leaves=%d excluded=%d status=%d\n",
                        a.leaves, a.excluded, st);
            covdb_set(top, nullptr, ctx.test, covdbCovStatus,
                      st | covdbStatusExcludedAtReportTime);
            WalkAgg b;
            objs = covdb_iterate(region, covdbObjects);
            while (objs && (o = covdb_scan(objs)) != nullptr) agg_walk(o, region, ctx.test, &b);
            if (objs) covdb_release_handle(objs);
            std::printf("RESTORE after_set leaves=%d excluded=%d\n", b.leaves,
                        b.excluded);
            // clear the instance bit
            covdb_set(top, nullptr, ctx.test, covdbCovStatus, st);
            WalkAgg c;
            objs = covdb_iterate(region, covdbObjects);
            while (objs && (o = covdb_scan(objs)) != nullptr) agg_walk(o, region, ctx.test, &c);
            if (objs) covdb_release_handle(objs);
            std::printf("RESTORE after_clear_instance leaves=%d excluded=%d\n",
                        c.leaves, c.excluded);
            covdb_release_handle(region);
        }
        covdb_release_handle(pmet);
        break;
    }
    if (metrics) covdb_release_handle(metrics);
}


void funcagg(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        for (auto& g : groups) {
            long gc = covdb_get(g.grp, nullptr, ctx.test, covdbCovered);
            long ga = covdb_get(g.grp, nullptr, ctx.test, covdbCoverable);
            long vc = covdb_get(g.variant, nullptr, ctx.test, covdbCovered);
            long va = covdb_get(g.variant, nullptr, ctx.test, covdbCoverable);
            long vr = covdb_get(g.variant, g.variant, ctx.test, covdbDeepCovered);
            long vra =
                covdb_get(g.variant, g.variant, ctx.test, covdbDeepCoverable);
            long sc = 0, sa = 0;
            for (covdbHandle region : g.regions) {
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    if (covdb_get(cp, region, ctx.test, covdbType) !=
                        covdbContainer)
                        continue;
                    if (covdb_get(cp, region, ctx.test, covdbWeight) <= 0)
                        continue;
                    sc += covdb_get(cp, region, ctx.test, covdbCovered);
                    sa += covdb_get(cp, region, ctx.test, covdbCoverable);
                }
                if (cps) covdb_release_handle(cps);
            }
            std::printf(
                "AGG %s insts=%zu group=%ld/%ld variant=%ld/%ld "
                "variant_deep=%ld/%ld regionsum=%ld/%ld\n",
                g.full_name.c_str(), g.instances.size(), gc, ga, vc, va, vr,
                vra, sc, sa);
        }
        covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}


void quals(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        covdbHandle groups = covdb_qualified_iterate(ctx.test, pmet, covdbDefinitions);
        covdbHandle g = covdb_scan(groups);
        std::printf("group=%s\n", full(g).c_str());
        covdbHandle pg = covdb_make_persistent_handle(g);
        for (int which = 0; which < 2; ++which) {
            covdbHandle qual = which == 0 ? pmet : ctx.test;
            covdbHandle vars = covdb_qualified_iterate(pg, qual, covdbDefinitions);
            int n = 0;
            covdbHandle v;
            while (vars && (v = covdb_scan(vars)) != nullptr) {
                ++n;
                if (n <= 2) std::printf("  qual=%s var=%s\n",
                                        which == 0 ? "metric" : "test",
                                        full(v).c_str());
            }
            if (vars) covdb_release_handle(vars);
            std::printf("qual=%s count=%d\n", which == 0 ? "metric" : "test", n);
        }
        covdb_release_handle(pg);
        if (groups) covdb_release_handle(groups);
        covdb_release_handle(pmet);
        break;
    }
    if (metrics) covdb_release_handle(metrics);
}


void idverify(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        for (auto& g : groups) {
            for (covdbHandle region : g.regions) {
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    if (name(cp) != "cp_sig") continue;
                    covdbHandle conts = covdb_iterate(cp, covdbObjects);
                    covdbHandle cont;
                    while (conts && (cont = covdb_scan(conts)) != nullptr) {
                        covdbHandle bins = covdb_iterate(cont, covdbObjects);
                        covdbHandle bin;
                        while (bins && (bin = covdb_scan(bins)) != nullptr) {
                            int id = covdb_get_integer_annotation(bin, "id");
                            int low = covdb_get_integer_annotation(bin,
                                                                   "low_id");
                            if (id < 0) continue;
                            int ids[1] = {id};
                            covdbHandle via = covdb_get_handle_from_ids(
                                region, cp, ids, 1);
                            long bc = covdb_get(bin, region, ctx.test,
                                                covdbCovered);
                            long ba = covdb_get(bin, region, ctx.test,
                                                covdbCoverable);
                            std::printf(
                                "IDVERIFY cp=%s bin=%s id=%d low=%d via=%s "
                                "name=%s type=%s cov=%ld/%ld\n",
                                name(cp).c_str(), name(bin).c_str(), id, low,
                                via ? "hit" : "NULL",
                                via ? name(via).c_str() : "",
                                via ? objtype_name(covdb_get(via, region,
                                                             nullptr,
                                                             covdbType))
                                    : "",
                                bc, ba);
                            if (via) {
                                long vc = covdb_get(via, region, ctx.test,
                                                    covdbCovered);
                                long va = covdb_get(via, region, ctx.test,
                                                    covdbCoverable);
                                std::printf("  VIA cov=%ld/%ld\n", vc, va);
                                int st = covdb_get(via, region, ctx.test,
                                                   covdbCovStatus);
                                covdb_set(via, region, ctx.test, covdbCovStatus,
                                          st | covdbStatusExcludedAtReportTime);
                                long pc = covdb_get(cp, region, ctx.test,
                                                    covdbCovered);
                                long pa = covdb_get(cp, region, ctx.test,
                                                    covdbCoverable);
                                int vst = covdb_get(via, region, ctx.test,
                                                    covdbCovStatus);
                                int bst = covdb_get(bin, region, ctx.test,
                                                    covdbCovStatus);
                                std::printf(
                                    "  AFTER_VIA_SET cp cov=%ld/%ld via_st=%d "
                                    "tree_st=%d\n",
                                    pc, pa, vst, bst);
                                covdb_synchronize_cov_status(ctx.test, 0);
                                long pc2 = covdb_get(cp, region, ctx.test,
                                                     covdbCovered);
                                long pa2 = covdb_get(cp, region, ctx.test,
                                                     covdbCoverable);
                                std::printf(
                                    "  AFTER_SYNC cp cov=%ld/%ld\n", pc2, pa2);
                                int src = covdb_save_exclude_file(
                                    ctx.test, "ucapi-probe-"
                                              "idverify.el", "w");
                                std::printf("  SAVE rc=%d\n", src);
                                covdb_release_handle(via);
                            }
                            return;
                        }
                        if (bins) covdb_release_handle(bins);
                    }
                    if (conts) covdb_release_handle(conts);
                }
                if (cps) covdb_release_handle(cps);
            }
        }
        covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
}


void crossids(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        for (auto& g : groups) {
            if (g.full_name.find("u_leaf_0000") == std::string::npos) continue;
            for (covdbHandle region : g.regions) {
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    if (s(covdb_get_annotation(cp, IS_CROSS)) != "1") continue;
                    covdbHandle conts = covdb_iterate(cp, covdbObjects);
                    covdbHandle cont;
                    int shown = 0;
                    while (conts && (cont = covdb_scan(conts)) != nullptr) {
                        covdbHandle bins = covdb_iterate(cont, covdbObjects);
                        covdbHandle bin;
                        while (bins && (bin = covdb_scan(bins)) != nullptr &&
                               shown < 5) {
                            ++shown;
                            int ids[8] = {0};
                            int n = 0;
                            covdbHandle comps =
                                covdb_iterate(bin, covdbComponents);
                            covdbHandle comp;
                            while (comps &&
                                   (comp = covdb_scan(comps)) != nullptr) {
                                int low = covdb_get_integer_annotation(
                                    comp, "low_id");
                                int high = covdb_get_integer_annotation(
                                    comp, "high_id");
                                if (low >= 0) ids[n++] = low;
                                if (high != low && high >= 0) ids[n++] = high;
                            }
                            if (comps) covdb_release_handle(comps);
                            covdbHandle via = n > 0
                                                  ? covdb_get_handle_from_ids(
                                                        region, cp, ids, n)
                                                  : nullptr;
                            std::printf(
                                "CROSSID bin=%s n=%d ids=[", name(bin).c_str(),
                                n);
                            for (int i = 0; i < n; ++i)
                                std::printf("%d%s", ids[i],
                                            i + 1 < n ? "," : "");
                            std::printf(
                                "] via=%s via_name=%s cov=%ld/%ld via_cov=%ld/"
                                "%ld\n",
                                via ? "hit" : "NULL",
                                via ? name(via).c_str() : "",
                                covdb_get(bin, region, ctx.test, covdbCovered),
                                covdb_get(bin, region, ctx.test,
                                          covdbCoverable),
                                via ? covdb_get(via, region, ctx.test,
                                                covdbCovered)
                                    : -1,
                                via ? covdb_get(via, region, ctx.test,
                                                covdbCoverable)
                                    : -1);
                            if (via) covdb_release_handle(via);
                        }
                        if (bins) covdb_release_handle(bins);
                    }
                    if (conts) covdb_release_handle(conts);
                    return;
                }
                if (cps) covdb_release_handle(cps);
            }
        }
        covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
}


void defrel(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        int shown = 0;
        for (auto& g : groups) {
            for (covdbHandle inst : g.instances) {
                covdbHandle def = covdb_get_handle(inst, covdbDefinition);
                covdbHandle par = covdb_get_handle(inst, covdbParent);
                std::printf(
                    "DEFREL group=%s inst=%s scope_name=%s def=%s(%s) "
                    "parent=%s(%s)\n",
                    g.full_name.c_str(), full(inst).c_str(),
                    s(covdb_get_str(inst, covdbScopeName)).c_str(),
                    def ? full(def).c_str() : "", def ? name(def).c_str() : "",
                    par ? full(par).c_str() : "", par ? name(par).c_str() : "");
                if (++shown >= 6) break;
            }
            if (shown >= 6) break;
        }
        covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
    covdb_unload(ctx.test);
    covdb_unload(ctx.design);
}


void lineids(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isLineMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        covdbHandle top = covdb_scan(covdb_iterate(ctx.design, covdbInstances));
        covdbHandle region = covdb_get_qualified_handle(top, pmet, covdbIdentity);
        if (!region) continue;
        std::function<void(covdbHandle, covdbHandle)> walk =
            [&](covdbHandle obj, covdbHandle parent) {
                int t = covdb_get(obj, region, nullptr, covdbType);
                if (is_leafish(t)) {
                    int id = covdb_get_integer_annotation(obj, "id");
                    if (id >= 0 && parent != nullptr) {
                        int ids[1] = {id};
                        covdbHandle via =
                            covdb_get_handle_from_ids(region, parent, ids, 1);
                        std::printf(
                            "LINEID leaf=%s id=%d parent_type=%s via=%s "
                            "same_name=%d\n",
                            name(obj).c_str(), id,
                            objtype_name(covdb_get(parent, region, nullptr,
                                                  covdbType)),
                            via ? "hit" : "NULL",
                            via ? (name(via) == name(obj) ? 1 : 0) : 0);
                        if (via) covdb_release_handle(via);
                    }
                    return;
                }
                if (t != covdbContainer) return;
                covdbHandle kids = covdb_iterate(obj, covdbObjects);
                covdbHandle kid;
                while (kids && (kid = covdb_scan(kids)) != nullptr)
                    walk(kid, obj);
                if (kids) covdb_release_handle(kids);
            };
        covdbHandle objs = covdb_iterate(region, covdbObjects);
        covdbHandle o;
        while (objs && (o = covdb_scan(objs)) != nullptr) walk(o, nullptr);
        if (objs) covdb_release_handle(objs);
        covdb_release_handle(region);
        covdb_release_handle(pmet);
        break;
    }
    if (metrics) covdb_release_handle(metrics);
}


void annotround(const char* vdb) {
    TestCtx ctx;
    if (!load_all(vdb, &ctx, false)) return;
    covdbHandle metrics = covdb_iterate(ctx.test, covdbMetrics);
    covdbHandle met;
    while (metrics && (met = covdb_scan(metrics)) != nullptr) {
        if (!isTestbenchMetric(met)) continue;
        covdbHandle pmet = covdb_make_persistent_handle(met);
        auto groups = collect_groups(ctx.test, pmet);
        for (auto& g : groups) {
            for (covdbHandle region : g.regions) {
                covdbHandle cps = covdb_iterate(region, covdbObjects);
                covdbHandle cp;
                while (cps && (cp = covdb_scan(cps)) != nullptr) {
                    if (name(cp) != "cp_a_valid") continue;
                    int src = covdb_set_annotation(cp, COV_COMMENT, "why");
                    int dset = covdb_set_durable(region, ctx.test, cp, 1);
                    int dur = covdb_is_durable(region, ctx.test, cp);
                    std::printf(
                        "ANNOTROUND set=%d durable_set=%d durable=%d "
                        "read=%s qualified_metric=%s\n",
                        src, dset, dur,
                        s(covdb_get_annotation(cp, COV_COMMENT)).c_str(),
                        s(covdb_get_qualified_annotation(cp, pmet,
                                                         COV_COMMENT))
                            .c_str());
                    covdb_release_handle(cp);
                    covdb_release_handle(region);
                    covdb_release_handle(pmet);
                    if (metrics) covdb_release_handle(metrics);
                    return;
                }
                if (cps) covdb_release_handle(cps);
            }
        }
        covdb_release_handle(pmet);
    }
    if (metrics) covdb_release_handle(metrics);
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::printf("usage: probe <mode> <vdb_path> [extra_arg]\n");
        return 2;
    }
    std::string mode = argv[1];
    auto need_extra = [&]() -> bool {
        if (argc < 4) {
            std::printf("usage: probe %s <vdb_path> <extra_arg>\n", mode.c_str());
            return false;
        }
        return true;
    };
    if (mode == "dumpfunc") dumpfunc(argv[2]);
    else if (mode == "dumpinst") dumpinst(argv[2]);
    else if (mode == "dumpids") dumpids(argv[2]);
    else if (mode == "containers") containers(argv[2]);
    else if (mode == "strict") strict(argv[2]);
    else if (mode == "elread") elread(argv[2]);
    else if (mode == "funcexcl") funcexcl(argv[2]);
    else if (mode == "containerprop") containerprop(argv[2]);
    else if (mode == "strictload") { if (!need_extra()) return 2; strictload(argv[2], argv[3]); }
    else if (mode == "defaultload") { if (!need_extra()) return 2; defaultload(argv[2], argv[3]); }
    else if (mode == "saveel") { if (!need_extra()) return 2; saveel(argv[2], argv[3]); }
    else if (mode == "annot") annot(argv[2]);
    else if (mode == "binmap") { if (!need_extra()) return 2; binmap(argv[2], argv[3]); }
    else if (mode == "crossexcl") crossexcl(argv[2]);
    else if (mode == "varobj") { if (!need_extra()) return 2; varobj(argv[2], argv[3]); }
    else if (mode == "timing") timing(argv[2]);
    else if (mode == "deep") deep(argv[2]);
    else if (mode == "unload") { if (!need_extra()) return 2; unload(argv[2], argv[3]); }
    else if (mode == "restore") restore(argv[2]);
    else if (mode == "funcagg") funcagg(argv[2]);
    else if (mode == "quals") quals(argv[2]);
    else if (mode == "idverify") idverify(argv[2]);
    else if (mode == "crossids") crossids(argv[2]);
    else if (mode == "defrel") defrel(argv[2]);
    else if (mode == "lineids") lineids(argv[2]);
    else if (mode == "annotround") annotround(argv[2]);
    else {
        std::printf("unknown mode\n");
        return 2;
    }
    return 0;
}
