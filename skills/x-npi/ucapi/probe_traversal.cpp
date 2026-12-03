// Independent UCAPI traversal-necessity probe (2026-12-02).
// Read-only: loads a VDB, walks object trees, records raw UCAPI outputs.
//
// Build (repo root):
//   g++ -std=c++17 -O2 -Ixcov/src -o build/probe_trav probe_trav.cpp \
//       xcov/build/src/coverage/ucapi_loader.o xcov/build/src/core/errors.o -ldl
//
// Usage:
//   probe_trav metrics  <vdb>
//   probe_trav scopes   <vdb> [substr]
//   probe_trav dump     <vdb> <scope> <metric> [maxdepth]
//   probe_trav api      <vdb> <scope>
//   probe_trav cond     <vdb> <scope> [detail]
//   probe_trav fsm      <vdb> <scope> [detail]
//   probe_trav tgl      <vdb> <scope> [detail]
//   probe_trav line     <vdb> <scope> [detail]
//   probe_trav bench    <vdb> <scope> [repeat]

#include "coverage/ucapi_loader.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace xcov;

// Annotation keys from $VCS_HOME/linux64/include/covdb_user.h.
#define IS_CROSS "isCross"
#define BIN_ID "id"
#define SELECT_STRING "select_string"
#define TGLBIT_NAME "tglbitName"
#define BLOCK_TYPE "block_type"
#define LOW_ID "low_id"
#define HIGH_ID "high_id"

namespace {

struct Stats {
    long iterate = 0;
    long scan = 0;
    long get = 0;
    long get_str = 0;
    long ann = 0;
    long int_ann = 0;
    long objtype = 0;
    long parent = 0;
    long release = 0;
    long visit = 0;
    void reset() { *this = Stats{}; }
    long api_calls() const {
        return iterate + scan + get + get_str + ann + int_ann + objtype +
               parent + release;
    }
};
Stats g;

const UcapiLibrary& A() { return UcapiLibrary::instance(); }

const char* type_name(int t) {
    switch (t) {
        case ucapi::kNullHandle: return "Null";
        case ucapi::kInternal: return "Internal";
        case ucapi::kDesignObj: return "Design";
        case ucapi::kIterator: return "Iterator";
        case ucapi::kContainer: return "Container";
        case ucapi::kMetricObj: return "Metric";
        case ucapi::kSourceInstance: return "SourceInstance";
        case ucapi::kSourceDefinition: return "SourceDefinition";
        case ucapi::kBlock: return "Block";
        case ucapi::kIntegerValue: return "IntegerValue";
        case ucapi::kScalarValue: return "ScalarValue";
        case ucapi::kVectorValue: return "VectorValue";
        case ucapi::kIntervalValue: return "IntervalValue";
        case ucapi::kBDDValue: return "BDDValue";
        case ucapi::kCrossObj: return "Cross";
        case ucapi::kSequence: return "Sequence";
        case ucapi::kAnnotation: return "Annotation";
        case ucapi::kTestObj: return "Test";
        case ucapi::kTestName: return "TestName";
        case ucapi::kTable: return "Table";
        case ucapi::kValueSet: return "ValueSet";
        default: return "?";
    }
}

// covdb_get_object_type / excludeObjectType names (covdb_user.h).
const char* ot_name(int t) {
    switch (t) {
        case 0: return "CovDbElement";
        case 1: return "TemporalInstWithOffset";
        case 2: return "BranchVector";
        case 3: return "BranchSpec";
        case 4: return "CondCovContainerImpl";
        case 5: return "ExprMonitored";
        case 6: return "CondSpecDefault";
        case 7: return "CondSpec";
        case 8: return "Fsm";
        case 9: return "FsmState";
        case 10: return "FsmTransition";
        case 11: return "LineStatement";
        case 12: return "LineBasicBlock";
        case 13: return "TglNode";
        case 14: return "TglVector";
        case 15: return "TglArray";
        case 16: return "TglRange";
        case 17: return "TglRangeSequence";
        case 18: return "TglSequenceDyn";
        case 19: return "TglBitDyn";
        case 20: return "ModSrcInstance";
        case 21: return "ModSrcDefinitionVlog";
        case 22: return "TemporalInst";
        case 23: return "UcapiBitCondExpr";
        case 24: return "AssertCovInst";
        case 25: return "CoverGroupCovDef";
        case 26: return "CoverGroupCovInst";
        case 27: return "CoverPointCovDef";
        case 28: return "CoverPointCovInst";
        case 29: return "CrossPointCovDef";
        case 30: return "CrossPointCovInst";
        case 31: return "UcapiUserBin";
        case 32: return "UcapiAutoBin";
        case 33: return "UcapiCrossBin";
        case 34: return "SVClassSrcDefinition";
        case 35: return "UcapiBinExcl";
        case 36: return "ExprNotMonitored";
        case 37: return "SdcPath";
        case 38: return "SdcCmd";
        case 39: return "SdcNode";
        default: return "?";
    }
}

struct Extra {
    int (*is_fsm)(void*) = nullptr;
    int (*is_branch)(void*) = nullptr;
    int (*is_cond)(void*) = nullptr;
    char* (*get_qualified_annotation)(void*, void*, const char*) = nullptr;
    int (*get_qualified_integer_annotation)(void*, void*, const char*) = nullptr;
    void* (*qualified_object_iterate)(void*, void*, void*, int) = nullptr;
    void* (*get_handle)(void*, int) = nullptr;
    int (*get_handle_from_ids)(void*, void*, int*, int) = nullptr;
};

Extra& extra() {
    static Extra e;
    static bool loaded = false;
    if (!loaded) {
        void* lib = dlopen(A().library_path().c_str(), RTLD_NOW);
        if (lib != nullptr) {
            e.is_fsm = reinterpret_cast<int (*)(void*)>(dlsym(lib, "isFsmMetric"));
            e.is_branch = reinterpret_cast<int (*)(void*)>(dlsym(lib, "isBranchMetric"));
            e.is_cond = reinterpret_cast<int (*)(void*)>(dlsym(lib, "isCondMetric"));
            e.get_qualified_annotation = reinterpret_cast<char* (*)(void*, void*, const char*)>(
                dlsym(lib, "covdb_get_qualified_annotation"));
            e.get_qualified_integer_annotation =
                reinterpret_cast<int (*)(void*, void*, const char*)>(
                    dlsym(lib, "covdb_get_qualified_integer_annotation"));
            e.qualified_object_iterate =
                reinterpret_cast<void* (*)(void*, void*, void*, int)>(
                    dlsym(lib, "covdb_qualified_object_iterate"));
            e.get_handle_from_ids = reinterpret_cast<int (*)(void*, void*, int*, int)>(
                dlsym(lib, "covdb_get_handle_from_ids"));
            e.get_handle = reinterpret_cast<void* (*)(void*, int)>(
                dlsym(lib, "covdb_get_handle"));
        }
        loaded = true;
    }
    return e;
}

bool is_leaf_type(int type) {
    return type == ucapi::kBlock || type == ucapi::kSequence ||
           type == ucapi::kCrossObj || type == ucapi::kIntegerValue ||
           type == ucapi::kScalarValue || type == ucapi::kVectorValue ||
           type == ucapi::kValueSet;
}

int objtype(ucapi::Handle h) {
    g.objtype++;
    if (A().get_object_type == nullptr) return -1;
    return A().get_object_type(h);
}

std::string str_of(ucapi::Handle h, int prop) {
    g.get_str++;
    char* p = A().get_str(h, prop);
    return p == nullptr ? std::string() : std::string(p);
}

int int_of(ucapi::Handle o, ucapi::Handle r, ucapi::Handle t, int prop) {
    g.get++;
    return A().get(o, r, t, prop);
}

std::string ann(ucapi::Handle h, const char* key) {
    g.ann++;
    if (A().get_annotation == nullptr) return std::string();
    char* p = A().get_annotation(h, key);
    return p == nullptr ? std::string() : std::string(p);
}

int int_ann(ucapi::Handle h, const char* key) {
    g.int_ann++;
    if (A().get_integer_annotation == nullptr) return -1;
    return A().get_integer_annotation(h, key);
}

ucapi::Handle kids_of(ucapi::Handle h) {
    g.iterate++;
    return A().iterate(h, ucapi::kObjects);
}

ucapi::Handle next(ucapi::Handle it) {
    g.scan++;
    return A().scan(it);
}

void rel(ucapi::Handle h) {
    if (h == nullptr) return;
    g.release++;
    A().release(h);
}

std::string now_ms() {
    return std::to_string(
        std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
}

struct Ctx {
    ucapi::Handle design = nullptr;
    ucapi::Handle test = nullptr;
    std::vector<ucapi::Handle> instances;
};

bool open_vdb(Ctx* c, const char* path) {
    c->design = A().load(ucapi::kDesignObj, nullptr, path);
    if (c->design == nullptr) {
        std::printf("FAIL load path=%s err=%s\n", path, A().last_error().c_str());
        return false;
    }
    std::vector<std::string> tests;
    ucapi::Handle it = A().iterate(c->design, ucapi::kAvailableTests);
    g.iterate++;
    ucapi::Handle h;
    while ((h = next(it)) != nullptr) {
        const std::string name = str_of(h, ucapi::kName);
        if (!name.empty()) tests.push_back(name);
    }
    rel(it);
    if (tests.empty()) {
        std::printf("FAIL no_tests\n");
        return false;
    }
    c->test = A().load(ucapi::kTestObj, c->design, tests.front().c_str());
    for (std::size_t i = 1; i < tests.size(); ++i) {
        ucapi::Handle merged = A().load_merge(ucapi::kTestObj, c->test,
                                              tests[i].c_str());
        if (merged != nullptr) c->test = merged;
    }
    std::printf("TESTS n=%zu first=%s\n", tests.size(), tests.front().c_str());
    std::printf("TEST_NAME %s\n", str_of(c->test, ucapi::kName).c_str());
    ucapi::Handle roots = A().iterate(c->design, ucapi::kInstances);
    g.iterate++;
    while ((h = next(roots)) != nullptr) {
        c->instances.push_back(A().make_persistent(h));
    }
    rel(roots);
    for (std::size_t i = 0; i < c->instances.size(); ++i) {
        g.iterate++;
        ucapi::Handle kids = A().iterate(c->instances[i], ucapi::kInstances);
        while ((h = next(kids)) != nullptr) {
            c->instances.push_back(A().make_persistent(h));
        }
        rel(kids);
    }
    return true;
}

ucapi::Handle find_scope(const Ctx& c, const std::string& full) {
    for (ucapi::Handle inst : c.instances) {
        if (str_of(inst, ucapi::kFullName) == full) return inst;
    }
    return nullptr;
}

struct MetricInfo {
    ucapi::Handle handle = nullptr;
    std::string name;
    bool line = false, tgl = false, fsm = false, branch = false, cond = false;
    bool assert_ = false, testbench = false, path = false;
};

std::vector<MetricInfo> metrics(const Ctx& c) {
    std::vector<MetricInfo> out;
    ucapi::Handle it = A().iterate(c.test, ucapi::kMetrics);
    g.iterate++;
    ucapi::Handle m;
    while ((m = next(it)) != nullptr) {
        MetricInfo info;
        info.handle = A().make_persistent(m);
        info.name = str_of(m, ucapi::kName);
        info.line = A().is_line_metric && A().is_line_metric(m);
        info.tgl = A().is_tgl_metric && A().is_tgl_metric(m);
        info.assert_ = A().is_assert_metric && A().is_assert_metric(m);
        info.testbench = A().is_testbench_metric && A().is_testbench_metric(m);
        info.path = A().is_path_metric && A().is_path_metric(m);
        info.fsm = extra().is_fsm && extra().is_fsm(m);
        info.branch = extra().is_branch && extra().is_branch(m);
        info.cond = extra().is_cond && extra().is_cond(m);
        out.push_back(std::move(info));
    }
    rel(it);
    return out;
}

ucapi::Handle region_of(ucapi::Handle scope, ucapi::Handle metric) {
    g.get++;
    return A().get_qualified_handle(scope, metric, ucapi::kIdentity);
}

// ---------------------------------------------------------------------------

void mode_metrics(const Ctx& c) {
    auto all = metrics(c);
    std::printf("METRICS n=%zu\n", all.size());
    for (auto& m : all) {
        std::printf(
            "metric name=%-10s line=%d tgl=%d fsm=%d branch=%d cond=%d "
            "assert=%d testbench=%d path=%d\n",
            m.name.c_str(), m.line, m.tgl, m.fsm, m.branch, m.cond, m.assert_,
            m.testbench, m.path);
    }
}

void mode_scopes(const Ctx& c, const std::string& substr) {
    std::printf("INSTANCES n=%zu\n", c.instances.size());
    for (ucapi::Handle inst : c.instances) {
        const std::string full = str_of(inst, ucapi::kFullName);
        if (!substr.empty() && full.find(substr) == std::string::npos) continue;
        std::printf("scope %s\n", full.c_str());
    }
}

int walk_dump(ucapi::Handle obj, ucapi::Handle region, ucapi::Handle test,
              int depth, int maxdepth, const std::string& path) {
    g.visit++;
    const int type = int_of(obj, region, nullptr, ucapi::kType);
    const int ot = objtype(obj);
    const std::string name = str_of(obj, ucapi::kName);
    const std::string full = str_of(obj, ucapi::kFullName);
    const std::string file = str_of(obj, ucapi::kFileName);
    const int line = int_of(obj, region, test, ucapi::kLineNo);
    const long cov = int_of(obj, region, test, ucapi::kCovered);
    const long cable = int_of(obj, region, test, ucapi::kCoverable);
    const std::string iscross = ann(obj, IS_CROSS);
    const int id = int_ann(obj, BIN_ID);
    const std::string sel = ann(obj, SELECT_STRING);
    const std::string tgl = ann(obj, TGLBIT_NAME);
    const std::string bt = ann(obj, BLOCK_TYPE);
    const int ltype = int_of(obj, region, test, 59 /* covdbLineType */);
    std::string comps;
    ucapi::Handle ch = A().iterate(obj, ucapi::kComponents);
    g.iterate++;
    ucapi::Handle comp;
    int ncomp = 0;
    while ((comp = next(ch)) != nullptr) {
        ++ncomp;
        const std::string cn = str_of(comp, ucapi::kName);
        const std::string cv = str_of(comp, ucapi::kValueName);
        comps += " [" + cn + "=" + cv + "]";
    }
    rel(ch);
    std::printf(
        "d=%d type=%s ot=%s name='%s' full='%s' cov=%ld/%ld file=%s:%d "
        "isCross='%s' id=%d sel='%s' tgl='%s' bt='%s' lt=%d ncomp=%d%s\n",
        depth, type_name(type), ot_name(ot), name.c_str(), full.c_str(), cov,
        cable, file.c_str(), line, iscross.c_str(), id, sel.c_str(),
        tgl.c_str(), bt.c_str(), ltype, ncomp, comps.c_str());
    if (type != ucapi::kContainer || depth >= maxdepth) return 1;
    ucapi::Handle kids = kids_of(obj);
    if (kids == nullptr) return 1;
    int count = 0;
    ucapi::Handle kid;
    while ((kid = next(kids)) != nullptr) {
        count += walk_dump(kid, region, test, depth + 1, maxdepth,
                           path + "/" + name);
    }
    rel(kids);
    return count + 1;
}

void mode_dump(const Ctx& c, const std::string& scope_name,
               const std::string& metric_name, int maxdepth) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope %s\n", scope_name.c_str());
        return;
    }
    for (auto& m : metrics(c)) {
        if (m.name != metric_name) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        std::printf("REGION metric=%s name=%s handle=%p\n", m.name.c_str(),
                    metric_name.c_str(), (void*)region);
        if (region == nullptr) return;
        ucapi::Handle objects = kids_of(region);
        ucapi::Handle obj;
        int count = 0;
        while ((obj = next(objects)) != nullptr) {
            count += walk_dump(obj, region, c.test, 0, maxdepth, "");
        }
        rel(objects);
        rel(region);
        std::printf("VISITED %d\n", count);
        return;
    }
    std::printf("FAIL metric %s\n", metric_name.c_str());
}

// Capability matrix on one scope: does UCAPI hand these fields over directly?
void mode_api(const Ctx& c, const std::string& scope_name) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope %s\n", scope_name.c_str());
        return;
    }
    std::printf("CAPABILITY_SCOPE %s\n", scope_name.c_str());
    for (auto& m : metrics(c)) {
        if (m.assert_ || m.testbench || m.path) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        if (region == nullptr) continue;
        ucapi::Handle objects = kids_of(region);
        ucapi::Handle obj;
        int top = 0;
        while ((obj = next(objects)) != nullptr && top < 2) {
            ++top;
            const int type = int_of(obj, region, nullptr, ucapi::kType);
            const int ot = objtype(obj);
            const std::string name = str_of(obj, ucapi::kName);
            const long cov = int_of(obj, region, c.test, ucapi::kCovered);
            const long cable = int_of(obj, region, c.test, ucapi::kCoverable);
            // Parent relation on a persistent handle.
            ucapi::Handle persistent = A().make_persistent(obj);
            g.parent++;
            ucapi::Handle parent = extra().get_handle == nullptr
                                       ? nullptr
                                       : extra().get_handle(persistent, ucapi::kParent);
            const std::string pname =
                parent == nullptr ? std::string("<null>") : str_of(parent, ucapi::kName);
            // Components
            ucapi::Handle comps = A().iterate(persistent, ucapi::kComponents);
            g.iterate++;
            int ncomp = 0;
            ucapi::Handle comp;
            while ((comp = next(comps)) != nullptr) ++ncomp;
            rel(comps);
            // Annotations on the object
            const std::string iscross = ann(persistent, IS_CROSS);
            const int id = int_ann(persistent, BIN_ID);
            const std::string sel = ann(persistent, SELECT_STRING);
            const std::string tgl = ann(persistent, TGLBIT_NAME);
            const std::string vname = str_of(persistent, ucapi::kValueName);
            const std::string file = str_of(persistent, ucapi::kFileName);
            const int line = int_of(persistent, region, c.test, ucapi::kLineNo);
            std::printf(
                "metric=%-9s top=%d type=%-12s ot=%-18s name='%s' "
                "cov=%ld/%ld parent='%s' ncomp=%d isCross='%s' id=%d "
                "sel='%s' tgl='%s' valueName='%s' file=%s:%d\n",
                m.name.c_str(), top, type_name(type), ot_name(ot), name.c_str(),
                cov, cable, pname.c_str(), ncomp, iscross.c_str(), id,
                sel.c_str(), tgl.c_str(), vname.c_str(), file.c_str(), line);
            rel(persistent);
        }
        rel(objects);
        rel(region);
    }
}

// ---------------------------------------------------------------------------
// Condition: native expression tree, arm via Components, group/arm taxonomy.

struct CondSummary {
    int groups = 0;
    int arms = 0;
    long group_gap = 0;
    long arm_gap = 0;
    long parent_cov = 0;
    long summed_arm_cov = 0;
    int nested_groups = 0;
    int groups_with_gap = 0;
    int arm_gap_groups = 0;
    int unattributed = 0;
};

void cond_walk(ucapi::Handle obj, ucapi::Handle region, ucapi::Handle test,
               int depth, CondSummary* s, int detail, int* printed) {
    g.parent++;
    ucapi::Handle qparent = A().get_qualified_handle(obj, region, ucapi::kParent);
    if (depth == 0 || (detail > 0 && *printed < 2)) {
        std::printf("PARENT depth=%d qparent=%p name='%s'\n", depth, (void*)qparent,
                    qparent == nullptr ? "<null>" : str_of(qparent, ucapi::kName).c_str());
    }
    const int type = int_of(obj, region, test, ucapi::kType);
    const int ot = objtype(obj);
    const std::string name = str_of(obj, ucapi::kName);
    const std::string full = str_of(obj, ucapi::kFullName);
    const int line = int_of(obj, region, test, ucapi::kLineNo);
    const long cov = int_of(obj, region, test, ucapi::kCovered);
    const long cable = int_of(obj, region, test, ucapi::kCoverable);
    const bool is_group = ot == 5 || ot == 6 || ot == 7;
    if (is_group) {
        ++s->groups;
        s->parent_cov += cov;
        int arm_count = 0;
        long sum_cov = 0, sum_cable = 0;
        long arm_gap = 0;
        ucapi::Handle kids = kids_of(obj);
        ucapi::Handle kid;
        std::string arm_text;
        while ((kid = next(kids)) != nullptr) {
            const int kt = int_of(kid, region, test, ucapi::kType);
            const int kot = objtype(kid);
            if (kt == ucapi::kCrossObj && kot == 4) {
                ++arm_count;
                const long ac = int_of(kid, region, test, ucapi::kCovered);
                const long ab = int_of(kid, region, test, ucapi::kCoverable);
                sum_cov += ac;
                sum_cable += ab;
                if (ab > ac) arm_gap += ab - ac;
                ucapi::Handle comps = A().iterate(kid, ucapi::kComponents);
                g.iterate++;
                ucapi::Handle comp;
                std::string terms;
                while ((comp = next(comps)) != nullptr) {
                    const std::string cn = str_of(comp, ucapi::kName);
                    const std::string cv = str_of(comp, ucapi::kValueName);
                    if (!terms.empty()) terms += ",";
                    terms += cn + "=" + cv;
                }
                rel(comps);
                arm_text += " [" + str_of(kid, ucapi::kName) + " " +
                            std::to_string(ac) + "/" + std::to_string(ab) +
                            " terms=" + terms + "]";
            } else {
                const int kot2 = objtype(kid);
                if (kot2 == 5 || kot2 == 6 || kot2 == 7) ++s->nested_groups;
                cond_walk(kid, region, test, depth + 1, s, detail, printed);
            }
        }
        rel(kids);
        s->arms += arm_count;
        s->summed_arm_cov += sum_cov;
        s->arm_gap += arm_gap;
        if (cable > cov) {
            ++s->groups_with_gap;
            s->group_gap += cable - cov;
        }
        if (sum_cable > sum_cov) {
            ++s->arm_gap_groups;
        }
        if (arm_count > 0 && (sum_cov != cov || sum_cable != cable)) {
            ++s->unattributed;
            if (detail > 0 && *printed < detail) {
                std::printf(
                    "MISMATCH d=%d ot=%s name='%s' line=%d parent=%ld/%ld "
                    "arms=%d sum=%ld/%ld%s\n",
                    depth, ot_name(ot), name.c_str(), line, cov, cable,
                    arm_count, sum_cov, sum_cable, arm_text.c_str());
            }
        } else if (detail > 0 && *printed < detail) {
            std::printf("GROUP d=%d ot=%s name='%s' line=%d cov=%ld/%ld arms=%d "
                        "armsum=%ld/%ld%s\n",
                        depth, ot_name(ot), name.c_str(), line, cov, cable,
                        arm_count, sum_cov, sum_cable, arm_text.c_str());
        }
        ++(*printed);
        return;
    }
    if (type != ucapi::kContainer) return;
    ucapi::Handle kids = kids_of(obj);
    ucapi::Handle kid;
    int nested = 0;
    while ((kid = next(kids)) != nullptr) {
        const int kot = objtype(kid);
        if (kot == 5 || kot == 6 || kot == 7) {
            ++s->nested_groups;
        }
        cond_walk(kid, region, test, depth + 1, s, detail, printed);
        ++nested;
    }
    rel(kids);
    (void)nested;
}

void mode_cond(const Ctx& c, const std::string& scope_name, int detail) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope %s\n", scope_name.c_str());
        return;
    }
    for (auto& m : metrics(c)) {
        if (m.name != "Condition") continue;
        ucapi::Handle region = region_of(scope, m.handle);
        if (region == nullptr) {
            std::printf("FAIL region\n");
            return;
        }
        CondSummary s;
        int printed = 0;
        ucapi::Handle objects = kids_of(region);
        ucapi::Handle obj;
        int roots = 0;
        while ((obj = next(objects)) != nullptr) {
            ++roots;
            cond_walk(obj, region, c.test, 0, &s, detail, &printed);
        }
        rel(objects);
        rel(region);
        std::printf(
            "COND roots=%d groups=%d arms=%d group_gap=%ld arm_gap=%ld "
            "groups_with_gap=%d parent_cov=%ld summed_arm_cov=%ld "
            "unattributed=%d nested=%d arm_gap_groups=%d\n",
            roots, s.groups, s.arms, s.group_gap, s.arm_gap,
            s.groups_with_gap, s.parent_cov, s.summed_arm_cov, s.unattributed,
            s.nested_groups, s.arm_gap_groups);
        return;
    }
    std::printf("FAIL no Condition metric\n");
}

// ---------------------------------------------------------------------------
// FSM: state vs transition via covdb_get_object_type.

struct FsmStats {
    int states = 0, transitions = 0;
    int states_uncovered = 0, transitions_uncovered = 0;
    long state_gap = 0, trans_gap = 0;
    long containers = 0;
    int printed = 0;
};

void fsm_walk(ucapi::Handle node, ucapi::Handle region, ucapi::Handle test,
              const std::string& path, int depth, FsmStats* s, int detail) {
    const int type = int_of(node, region, nullptr, ucapi::kType);
    const int ot = objtype(node);
    const std::string name = str_of(node, ucapi::kName);
    const std::string full = str_of(node, ucapi::kFullName);
    const long cov = int_of(node, region, test, ucapi::kCovered);
    const long cable = int_of(node, region, test, ucapi::kCoverable);
    const int line = int_of(node, region, test, ucapi::kLineNo);
    if (is_leaf_type(type)) {
        if (ot == 9) {
            ++s->states;
            if (cable > cov) {
                ++s->states_uncovered;
                s->state_gap += cable - cov;
            }
        } else if (ot == 10) {
            ++s->transitions;
            if (cable > cov) {
                ++s->transitions_uncovered;
                s->trans_gap += cable - cov;
            }
        }
        if (detail > 0 && s->printed < detail) {
            std::printf(
                "LEAF path='%s' type=%s ot=%s name='%s' full='%s' cov=%ld/%ld "
                "line=%d\n",
                path.c_str(), type_name(type), ot_name(ot), name.c_str(),
                full.c_str(), cov, cable, line);
            ++s->printed;
        }
        return;
    }
    if (type != ucapi::kContainer) return;
    ++s->containers;
    if (detail > 0 && s->printed < detail) {
        std::printf("CONTAINER path='%s' ot=%s name='%s' cov=%ld/%ld line=%d\n",
                    path.c_str(), ot_name(ot), name.c_str(), cov, cable, line);
        ++s->printed;
    }
    ucapi::Handle kids = kids_of(node);
    ucapi::Handle kid;
    while ((kid = next(kids)) != nullptr) {
        fsm_walk(kid, region, test,
                 path.empty() ? name : path + "." + name, depth + 1, s, detail);
    }
    rel(kids);
}

void mode_fsm(const Ctx& c, const std::string& scope_name, int detail) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope %s\n", scope_name.c_str());
        return;
    }
    for (auto& m : metrics(c)) {
        if (!m.fsm) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        if (region == nullptr) {
            std::printf("FAIL region\n");
            return;
        }
        FsmStats s;
        ucapi::Handle objects = kids_of(region);
        ucapi::Handle obj;
        while ((obj = next(objects)) != nullptr) {
            fsm_walk(obj, region, c.test, "", 0, &s, detail);
        }
        rel(objects);
        rel(region);
        std::printf(
            "FSM containers=%ld states=%d states_uncovered=%d state_gap=%ld "
            "transitions=%d transitions_uncovered=%d trans_gap=%ld\n",
            s.containers, s.states, s.states_uncovered, s.state_gap,
            s.transitions, s.transitions_uncovered, s.trans_gap);
        return;
    }
    std::printf("FAIL no Fsm metric\n");
}

// ---------------------------------------------------------------------------
// Toggle: leaf identity via name vs select_string/tglbitName/object type.

struct TglLeaf {
    std::string name;
    std::string path;
    std::string parent_name;
    std::string sel;
    std::string tglbit;
    std::string iscross;
    std::string ot;
    long cov = 0;
    long cable = 0;
};

void tgl_collect(ucapi::Handle obj, ucapi::Handle region, ucapi::Handle test,
                 const std::string& path, const std::string& parent_name,
                 std::vector<TglLeaf>* out) {
    const int type = int_of(obj, region, test, ucapi::kType);
    const int ot = objtype(obj);
    const std::string name = str_of(obj, ucapi::kName);
    if (is_leaf_type(type)) {
        TglLeaf leaf;
        {
            g.parent++;
            ucapi::Handle ph = extra().get_handle == nullptr
                                    ? nullptr
                                    : extra().get_handle(obj, ucapi::kParent);
            leaf.parent_name = ph == nullptr ? "" : str_of(ph, ucapi::kName);
        }
        leaf.name = name;
        leaf.path = path;
        leaf.sel = ann(obj, SELECT_STRING);
        leaf.tglbit = ann(obj, TGLBIT_NAME);
        leaf.iscross = ann(obj, IS_CROSS);
        leaf.ot = ot_name(ot);
        leaf.cov = int_of(obj, region, test, ucapi::kCovered);
        leaf.cable = int_of(obj, region, test, ucapi::kCoverable);
        out->push_back(std::move(leaf));
        return;
    }
    if (type != ucapi::kContainer) return;
    ucapi::Handle kids = kids_of(obj);
    ucapi::Handle kid;
    while ((kid = next(kids)) != nullptr) {
        tgl_collect(kid, region, test, path.empty() ? name : path + "." + name,
                    name, out);
    }
    rel(kids);
}

void mode_tgl(const Ctx& c, const std::string& scope_name, int detail) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope %s\n", scope_name.c_str());
        return;
    }
    for (auto& m : metrics(c)) {
        if (!m.tgl) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        if (region == nullptr) {
            std::printf("FAIL region\n");
            return;
        }
        std::vector<TglLeaf> leaves;
        ucapi::Handle objects = kids_of(region);
        ucapi::Handle obj;
        while ((obj = next(objects)) != nullptr) {
            tgl_collect(obj, region, c.test, "", "", &leaves);
        }
        rel(objects);
        rel(region);
        // Current code: group key = full_name minus ".<name>"; parent path is
        // built by the traversal itself (path + "." + name).
        std::map<std::string, std::vector<const TglLeaf*>> by_name;
        std::map<std::string, std::vector<const TglLeaf*>> by_native;
        int printed = 0;
        for (auto& leaf : leaves) {
            const std::string full =
                leaf.path.empty() ? leaf.name : leaf.path + "." + leaf.name;
            std::string key = full;
            const std::string suffix = "." + leaf.name;
            if (key.size() > suffix.size() &&
                key.compare(key.size() - suffix.size(), suffix.size(), suffix) == 0) {
                key.resize(key.size() - suffix.size());
            }
            by_name[key].push_back(&leaf);
            // Native identity: tglbitName if present else parent+select_string.
            std::string native_key = leaf.tglbit;
            if (native_key.empty()) {
                native_key = leaf.parent_name + leaf.sel;
            }
            by_native[native_key].push_back(&leaf);
            if (detail > 0 && printed < detail) {
                std::printf(
                    "TGL leaf path='%s' name='%s' parent='%s' ot=%s sel='%s' "
                    "tglbit='%s' isCross='%s' cov=%ld/%ld nameKey='%s' "
                    "nativeKey='%s'\n",
                    leaf.path.c_str(), leaf.name.c_str(),
                    leaf.parent_name.c_str(), leaf.ot.c_str(), leaf.sel.c_str(),
                    leaf.tglbit.c_str(), leaf.iscross.c_str(), leaf.cov,
                    leaf.cable, key.c_str(), native_key.c_str());
                ++printed;
            }
        }
        auto report = [](const char* label,
                         std::map<std::string, std::vector<const TglLeaf*>>& g) {
            int gap_groups = 0;
            long gap_edges = 0;
            for (auto& kv : g) {
                bool gap = false;
                for (auto* leaf : kv.second) {
                    if (leaf->cable > leaf->cov) {
                        gap = true;
                        gap_edges += leaf->cable - leaf->cov;
                    }
                }
                if (gap) ++gap_groups;
            }
            std::printf("%s groups=%zu gap_groups=%d gap_edges=%ld\n", label,
                        g.size(), gap_groups, gap_edges);
        };
        std::printf("TGL leaves=%zu\n", leaves.size());
        report("BY_NAME", by_name);
        report("BY_NATIVE", by_native);
        if (detail > 1) {
            for (auto& kv : by_native) {
                std::printf("NATIVE_GROUP key='%s' n=%zu:", kv.first.c_str(),
                            kv.second.size());
                for (auto* leaf : kv.second) {
                    std::printf(" %s(%ld/%ld)", leaf->name.c_str(), leaf->cov,
                                leaf->cable);
                }
                std::printf("\n");
            }
        }
        return;
    }
    std::printf("FAIL no Tgl metric\n");
}

// ---------------------------------------------------------------------------
// Line: block grouping from containers vs ancestor-file/line heuristic.

struct LineLeafInfo {
    std::string name;
    std::string path;
    std::string file;
    int line = 0;
    long cov = 0;
    long cable = 0;
    std::string iscross;
    std::string ot;
};

void line_collect(ucapi::Handle obj, ucapi::Handle region, ucapi::Handle test,
                  const std::string& path, std::vector<LineLeafInfo>* out) {
    const int type = int_of(obj, region, test, ucapi::kType);
    const int ot = objtype(obj);
    const std::string name = str_of(obj, ucapi::kName);
    if (is_leaf_type(type)) {
        LineLeafInfo leaf;
        leaf.name = name;
        leaf.path = path;
        leaf.file = str_of(obj, ucapi::kFileName);
        leaf.line = int_of(obj, region, test, ucapi::kLineNo);
        leaf.cov = int_of(obj, region, test, ucapi::kCovered);
        leaf.cable = int_of(obj, region, test, ucapi::kCoverable);
        leaf.iscross = ann(obj, IS_CROSS);
        leaf.ot = ot_name(ot);
        out->push_back(std::move(leaf));
        return;
    }
    if (type != ucapi::kContainer) return;
    ucapi::Handle kids = kids_of(obj);
    ucapi::Handle kid;
    while ((kid = next(kids)) != nullptr) {
        line_collect(kid, region, test, path.empty() ? name : path + "." + name,
                     out);
    }
    rel(kids);
}

struct LineWalk {
    std::map<std::pair<std::string, int>, std::pair<long, long>> by_block;
    std::map<std::pair<std::string, int>, std::pair<long, long>> by_leaf_line;
    long leaves = 0;
    long containers = 0;
    long block_containers = 0;
    long gaps = 0;
    int printed = 0;
    int detail = 0;
};

void line_walk(ucapi::Handle node, ucapi::Handle region, ucapi::Handle test,
               const std::string& path, const std::string& block_file,
               int block_line, const std::string& block_kind, LineWalk* s) {
    const int type = int_of(node, region, test, ucapi::kType);
    const int ot = objtype(node);
    const std::string name = str_of(node, ucapi::kName);
    const std::string file = str_of(node, ucapi::kFileName);
    const int line = int_of(node, region, test, ucapi::kLineNo);
    const long cov = int_of(node, region, test, ucapi::kCovered);
    const long cable = int_of(node, region, test, ucapi::kCoverable);
    if (is_leaf_type(type)) {
        ++s->leaves;
        const std::string key_file = block_file.empty() ? file : block_file;
        const int key_line = block_line > 0 ? block_line : line;
        auto& g = s->by_block[{key_file, key_line}];
        g.first += cov;
        g.second += cable;
        auto& l = s->by_leaf_line[{file, line}];
        l.first += cov;
        l.second += cable;
        if (cable > cov) ++s->gaps;
        if (s->detail > 0 && s->printed < s->detail) {
            std::printf(
                "LINE_LEAF path='%s' name='%s' ot=%s file=%s:%d cov=%ld/%ld "
                "block=%s:%d kind='%s'\n",
                path.c_str(), name.c_str(), ot_name(ot), file.c_str(), line,
                cov, cable, key_file.c_str(), key_line, block_kind.c_str());
            ++s->printed;
        }
        return;
    }
    if (type != ucapi::kContainer) return;
    ++s->containers;
    std::string child_file = block_file;
    int child_line = block_line;
    std::string child_kind = block_kind;
    if (child_file.empty() || child_line <= 0) {
        child_file = file;
        child_line = line;
        child_kind = name;
    }
    if (ot == 12) ++s->block_containers;
    if (s->detail > 0 && s->printed < s->detail && ot == 12) {
        std::printf("BLOCK ot=%s name='%s' file=%s:%d cov=%ld/%ld\n",
                    ot_name(ot), name.c_str(), file.c_str(), line, cov, cable);
        ++s->printed;
    }
    ucapi::Handle kids = kids_of(node);
    ucapi::Handle kid;
    while ((kid = next(kids)) != nullptr) {
        line_walk(kid, region, test, path.empty() ? name : path + "." + name,
                  child_file, child_line, child_kind, s);
    }
    rel(kids);
}

void mode_line(const Ctx& c, const std::string& scope_name, int detail) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope %s\n", scope_name.c_str());
        return;
    }
    for (auto& m : metrics(c)) {
        if (!m.line) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        if (region == nullptr) {
            std::printf("FAIL region\n");
            return;
        }
        LineWalk s;
        s.detail = detail;
        ucapi::Handle objects = kids_of(region);
        ucapi::Handle obj;
        while ((obj = next(objects)) != nullptr) {
            line_walk(obj, region, c.test, "", "", -1, "", &s);
        }
        rel(objects);
        rel(region);
        int block_gap_groups = 0;
        for (auto& kv : s.by_block) {
            if (kv.second.second > kv.second.first) ++block_gap_groups;
        }
        std::printf(
            "LINE containers=%ld block_containers=%ld leaves=%ld "
            "leaf_gap_leaves=%ld by_block_groups=%zu by_block_gap_groups=%d "
            "by_leaf_line_groups=%zu\n",
            s.containers, s.block_containers, s.leaves, s.gaps,
            s.by_block.size(), block_gap_groups, s.by_leaf_line.size());
        int shown = 0;
        for (auto& kv : s.by_block) {
            if (shown++ >= 10) break;
            std::printf("LINE_GROUP block=%s:%d cov=%ld/%ld\n",
                        kv.first.first.c_str(), kv.first.second, kv.second.first,
                        kv.second.second);
        }
        return;
    }
    std::printf("FAIL no Line metric\n");
}

// ---------------------------------------------------------------------------
// Functional: group/variant/instance/coverpoint/cross/bin taxonomy + annotations.

void func_container(ucapi::Handle node, ucapi::Handle region, ucapi::Handle test,
                    int depth, int detail, int* printed) {
    const int type = int_of(node, region, test, ucapi::kType);
    const int ot = objtype(node);
    const std::string name = str_of(node, ucapi::kName);
    const std::string full = str_of(node, ucapi::kFullName);
    const long cov = int_of(node, region, test, ucapi::kCovered);
    const long cable = int_of(node, region, test, ucapi::kCoverable);
    const std::string vname = str_of(node, ucapi::kValueName);
    const std::string iscross = ann(node, IS_CROSS);
    const int id = int_ann(node, BIN_ID);
    const int index = int_ann(node, "index");
    const int low = int_ann(node, LOW_ID);
    const int high = int_ann(node, HIGH_ID);
    ucapi::Handle comps = A().iterate(node, ucapi::kComponents);
    g.iterate++;
    ucapi::Handle comp;
    std::string terms;
    int ncomp = 0;
    while ((comp = next(comps)) != nullptr) {
        ++ncomp;
        const std::string cn = str_of(comp, ucapi::kName);
        const std::string cv = str_of(comp, ucapi::kValueName);
        terms += " [" + cn + "=" + cv + "]";
    }
    rel(comps);
    if (detail > 0 && *printed < detail) {
        std::printf(
            "%*stype=%s ot=%s name='%s' full='%s' cov=%ld/%ld valueName='%s' "
            "isCross='%s' id=%d index=%d low=%d high=%d ncomp=%d%s\n",
            depth * 2, "", type_name(type), ot_name(ot), name.c_str(),
            full.c_str(), cov, cable, vname.c_str(), iscross.c_str(), id,
            index, low, high, ncomp, terms.c_str());
        ++(*printed);
    }
    if (type != ucapi::kContainer && type != ucapi::kSourceInstance &&
        type != ucapi::kSourceDefinition) {
        return;
    }
    ucapi::Handle kids = kids_of(node);
    ucapi::Handle kid;
    while ((kid = next(kids)) != nullptr) {
        func_container(kid, region, test, depth + 1, detail, printed);
    }
    rel(kids);
}

void mode_func(const Ctx& c, const std::string& scope_name, int detail) {
    (void)scope_name;
    for (auto& m : metrics(c)) {
        if (!m.testbench) continue;
        std::printf("FUNC metric=%s\n", m.name.c_str());
        ucapi::Handle groups =
            A().qualified_iterate(c.test, m.handle, ucapi::kDefinitions);
        g.iterate++;
        ucapi::Handle group;
        int groups_seen = 0;
        while ((group = next(groups)) != nullptr) {
            ++groups_seen;
            ucapi::Handle pgroup = A().make_persistent(group);
            int printed = 0;
            std::printf("FUNC_GROUP full='%s'\n",
                        str_of(pgroup, ucapi::kFullName).c_str());
            ucapi::Handle variants =
                A().qualified_iterate(pgroup, m.handle, ucapi::kDefinitions);
            g.iterate++;
            ucapi::Handle variant;
            while ((variant = next(variants)) != nullptr) {
                ucapi::Handle pvariant = A().make_persistent(variant);
                func_container(pvariant, nullptr, c.test, 1, detail, &printed);
                ucapi::Handle insts =
                    A().iterate(pvariant, ucapi::kInstances);
                g.iterate++;
                ucapi::Handle inst;
                while ((inst = next(insts)) != nullptr) {
                    func_container(inst, nullptr, c.test, 2, detail, &printed);
                }
                rel(insts);
                rel(pvariant);
            }
            rel(variants);
            rel(pgroup);
            if (groups_seen >= 2) break;
        }
        rel(groups);
        std::printf("FUNC groups_seen=%d\n", groups_seen);
        return;
    }
    std::printf("FAIL no testbench metric\n");
}

// ---------------------------------------------------------------------------
// Bench: per-metric traversal cost and duplication.

struct BenchStats {
    long nodes = 0;
    long leaves = 0;
    long containers = 0;
    long gaps = 0;
    long cov_sum = 0;
    long cable_sum = 0;
};

void bench_walk(ucapi::Handle node, ucapi::Handle region, ucapi::Handle test,
                BenchStats* s) {
    const int type = int_of(node, region, nullptr, ucapi::kType);
    (void)str_of(node, ucapi::kName);
    const long cov = int_of(node, region, test, ucapi::kCovered);
    const long cable = int_of(node, region, test, ucapi::kCoverable);
    ++s->nodes;
    if (is_leaf_type(type)) {
        ++s->leaves;
        s->cov_sum += cov;
        s->cable_sum += cable;
        if (cable > cov) ++s->gaps;
        return;
    }
    if (type != ucapi::kContainer) return;
    ++s->containers;
    ucapi::Handle kids = kids_of(node);
    ucapi::Handle kid;
    while ((kid = next(kids)) != nullptr) bench_walk(kid, region, test, s);
    rel(kids);
}

void mode_bench(const Ctx& c, const std::string& scope_name, int repeat) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope %s\n", scope_name.c_str());
        return;
    }
    for (auto& m : metrics(c)) {
        if (m.assert_ || m.testbench || m.path) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        if (region == nullptr) continue;
        g.reset();
        auto begin = std::chrono::steady_clock::now();
        BenchStats s;
        for (int r = 0; r < repeat; ++r) {
            ucapi::Handle objects = kids_of(region);
            ucapi::Handle obj;
            while ((obj = next(objects)) != nullptr) {
                bench_walk(obj, region, c.test, &s);
            }
            rel(objects);
        }
        auto end = std::chrono::steady_clock::now();
        const double ms =
            std::chrono::duration<double, std::milli>(end - begin).count();
        std::printf(
            "BENCH metric=%-9s repeat=%d nodes=%ld (leaves=%ld containers=%ld) "
            "gap_leaves=%ld api_calls=%ld total_ms=%.3f ms_per_pass=%.3f\n",
            m.name.c_str(), repeat, s.nodes, s.leaves, s.containers, s.gaps,
            g.api_calls(), ms, ms / repeat);
        rel(region);
    }
}

// ---------------------------------------------------------------------------
// Survey: per (metric, object type) availability of the direct UCAPI fields.

struct SurveyRow {
    long n = 0, parent = 0, comps = 0, sel = 0, tglbit = 0, iscross = 0;
    long id = 0, file = 0, line = 0, file_msg = 0;
};

void survey_walk(ucapi::Handle node, ucapi::Handle region, ucapi::Handle test,
                 const std::string& metric, std::map<std::string, SurveyRow>* out) {
    const int type = int_of(node, region, test, ucapi::kType);
    const int ot = objtype(node);
    char keybuf[128];
    std::snprintf(keybuf, sizeof keybuf, "%s|%s|%s", metric.c_str(),
                  type_name(type), ot_name(ot));
    SurveyRow& row = (*out)[keybuf];
    ++row.n;
    if (extra().get_handle != nullptr &&
        extra().get_handle(node, ucapi::kParent) != nullptr) {
        ++row.parent;
    }
    ucapi::Handle comps = A().iterate(node, ucapi::kComponents);
    g.iterate++;
    int ncomp = 0;
    ucapi::Handle comp;
    while ((comp = next(comps)) != nullptr) ++ncomp;
    rel(comps);
    if (ncomp > 0) ++row.comps;
    if (!ann(node, SELECT_STRING).empty()) ++row.sel;
    if (!ann(node, TGLBIT_NAME).empty()) ++row.tglbit;
    if (!ann(node, IS_CROSS).empty()) ++row.iscross;
    if (int_ann(node, BIN_ID) >= 0) ++row.id;
    const std::string file = str_of(node, ucapi::kFileName);
    if (!file.empty() && file.rfind("File name not available", 0) != 0) ++row.file;
    if (!file.empty() && file.rfind("File name not available", 0) == 0) ++row.file_msg;
    if (int_of(node, region, test, ucapi::kLineNo) > 0) ++row.line;
    if (type != ucapi::kContainer) return;
    ucapi::Handle kids = kids_of(node);
    ucapi::Handle kid;
    while ((kid = next(kids)) != nullptr) survey_walk(kid, region, test, metric, out);
    rel(kids);
}

void mode_survey(const Ctx& c, const std::string& scope_name) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope %s\n", scope_name.c_str());
        return;
    }
    std::map<std::string, SurveyRow> rows;
    for (auto& m : metrics(c)) {
        if (m.assert_ || m.testbench || m.path) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        if (region == nullptr) continue;
        ucapi::Handle objects = kids_of(region);
        ucapi::Handle obj;
        while ((obj = next(objects)) != nullptr) {
            survey_walk(obj, region, c.test, m.name, &rows);
        }
        rel(objects);
        rel(region);
    }
    std::printf("SURVEY scope=%s\n", scope_name.c_str());
    std::printf("metric|type|ot n parent ncomp>0 select tglbit isCross id>=0 file line>0 file_msg\n");
    for (auto& kv : rows) {
        const SurveyRow& r = kv.second;
        std::printf("%-40s n=%ld parent=%ld comps=%ld sel=%ld tgl=%ld cross=%ld "
                    "id=%ld file=%ld line=%ld file_msg=%ld\n",
                    kv.first.c_str(), r.n, r.parent, r.comps, r.sel, r.tglbit,
                    r.iscross, r.id, r.file, r.line, r.file_msg);
    }
}

struct CostStats {
    long nodes = 0, containers = 0, leaves = 0, gaps = 0;
};

void cost_walk(ucapi::Handle node, ucapi::Handle region, ucapi::Handle test,
               int mode, const std::string& block_file, int block_line,
               CostStats* s) {
    // mode 0 = minimal (type/name/covered/coverable)
    // mode 1 = + file/line on every node
    // mode 2 = + the backend's line-block bookkeeping on every container
    const int type = int_of(node, region, nullptr, ucapi::kType);
    (void)str_of(node, ucapi::kName);
    const long cov = int_of(node, region, test, ucapi::kCovered);
    const long cable = int_of(node, region, test, ucapi::kCoverable);
    std::string child_file = block_file;
    int child_line = block_line;
    const bool leaf_now = is_leaf_type(type);
    if (mode == 1 || mode == 3) (void)str_of(node, ucapi::kFileName);
    if (mode == 1 || mode == 4) (void)int_of(node, region, test, ucapi::kLineNo);
    if (mode == 5 && !leaf_now) (void)int_of(node, region, test, ucapi::kLineNo);
    if (mode == 6 && leaf_now) (void)int_of(node, region, test, ucapi::kLineNo);
    ++s->nodes;
    if (is_leaf_type(type)) {
        ++s->leaves;
        if (cable > cov) ++s->gaps;
        return;
    }
    if (type != ucapi::kContainer) return;
    ++s->containers;
    if (mode >= 2 && (child_file.empty() || child_line <= 0)) {
        child_file = str_of(node, ucapi::kFileName);
        child_line = int_of(node, region, test, ucapi::kLineNo);
    }
    ucapi::Handle kids = kids_of(node);
    ucapi::Handle kid;
    while ((kid = next(kids)) != nullptr) {
        cost_walk(kid, region, test, mode, child_file, child_line, s);
    }
    rel(kids);
}

void mode_cost(const Ctx& c, const std::string& scope_name, const char* metric_name,
               int repeat) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope\n");
        return;
    }
    for (auto& m : metrics(c)) {
        if (m.name != metric_name) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        if (region == nullptr) {
            std::printf("FAIL region\n");
            return;
        }
        std::vector<int> modes{0, 3, 4, 1, 2, 5, 6};
        if (const char* only = std::getenv("XCOST_MODE")) {
            modes.assign(1, std::atoi(only));
        }
        for (int mode : modes) {
            g.reset();
            CostStats s;
            auto begin = std::chrono::steady_clock::now();
            for (int r = 0; r < repeat; ++r) {
                ucapi::Handle objects = kids_of(region);
                ucapi::Handle obj;
                while ((obj = next(objects)) != nullptr) {
                    cost_walk(obj, region, c.test, mode, "", -1, &s);
                }
                rel(objects);
            }
            auto end = std::chrono::steady_clock::now();
            const double ms =
                std::chrono::duration<double, std::milli>(end - begin).count();
            std::printf(
                "COST metric=%s mode=%d repeat=%d nodes=%ld containers=%ld "
                "leaves=%ld gaps=%ld api_calls=%ld ms_total=%.2f ms_pass=%.3f\n",
                metric_name, mode, repeat, s.nodes, s.containers, s.leaves,
                s.gaps, g.api_calls(), ms, ms / repeat);
        }
        rel(region);
        return;
    }
    std::printf("FAIL metric\n");
}

void mode_micro(const Ctx& c, const std::string& scope_name,
               const char* metric_name) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope\n");
        return;
    }
    for (auto& m : metrics(c)) {
        if (m.name != metric_name) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        ucapi::Handle objects = kids_of(region);
        ucapi::Handle first = nullptr;
        ucapi::Handle obj;
        while ((obj = next(objects)) != nullptr) {
            first = A().make_persistent(obj);
            break;
        }
        rel(objects);
        if (first == nullptr) {
            std::printf("FAIL no object\n");
            return;
        }
        // Descend to the first leaf.
        ucapi::Handle node = first;
        for (int depth = 0; depth < 8; ++depth) {
            if (!is_leaf_type(int_of(node, region, c.test, ucapi::kType))) {
                ucapi::Handle kids = kids_of(node);
                ucapi::Handle kid = next(kids);
                if (kid != nullptr) node = A().make_persistent(kid);
                rel(kids);
                continue;
            }
            break;
        }
        struct Probe { const char* label; int kind; int prop; };
        const Probe probes[] = {
            {"type", 0, ucapi::kType},
            {"covered", 0, ucapi::kCovered},
            {"lineNo_qualified", 0, ucapi::kLineNo},
            {"lineNo_unqualified", 1, ucapi::kLineNo},
        };
        for (const auto& probe : probes) {
            const int n = 20000;
            auto begin = std::chrono::steady_clock::now();
            long acc = 0;
            for (int i = 0; i < n; ++i) {
                if (probe.kind == 0) {
                    acc += A().get(node, region, c.test, probe.prop);
                } else {
                    acc += A().get(node, nullptr, nullptr, probe.prop);
                }
            }
            auto end = std::chrono::steady_clock::now();
            const double us =
                std::chrono::duration<double, std::micro>(end - begin).count();
            std::printf("MICRO %-20s n=%d total_us=%.1f us_per_call=%.3f acc=%ld\n",
                        probe.label, n, us, us / n, acc);
        }
        const char* names[] = {"FileName_qualified", "Name"};
        for (const char* label : names) {
            const int n = 20000;
            auto begin = std::chrono::steady_clock::now();
            for (int i = 0; i < n; ++i) {
                char* p = A().get_str(node, std::strcmp(label, "Name") == 0
                                                ? ucapi::kName
                                                : ucapi::kFileName);
                if (p != nullptr && *p == '\0') std::printf("?");
            }
            auto end = std::chrono::steady_clock::now();
            const double us =
                std::chrono::duration<double, std::micro>(end - begin).count();
            std::printf("MICRO %-20s n=%d total_us=%.1f us_per_call=%.3f\n",
                        label, n, us, us / n);
        }
        if (node != first) rel(node);
        rel(first);
        rel(region);
        return;
    }
    std::printf("FAIL metric\n");
}

// Does setting status on the toggle bit container cover its edge leaves?
int set_container_status(ucapi::Handle node, ucapi::Handle region, ucapi::Handle test,
                         const std::string& path, const std::string& target,
                         int* leaves_total, int* leaves_excluded) {
    const int type = int_of(node, region, test, ucapi::kType);
    const std::string name = str_of(node, ucapi::kName);
    const std::string full = path.empty() ? name : path + "." + name;
    if (type == ucapi::kContainer && name == target) {
        const int status = int_of(node, region, test, ucapi::kCovStatus);
        int rc = A().set(node, region, test, ucapi::kCovStatus,
                         status | ucapi::kStatusExcludedAtReportTime);
        std::printf("CONTAINER_SET name=%s status=%d rc=%d\n", full.c_str(),
                    status, rc);
        // Report the bit-container aggregate after the set.
        std::printf("CONTAINER_STATUS_AFTER %d cov=%ld/%ld\n",
                    int_of(node, region, test, ucapi::kCovStatus),
                    int_of(node, region, test, ucapi::kCovered),
                    int_of(node, region, test, ucapi::kCoverable));
    }
    if (is_leaf_type(type)) {
        ++(*leaves_total);
        const int status = int_of(node, region, test, ucapi::kCovStatus);
        if (status & ucapi::kStatusExcludedAtReportTime) ++(*leaves_excluded);
        std::printf("LEAF name='%s' path='%s' status=%d cov=%ld/%ld\n",
                    name.c_str(), full.c_str(), status,
                    int_of(node, region, test, ucapi::kCovered),
                    int_of(node, region, test, ucapi::kCoverable));
        return 1;
    }
    if (type != ucapi::kContainer) return 0;
    ucapi::Handle kids = kids_of(node);
    ucapi::Handle kid;
    int n = 0;
    while ((kid = next(kids)) != nullptr) {
        n += set_container_status(kid, region, test, full, target, leaves_total,
                                  leaves_excluded);
    }
    rel(kids);
    return n;
}

void mode_tglset(const Ctx& c, const std::string& scope_name,
                 const std::string& target) {
    ucapi::Handle scope = find_scope(c, scope_name);
    if (scope == nullptr) {
        std::printf("FAIL scope\n");
        return;
    }
    for (auto& m : metrics(c)) {
        if (!m.tgl) continue;
        ucapi::Handle region = region_of(scope, m.handle);
        ucapi::Handle objects = kids_of(region);
        ucapi::Handle obj;
        int total = 0, excluded = 0;
        while ((obj = next(objects)) != nullptr) {
            set_container_status(obj, region, c.test, "", target, &total,
                                 &excluded);
        }
        rel(objects);
        rel(region);
        std::printf("TGL_SET target=%s leaves_seen=%d leaves_excluded=%d\n",
                    target.c_str(), total, excluded);
        return;
    }
    std::printf("FAIL no Tgl metric\n");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr,
                     "usage: %s <metrics|scopes|dump|api|cond|fsm|tgl|line|"
                     "bench> <vdb> [args]\n",
                     argv[0]);
        return 2;
    }
    const std::string mode = argv[1];
    Ctx c;
    if (!open_vdb(&c, argv[2])) return 1;
    const auto begin = std::chrono::steady_clock::now();
    try {
        if (mode == "metrics") {
            mode_metrics(c);
        } else if (mode == "scopes") {
            mode_scopes(c, argc > 3 ? argv[3] : "");
        } else if (mode == "dump") {
            mode_dump(c, argv[3], argc > 4 ? argv[4] : "Line",
                      argc > 5 ? std::atoi(argv[5]) : 4);
        } else if (mode == "api") {
            mode_api(c, argv[3]);
        } else if (mode == "cond") {
            mode_cond(c, argv[3], argc > 4 ? std::atoi(argv[4]) : 6);
        } else if (mode == "fsm") {
            mode_fsm(c, argv[3], argc > 4 ? std::atoi(argv[4]) : 6);
        } else if (mode == "tgl") {
            mode_tgl(c, argv[3], argc > 4 ? std::atoi(argv[4]) : 6);
        } else if (mode == "line") {
            mode_line(c, argv[3], argc > 4 ? std::atoi(argv[4]) : 6);
        } else if (mode == "func") {
            mode_func(c, argc > 3 ? argv[3] : "", argc > 4 ? std::atoi(argv[4]) : 12);
        } else if (mode == "tglset") {
            mode_tglset(c, argv[3], argv[4]);
        } else if (mode == "micro") {
            mode_micro(c, argv[3], argc > 4 ? argv[4] : "Tgl");
        } else if (mode == "cost") {
            mode_cost(c, argv[3], argc > 4 ? argv[4] : "Tgl",
                      argc > 5 ? std::atoi(argv[5]) : 1);
        } else if (mode == "survey") {
            mode_survey(c, argv[3]);
        } else if (mode == "bench") {
            mode_bench(c, argv[3], argc > 4 ? std::atoi(argv[4]) : 1);
        } else {
            std::fprintf(stderr, "unknown mode %s\n", mode.c_str());
            return 2;
        }
    } catch (const std::exception& e) {
        std::printf("FAIL exception=%s\n", e.what());
        return 1;
    }
    const auto end = std::chrono::steady_clock::now();
    std::printf("TOTAL api_calls=%ld ms=%.3f\n",
                g.api_calls(),
                std::chrono::duration<double, std::milli>(end - begin).count());
    return 0;
}
