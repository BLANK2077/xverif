#pragma once

#include "coverage/ucapi_abi.h"

#include <json.hpp>

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace xcov {

enum class MetricKind {
    Line = 0,
    Toggle = 1,
    Branch = 2,
    Condition = 3,
    Fsm = 4,
    Assert = 5,
    Functional = 6,
};

constexpr std::size_t kMetricKindCount = 7;

struct MetricAggregate {
    long covered = 0;
    long coverable = 0;
    long missing() const { return coverable > covered ? coverable - covered : 0; }
    double pct() const {
        return coverable > 0 ? 100.0 * static_cast<double>(covered) / coverable : 0.0;
    }
};

/// Compact key for the evicted-ref scope hint map (32-byte SHA-256 payload).
struct RefHashKey {
    std::array<unsigned char, 32> bytes{};
    bool operator==(const RefHashKey& other) const {
        return bytes == other.bytes;
    }
};

struct RefHashKeyHasher {
    std::size_t operator()(const RefHashKey& key) const {
        std::size_t value = 1469598103934665603ull;
        for (unsigned char byte : key.bytes) {
            value ^= byte;
            value *= 1099511628211ull;
        }
        return value;
    }
};

struct ScopeInfo {
    static constexpr std::size_t kNoIndex = static_cast<std::size_t>(-1);

    std::string name;
    std::string full_name;
    std::string parent;         // navigation parent (may be synthetic)
    std::string metric_parent;  // nearest real ancestor for deep aggregation
    bool has_parent = false;
    std::size_t index = 0;
    std::size_t metric_parent_index = kNoIndex;
    ucapi::Handle handle = nullptr;
    bool self_code_valid = false;
    std::map<MetricKind, MetricAggregate> metrics;      // self metrics
    std::map<MetricKind, MetricAggregate> deep_metrics; // subtree aggregate
    // "Metric exists for this scope" flags. UCAPI returns a region for every
    // metric on every instance, so a zero-valued aggregate alone cannot tell
    // us whether URG would have emitted that metric key.
    std::set<MetricKind> present_metrics;
    std::set<MetricKind> deep_present;
};

/// Outcome of a single-pass coverage_ref exclusion mutation.
enum class ExclusionResult {
    NotFound,
    AlreadyInState,
    Changed,
    Failed,
};

/// UCAPI-backed coverage backend, semantically aligned with URG.
class UcapiBackend {
public:
    UcapiBackend(const std::string& vdb, const std::string& exclusion_policy);
    ~UcapiBackend();

    UcapiBackend(const UcapiBackend&) = delete;
    UcapiBackend& operator=(const UcapiBackend&) = delete;

    void close();

    const std::string& vdb() const { return vdb_; }
    const std::string& test_name() const { return test_name_; }
    std::string worker_kind() const { return "ucapi"; }

    const std::vector<std::string>& test_names() const { return test_names_; }
    const std::vector<ScopeInfo>& scopes() const { return scopes_; }

    /// Look up one instance by full name; nullptr when absent.
    const ScopeInfo* find_scope(const std::string& full_name) const;

    /// Traverse the scope tree rooted at `full_name` in O(subtree).
    std::vector<const ScopeInfo*> subtree_scopes(const std::string& full_name,
                                                 bool recursive,
                                                 bool real_only = false) const;

    /// Children of one scope in hierarchy order.
    std::vector<const ScopeInfo*> children(const std::string& full_name) const;

    nlohmann::json summary() const;
    std::vector<std::string> top_scopes() const;

    /// Lazy / incremental cache population entry points.
    /// Call only the minimum subset required by the current action.
    void ensure_code_and_assert_metrics();
    void ensure_scope_code_self(const ScopeInfo& scope);
    void ensure_functional_scope_metrics();
    void refresh_metrics();

    /// Test-level functional total (URG Group semantics).
    MetricAggregate functional_totals() const;

    struct FunctionalGroup {
        std::string full_name;
        long covered = 0;
        long coverable = 0;
        // URG group score: arithmetic mean of direct coverpoint/cross pct.
        double score_pct = 0.0;
        int score_item_count = 0;
    };
    struct FunctionalLevelRow {
        std::string scope;
        std::string full_name;
        long covered = 0;
        long coverable = 0;
    };
    /// Coverpoint/cross rows for functional_coverage.summary (cached).
    const std::vector<FunctionalLevelRow>& functional_level_rows(
        const std::string& group_by) const;

    struct AssertionRow {
        std::string full_name;
        std::string name;
        int type = 0;
        long attempts = 0;
        long real_successes = 0;
        long all_successes = 0;
        long failures = 0;
        long incomplete = 0;
        bool excluded = false;
    };

    const std::vector<FunctionalGroup>& functional_groups() const;
    const std::vector<AssertionRow>& assertions() const;

    struct FunctionalGap {
        std::string scope;
        std::string covergroup;
        std::string coverpoint;
        std::string cross;
        std::string bin;
        std::string full_name;
    };
    const std::vector<FunctionalGap>& functional_gaps() const;
    /// Scope-pruned functional gap collection; avoids scanning unrelated
    /// covergroups when `scope_filter` is non-empty and full cache is cold.
    std::vector<FunctionalGap> functional_gaps_for_scope(
        const std::string& scope_filter) const;

    /// Session-local exclusion operations (UCAPI report-time exclusion bits).
    void register_ref(const std::string& coverage_ref, const std::string& scope,
                      const std::string& metric, const std::string& name);
    void register_toggle_ref(const std::string& coverage_ref,
                             const std::string& scope,
                             const std::string& object,
                             const std::vector<std::string>& edges);
    bool locator_for_ref(const std::string& coverage_ref, std::string* scope,
                         std::string* metric, std::string* name) const;
    /// Single-pass check + mutation for one coverage_ref.
    ExclusionResult apply_exclusion(const std::string& coverage_ref,
                                    bool excluded,
                                    const std::string& reason = std::string());
    bool set_exclusion(const std::string& coverage_ref, bool excluded,
                       const std::string& reason = std::string());
    struct ResolvedLeafInfo {
        std::string name;
        std::string full_name;
        std::string object_name;
        std::string file;
        int line_no = 0;
        std::string type;
    };

    /// Assertions live on the test handle, not on instance regions.
    bool exclude_assertion(const std::string& full_name, bool excluded,
                           const std::string& reason,
                           bool* changed_out = nullptr,
                           ResolvedLeafInfo* resolved_out = nullptr);
    bool exclude_leaf(const std::string& scope_name, const std::string& metric,
                      const std::string& name, const std::string& reason,
                      bool* changed_out = nullptr,
                      ResolvedLeafInfo* resolved_out = nullptr);
    /// Set one toggle edge selected by signal name + "from->to" transition.
    bool set_toggle_edge(const std::string& scope_name,
                         const std::string& object, const std::string& edge,
                         bool excluded, const std::string& reason,
                         bool* changed_out = nullptr,
                         ResolvedLeafInfo* resolved_out = nullptr);
    /// Clear one leaf's report-time exclusion (inverse of exclude_leaf).
    bool restore_leaf(const std::string& scope_name, const std::string& metric,
                      const std::string& name);
    /// Exclude every line-metric leaf in one instance whose source line matches.
    std::size_t exclude_line(const std::string& scope_name, int line_no,
                             const std::string& reason,
                             const std::string& source_file = std::string(),
                             bool* changed_out = nullptr,
                             ResolvedLeafInfo* resolved_out = nullptr);
    /// Fully-qualified names of line-metric leaves at one source line.
    std::vector<std::string> line_leaf_full_names(
        const std::string& scope_name, int line_no,
        const std::string& source_file = std::string());
    /// Pure instance-level bulk exclusion (returns total newly excluded count
    /// across all 6 instance metrics and optionally records changed scopes).
    std::size_t exclude_scope(
        const std::string& scope_name, bool recursive,
        const std::string& reason,
        std::vector<std::string>* changed_scopes = nullptr);
    /// True when any code or assertion object under the instance subtree is
    /// already covered (O(6) region check for strict container preflight).
    bool scope_has_covered_objects(const std::string& scope_name,
                                   bool recursive) const;
    std::size_t restore_scope(const std::string& scope_name, bool recursive);
    bool functional_target_exists(const std::string& scope,
                                  const std::string& covergroup,
                                  const std::string& target_kind,
                                  const std::string& item) const;
    /// Resolve a coveritem to "coverpoint"/"cross" using the loaded VDB.
    /// Returns an empty string when the item cannot be found.
    std::string functional_target_kind(const std::string& scope,
                                       const std::string& covergroup,
                                       const std::string& item) const;
    std::size_t exclude_functional(const std::string& scope,
                                   const std::string& covergroup,
                                   const std::string& target_kind,
                                   const std::string& item,
                                   const std::string& reason,
                                   bool excluded = true,
                                   bool* matched_out = nullptr);
    void save_exclusions(const std::string& path) const;
    void load_exclusions(const std::string& path);
    void unload_exclusions();

    struct DecisionNode {
        std::string expression;
        std::string kind;
        std::string file;
        int line_no = -1;
    };

    struct DecisionArm {
        std::string pattern;      // branch: "0001"; condition term: "0"
        std::string expression;   // full name, e.g. "((a)) = 0"
        std::vector<std::string> decision_values;
        std::string file;
        int line_no = -1;
        long covered = 0;
        long coverable = 0;
    };

    struct DecisionGroup {
        std::string expression;   // container name, e.g. "(!rst_n)"
        std::string file;
        int line_no = -1;
        long covered = 0;
        long coverable = 0;
        long missing_gaps = 0;   // sum of (coverable-covered) over all leaves
        std::vector<DecisionNode> decision_nodes;
        std::vector<DecisionArm> arms;
    };

    struct LineLeaf {
        std::string name;
        std::string file;
        int line_no = -1;
        long covered = 0;
        long coverable = 0;
        std::string parent_kind;
        std::string block_file;
        int block_line = -1;
        std::string block_kind;
    };

    struct CodeGap {
        std::string metric;
        std::string name;
        std::string full_name;
        std::string object_name;
        std::string object_kind;
        std::string file;
        int line_no = -1;
        long coverable = 0;
        std::vector<std::string> missing_edges;
    };

    struct CodeScan {
        std::vector<CodeGap> gaps;
        std::vector<LineLeaf> line_leaves;
        std::vector<DecisionGroup> condition_groups;
        std::vector<DecisionGroup> branch_groups;
    };

    /// Single pass over the requested code metrics of one instance, populating
    /// gaps, line_leaves, condition_groups, and branch_groups simultaneously.
    CodeScan scan_code(const ScopeInfo& scope,
                       const std::set<std::string>& metrics) const;

private:
    static constexpr std::size_t kIncrementalScopeLimit = 64;

    void load_tests();
    void load_metric_handles();
    void walk_instances();
    void fill_missing_scopes();

    ucapi::Handle metric_handle(MetricKind kind) const {
        return metric_handles_[static_cast<std::size_t>(kind)];
    }

    std::size_t owning_instance_index(const std::string& scope_name) const;
    std::vector<std::size_t> subtree_scope_indices(const std::string& scope_name,
                                                   bool recursive,
                                                   bool real_only) const;

    void ensure_functional_summary() const;
    std::vector<FunctionalGap> collect_functional_gaps(
        const std::string& scope_filter) const;

    void mark_scope_dirty(std::size_t scope_index);
    void mark_scopes_dirty(const std::vector<std::size_t>& scope_indices);
    void invalidate_code_and_assert_all();
    void invalidate_functional_caches();
    void invalidate_all_caches();

    std::string vdb_;
    std::string exclusion_policy_;
    std::string test_name_;
    ucapi::Handle design_ = nullptr;
    ucapi::Handle test_ = nullptr;
    std::array<ucapi::Handle, kMetricKindCount> metric_handles_{};
    std::vector<std::string> test_names_;
    std::vector<ScopeInfo> scopes_;
    std::map<std::string, std::size_t> scope_positions_;
    std::vector<std::string> top_scopes_;
    std::map<std::string, std::vector<std::string>> children_;
    std::vector<std::vector<std::size_t>> child_indices_;
    std::vector<std::size_t> bottom_up_order_;
    // Instance handles live for the lifetime of the backend.
    std::vector<ucapi::Handle> instance_handles_;

    // Fine-grained lazy/incremental cache state.
    bool code_assert_metrics_valid_ = false;
    std::unordered_set<std::size_t> dirty_scope_indices_;
    bool functional_scope_applied_ = false;

    mutable std::vector<FunctionalGroup> functional_cache_;
    mutable std::vector<FunctionalLevelRow> functional_cp_rows_cache_;
    mutable std::vector<FunctionalLevelRow> functional_cross_rows_cache_;
    mutable std::map<std::string, MetricAggregate> functional_scope_totals_cache_;
    mutable bool functional_summary_valid_ = false;

    mutable std::vector<FunctionalGap> functional_gap_cache_;
    mutable bool functional_gap_cache_valid_ = false;

    mutable std::vector<AssertionRow> assertion_cache_;
    mutable bool assertion_cache_valid_ = false;

    std::map<std::string, std::tuple<std::string, std::string, std::string>>
        ref_locators_;
    // FIFO eviction order for the bounded coverage_ref locator cache.
    std::deque<std::string> ref_locator_order_;
    std::size_t ref_locator_limit_ = 200000;
    struct ToggleRef {
        std::string scope;
        std::string object;
        std::vector<std::string> edges;
    };
    std::map<std::string, ToggleRef> toggle_refs_;
    std::unordered_map<RefHashKey, std::uint32_t, RefHashKeyHasher>
        ref_scope_hints_;
    std::size_t ref_hint_limit_ = 2000000;
};

const char* metric_key(MetricKind kind);
MetricKind metric_from_key(const std::string& key);

} // namespace xcov
