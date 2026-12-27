#include "actions/dispatch.h"

#include "api/protocol.h"
#include "api/schema.h"
#include "core/errors.h"
#include "coverage/coverage_ref.h"
#include "exclusion/csv_parser.h"
#include "exclusion/el_parser.h"
#include "core/fs.h"
#include "core/run_manifest.h"
#include <cstdio>
#include <cstdlib>
#include <cctype>
#include <cmath>
#include <deque>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <fstream>
#include <sstream>
#include "core/limits.h"

#include <chrono>

namespace xcov {

namespace {

constexpr std::size_t kMaxCachedSourceFiles = 16;
constexpr std::size_t kMaxCachedSourceFileBytes = 4u * 1024u * 1024u;

struct CachedSourceFile {
    dev_t device = 0;
    ino_t inode = 0;
    off_t size = 0;
    long long mtime_sec = 0;
    long long mtime_nsec = 0;
    std::vector<std::string> lines;
};

bool same_source_identity(const CachedSourceFile& cached,
                          const struct stat& info) {
    return cached.device == info.st_dev &&
           cached.inode == info.st_ino &&
           cached.size == info.st_size &&
           cached.mtime_sec == static_cast<long long>(info.st_mtim.tv_sec) &&
           cached.mtime_nsec == static_cast<long long>(info.st_mtim.tv_nsec);
}

std::string read_source_line_uncached(const std::string& path, int line_no) {
    std::ifstream in(path);
    if (!in) return std::string();
    std::string line;
    for (int current = 1; current <= line_no; ++current) {
        if (!std::getline(in, line)) return std::string();
    }
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.pop_back();
    }
    return line;
}

std::string read_source_line(const std::string& path, int line_no) {
    if (line_no <= 0 || path.empty()) return std::string();
    // Cache the whole file once: gap-heavy exports used to reopen and rescan
    // the source for every uncovered line.  Keep the cache bounded and validate
    // the file identity/mtime on every lookup so long-lived --stdio-loop
    // sessions neither grow without limit nor return stale source lines.
    static std::map<std::string, CachedSourceFile> cache;
    struct stat info;
    if (stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
        cache.erase(path);
        return std::string();
    }
    if (static_cast<std::size_t>(info.st_size) >
        kMaxCachedSourceFileBytes) {
        cache.erase(path);
        return read_source_line_uncached(path, line_no);
    }
    auto it = cache.find(path);
    if (it == cache.end() || !same_source_identity(it->second, info)) {
        CachedSourceFile entry;
        entry.device = info.st_dev;
        entry.inode = info.st_ino;
        entry.size = info.st_size;
        entry.mtime_sec = static_cast<long long>(info.st_mtim.tv_sec);
        entry.mtime_nsec = static_cast<long long>(info.st_mtim.tv_nsec);
        std::ifstream in(path);
        if (!in) {
            cache.erase(path);
            return std::string();
        }
        std::string line;
        while (std::getline(in, line)) entry.lines.push_back(line);
        if (cache.size() >= kMaxCachedSourceFiles) cache.clear();
        it = cache.insert_or_assign(path, std::move(entry)).first;
    }
    const auto& lines = it->second.lines;
    if (static_cast<std::size_t>(line_no) > lines.size()) return std::string();
    std::string line = lines[static_cast<std::size_t>(line_no) - 1];
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.pop_back();
    }
    return line;
}

std::string lower_copy(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

std::string trimmed_source_line(const std::string& path, int line_no) {
    const std::string raw = read_source_line(path, line_no);
    std::size_t begin = 0;
    while (begin < raw.size() &&
           std::isspace(static_cast<unsigned char>(raw[begin]))) {
        ++begin;
    }
    std::size_t end = raw.size();
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(raw[end - 1]))) {
        --end;
    }
    return raw.substr(begin, end - begin);
}

std::string infer_branch_kind(const std::string& source_line) {
    std::string body = lower_copy(source_line);
    // Strip a leading case-arm label like "s_idle: if (valid_in)" so nested
    // conditionals keep their true "if" / "case" kind instead of "branch".
    const std::size_t colon = body.find(':');
    const std::size_t qmark = body.find('?');
    if (colon != std::string::npos &&
        (qmark == std::string::npos || colon < qmark)) {
        std::string after = body.substr(colon + 1);
        std::size_t pos = 0;
        while (pos < after.size() &&
               std::isspace(static_cast<unsigned char>(after[pos]))) {
            ++pos;
        }
        after = after.substr(pos);
        if (after.rfind("if", 0) == 0 || after.rfind("case", 0) == 0 ||
            after.rfind("unique ", 0) == 0 ||
            after.rfind("priority ", 0) == 0) {
            body = std::move(after);
        }
    }
    if (body.rfind("case", 0) == 0 || body.rfind("unique case", 0) == 0 ||
        body.rfind("priority case", 0) == 0) {
        return "case";
    }
    if (body.rfind("if", 0) == 0 || body.rfind("else if", 0) == 0 ||
        body.rfind("unique if", 0) == 0 || body.rfind("priority if", 0) == 0) {
        return "if";
    }
    if (source_line.find('?') != std::string::npos &&
        source_line.find(':') != std::string::npos) {
        return "ternary";
    }
    return "branch";
}

std::string container_coverage_ref(const std::string& target_kind,
                                   const std::string& scope,
                                   const std::string& covergroup,
                                   const std::string& item) {
    return "container:" + target_kind + ":" + scope + ":" + covergroup + ":" +
           item;
}

} // namespace


namespace {

std::string target_session_id(const nlohmann::json& req) {
    if (!req.contains("target") || !req.at("target").is_object()) return std::string();
    return req.at("target").value("session_id", std::string());
}

long elapsed_ms(std::chrono::steady_clock::time_point start) {
    return static_cast<long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start)
            .count());
}

} // namespace

nlohmann::json Dispatcher::dispatch(const nlohmann::json& req) {
    const auto start = std::chrono::steady_clock::now();
    std::string action;
    if (req.is_object()) {
        const auto action_it = req.find("action");
        if (action_it != req.end() && action_it->is_string()) {
            action = action_it->get<std::string>();
        }
    }
    try {
        validate_action_token(req.is_object() && req.contains("action")
                                  ? req.at("action")
                                  : nlohmann::json());
        const ActionContract& contract = ActionCatalog::instance().get(action);
        SchemaCatalog::instance().validate_request(req);
        const nlohmann::json normalized = normalize_request(req);
        action = normalized.value("action", std::string());
        nlohmann::json rsp = handle(contract, normalized);
        SchemaCatalog::instance().validate_response(action, rsp);
        return rsp;
    } catch (const Error& exc) {
        const std::string rid = req.is_object() && req.contains("request_id") &&
                                        req["request_id"].is_string()
                                    ? req["request_id"].get<std::string>()
                                    : "req-unknown";
        nlohmann::json detail = exc.detail().is_object()
            ? exc.detail() : nlohmann::json::object();
        if (detail.contains("action")) {
            detail["requested_action"] = detail["action"];
            detail.erase("action");
        }
        const bool is_syntax_error =
            exc.code() == "SCHEMA_INVALID" ||
            exc.code() == "INVALID_JSON" ||
            exc.code() == "API_VERSION_UNSUPPORTED" ||
            exc.code() == "UNKNOWN_ACTION";
        if (is_syntax_error && !detail.contains("correct_example") &&
            !action.empty() && SchemaCatalog::instance().has_action(action)) {
            const auto& request_schema =
                SchemaCatalog::instance().request_schema(action);
            if (request_schema.is_object() &&
                request_schema.contains("x-correct-example")) {
                detail["correct_example"] =
                    request_schema["x-correct-example"];
            }
        }
        Error enriched(exc.code(), exc.message(), detail);
        nlohmann::json rsp = error_response(action, rid, enriched);
        try {
            SchemaCatalog::instance().validate_response(action, rsp);
        } catch (const Error& secondary) {
            if (std::getenv("XCOV_CPP_DEBUG")) {
                std::fprintf(stderr, "error rsp invalid: %s\nrsp=%s\n",
                             secondary.message().c_str(), rsp.dump().c_str());
            }
            nlohmann::json fallback = error_response(
                action, rid,
                Error("INTERNAL_ERROR",
                      "error response failed response schema validation",
                      {{"error_layer", "internal"},
                       {"recoverable", false},
                       {"cause_code", "ERROR_RESPONSE_SCHEMA_INVALID"}}));
            try {
                SchemaCatalog::instance().validate_response(action, fallback);
            } catch (const Error&) {
            }
            return fallback;
        }
        (void)elapsed_ms(start);
        return rsp;
    } catch (const std::exception& exc) {
        const std::string rid = req.is_object() && req.contains("request_id") &&
                                        req["request_id"].is_string()
                                    ? req["request_id"].get<std::string>()
                                    : "req-unknown";
        nlohmann::json rsp = error_response(
            action, rid,
            Error("INTERNAL_ERROR", exc.what()));
        return rsp;
    }
}

nlohmann::json Dispatcher::handle(const ActionContract& contract,
                                  const nlohmann::json& req) {
    if (contract.handler == "_actions") return action_actions(req);
    if (contract.handler == "_schema") return action_schema(req);
    if (contract.handler == "_session_open") return action_session_open(req);
    if (contract.handler == "_session_status") return action_session_status(req);
    if (contract.handler == "_session_close") return action_session_close(req);
    if (contract.handler == "_tests_list") return action_tests_list(req);
    if (contract.handler == "_metrics_list") return action_metrics_list(req);
    if (contract.handler == "_scope") return action_scope(req);
    if (contract.handler == "_code_coverage") return action_code_coverage(req);
    if (contract.handler == "_functional") return action_functional(req);
    if (contract.handler == "_assert_report") return action_assert(req);
    if (contract.handler == "_export") return action_export(req);
    if (contract.handler == "_exclude_load" || contract.handler == "_exclude_set" ||
        contract.handler == "_exclude_unload_all") {
        return action_exclude(req);
    }
    if (contract.handler == "_export_exclude") return action_export_exclude(req);
    if (contract.handler == "_exclude_csv_export") return action_csv_export(req);
    if (contract.handler == "_exclude_csv_compile") return action_csv_compile(req);
    if (contract.handler == "_exclude_container") return action_exclude_container(req);
    if (contract.handler == "_exclude_csv_validate") return action_csv_validate(req);
    if (contract.handler == "_exclude_csv_apply") return action_csv_apply(req);
    if (contract.handler == "_exclude_csv_format") return action_csv_format(req);
    throw Error("ACTION_NOT_IMPLEMENTED",
                "action is not implemented by the C++ backend yet",
                {{"action", contract.name}});
}

nlohmann::json Dispatcher::action_actions(const nlohmann::json& req) {
    nlohmann::json items = nlohmann::json::array();
    for (const auto& contract : ActionCatalog::instance().all()) {
        items.push_back({
            {"name", contract.name},
            {"use_when", contract.use_when},
            {"do_not_use_when", contract.do_not_use_when},
        });
    }
    return ok_response(req, completeness_summary(items.size(), items.size()),
                       {{"items", items}});
}

nlohmann::json Dispatcher::action_schema(const nlohmann::json& req) {
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string action = args.value("action", std::string());
    const std::string kind = args.value("kind", std::string("request"));
    if (kind != "request" && kind != "response") {
        throw Error("SCHEMA_INVALID", "kind must be request or response",
                    {{"path", "$.args.kind"}});
    }
    const SchemaCatalog& catalog = SchemaCatalog::instance();
        if (!catalog.has_action(action)) {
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
            std::vector<std::string> names = catalog.action_names();
            std::sort(names.begin(), names.end());
            std::string suggestion;
            int best_distance = 4;
            for (const auto& candidate : names) {
                const int d = distance(action, candidate);
                if (d < best_distance) {
                    best_distance = d;
                    suggestion = candidate;
                }
            }
            nlohmann::json detail = {
                {"requested_action", action},
                {"invalid_arg", "args.action"},
                {"received", action},
                {"expected", "canonical xcov action name"},
                {"next_actions",
                 nlohmann::json::array(
                     {"Call actions to list all supported action names."})},
                {"correct_example",
                 {{"api_version", "xcov.v1"}, {"action", "actions"}}},
            };
            if (!suggestion.empty()) detail["did_you_mean"] = suggestion;
            throw Error("UNKNOWN_ACTION", "schema action not found",
                        detail);
        }
    const nlohmann::json& schema =
        kind == "request" ? catalog.request_schema(action)
                          : catalog.response_schema(action);
    return ok_response(req, completeness_summary(0, 0, false, true, true, {}, false), {{"schema", schema}});
}

Session& Dispatcher::session(const nlohmann::json& req) {
    const std::string sid = target_session_id(req);
    if (sid.empty()) {
        throw Error("SESSION_NOT_FOUND", "target.session_id is required",
                    {{"invalid_arg", "target.session_id"},
                     {"expected", "active session_id returned by session.open"},
                     {"received_type", "missing"},
                     {"next_actions",
                      nlohmann::json::array({
                          "Call session.open to create a coverage session, "
                          "or pass an active target.session_id."
                      })}});
    }
    return sessions_.get(sid);
}

nlohmann::json Dispatcher::action_session_open(const nlohmann::json& req) {
    const nlohmann::json target = req.value("target", nlohmann::json::object());
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string vdb = target.value("vdb", std::string());
    const std::string name = args.value("name", std::string());
    const std::string cache_dir = args.value("cache_dir", std::string());
    const std::string policy = args.value("exclusion_policy", std::string("default"));
    // Provenance gate: validate the manifest before any backend/session side
    // effect, matching the Python reference (fail closed, no partial session).
    const nlohmann::json manifest_details = validate_run_manifest(target);
    Session& sess = sessions_.open(name, vdb, cache_dir, policy);
    nlohmann::json session_json = {
        {"session_id", sess.session_id},
        {"state", "alive"},
        {"vdb", sess.vdb},
        {"test_count", sess.backend->test_names().size()},
        {"top_scope_count", sess.backend->top_scopes().size()},
        {"top_scopes", sess.backend->top_scopes()},
        {"worker", sess.worker},
        {"exclusion_policy", sess.exclusion_policy},
    };
    nlohmann::json data_json = {{"session", session_json}};
    if (!manifest_details.is_null()) {
        data_json["resource_snapshot"] = {{"run_manifest", manifest_details}};
    }
    return ok_response(req, completeness_summary(0, 0, false, true, true, {}, false), data_json);
}

nlohmann::json Dispatcher::action_session_status(const nlohmann::json& req) {
    Session& sess = session(req);
    nlohmann::json session_json = {
        {"session_id", sess.session_id},
        {"state", "alive"},
        {"vdb", sess.vdb},
        {"test_count", sess.backend->test_names().size()},
        {"top_scope_count", sess.backend->top_scopes().size()},
        {"top_scopes", sess.backend->top_scopes()},
        {"worker", sess.worker},
        {"exclusion_policy", sess.exclusion_policy},
    };
    return ok_response(req, completeness_summary(0, 0, false, true, true, {}, false),
                       {{"session", session_json}});
}

nlohmann::json Dispatcher::action_session_close(const nlohmann::json& req) {
    Session& sess = session(req);
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const bool confirm = args.value("confirm_discard_reasons", false);
    if (sess.reason_dirty() && !confirm) {
        throw Error("UNPERSISTED_EXCLUSION_REASON",
                    "session has exclusion reasons not persisted to CSV; "
                    "export them or close with confirm_discard_reasons=true",
                    {{"unpersisted_reason_count", sess.exclusion_records.size()}});
    }
    const std::size_t discarded =
        sess.reason_dirty() ? sess.exclusion_records.size() : 0;
    const std::string sid = sess.session_id;
    sessions_.close(sid);
    nlohmann::json summary_json = completeness_summary(0, 0, false, true, true, {}, false);
    summary_json["reasons_discarded"] = discarded > 0;
    summary_json["discarded_reason_count"] = discarded;
    return ok_response(req, summary_json,
                       {{"session_id", sid}, {"state", "closed"}});
}


namespace {

bool glob_match(const std::string& pattern, const std::string& text) {
    std::size_t p = 0, t = 0;
    std::size_t star = std::string::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p; ++t;
        } else if (p < pattern.size() && pattern[p] == '[') {
            const std::size_t close = pattern.find(']', p + 1);
            if (close == std::string::npos) return false;
            const bool negate = p + 1 < pattern.size() &&
                                (pattern[p + 1] == '!' || pattern[p + 1] == '^');
            const std::size_t start = p + (negate ? 2 : 1);
            bool found = false;
            for (std::size_t i = start; i < close; ++i) {
                if (i + 2 < close && pattern[i + 1] == '-') {
                    if (text[t] >= pattern[i] && text[t] <= pattern[i + 2]) found = true;
                    i += 2;
                } else if (pattern[i] == text[t]) {
                    found = true;
                }
            }
            if (found == negate) {
                if (star == std::string::npos) return false;
                p = star + 1;
                t = ++mark;
            } else {
                p = close + 1;
                ++t;
            }
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

std::size_t action_default_limit(const std::string& action) {
    if (action == "tests.list") return 1000;
    if (action == "metrics.list") return kMaxResponseRows;
    return 100;
}

double py_round(double value, int digits) {
    const long double factor = std::pow(10.0L, digits);
    const long double scaled = static_cast<long double>(value) * factor;
    return static_cast<double>(std::nearbyint(scaled) / factor);
}

double metric_pct(const MetricAggregate& aggregate) {
    if (aggregate.coverable <= 0) return -1.0;
    return py_round(100.0 * static_cast<double>(aggregate.covered) /
                        static_cast<double>(aggregate.coverable),
                    4);
}

// ---- query / sort / limits ------------------------------------------------
// Python keeps these contracts in xcov/query.py; the C++ backend must apply the
// same selectors instead of only validating them in the request schema.

struct QuerySpec {
    std::vector<std::string> include_patterns;
    std::vector<std::string> exclude_patterns;
    std::string match_field;
    bool case_sensitive = true;
};

std::string json_scalar_text(const nlohmann::json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_number_integer()) return std::to_string(value.get<long long>());
    if (value.is_number_unsigned()) {
        return std::to_string(value.get<unsigned long long>());
    }
    if (value.is_number_float()) {
        std::ostringstream out;
        out << value.get<double>();
        return out.str();
    }
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    return value.dump();
}

bool row_field_value(const nlohmann::json& row, const std::string& field,
                     std::string* out) {
    if (field == "file") {
        if (row.contains("evidence") && row.at("evidence").is_object()) {
            const nlohmann::json& evidence = row.at("evidence");
            if (evidence.contains("file") && !evidence.at("file").is_null()) {
                *out = json_scalar_text(evidence.at("file"));
                return true;
            }
        }
    }
    auto it = row.find(field);
    if (it != row.end() && !it->is_null()) {
        *out = json_scalar_text(*it);
        return true;
    }
    if (field == "name") {
        auto fn = row.find("full_name");
        if (fn != row.end() && fn->is_string()) {
            const std::string& full = fn->get_ref<const std::string&>();
            if (!full.empty()) {
                const std::size_t dot = full.rfind('.');
                *out = dot == std::string::npos ? full : full.substr(dot + 1);
                return true;
            }
        }
    }
    return false;
}

void validate_glob_pattern(const std::string& pattern) {
    // Python rejects regex-looking patterns because only * and ? are part of
    // the public glob contract.
    if (pattern.find_first_of("[]{}^$()|+") != std::string::npos) {
        throw Error("REGEX_NOT_SUPPORTED",
                    "only glob wildcard patterns are supported",
                    {{"pattern", pattern}, {"supported", "*,?"}});
    }
}

QuerySpec parse_query(const nlohmann::json& args,
                      const std::string& default_field) {
    QuerySpec spec;
    spec.match_field = default_field;
    if (!args.contains("query") || !args.at("query").is_object()) return spec;
    const nlohmann::json& query = args.at("query");
    if (query.contains("pattern_mode") &&
        query.at("pattern_mode").is_string() &&
        query.at("pattern_mode").get<std::string>() != "glob") {
        throw Error("REGEX_NOT_SUPPORTED",
                    "only glob wildcard patterns are supported",
                    {{"pattern_mode",
                      query.at("pattern_mode").get<std::string>()}});
    }
    if (query.contains("include_patterns") &&
        query.at("include_patterns").is_array()) {
        for (const auto& item : query.at("include_patterns")) {
            const std::string pattern = item.get<std::string>();
            validate_glob_pattern(pattern);
            spec.include_patterns.push_back(pattern);
        }
    }
    if (query.contains("exclude_patterns") &&
        query.at("exclude_patterns").is_array()) {
        for (const auto& item : query.at("exclude_patterns")) {
            const std::string pattern = item.get<std::string>();
            validate_glob_pattern(pattern);
            spec.exclude_patterns.push_back(pattern);
        }
    }
    if (query.contains("match_field") && query.at("match_field").is_string()) {
        spec.match_field = query.at("match_field").get<std::string>();
    }
    if (query.contains("case_sensitive") && query.at("case_sensitive").is_boolean()) {
        spec.case_sensitive = query.at("case_sensitive").get<bool>();
    }
    return spec;
}

bool query_match_any(const std::vector<std::string>& patterns,
                     const std::string& value, bool case_sensitive) {
    const std::string haystack = case_sensitive ? value : lower_copy(value);
    for (const auto& pattern : patterns) {
        const std::string needle = case_sensitive ? pattern : lower_copy(pattern);
        if (glob_match(needle, haystack)) return true;
    }
    return false;
}

bool query_value_matches(const QuerySpec& spec, const std::string& value) {
    if (!spec.include_patterns.empty() &&
        !query_match_any(spec.include_patterns, value, spec.case_sensitive)) {
        return false;
    }
    if (!spec.exclude_patterns.empty() &&
        query_match_any(spec.exclude_patterns, value, spec.case_sensitive)) {
        return false;
    }
    return true;
}

std::vector<nlohmann::json> filter_rows(const std::vector<nlohmann::json>& rows,
                                        const QuerySpec& spec) {
    std::vector<nlohmann::json> out;
    out.reserve(rows.size());
    for (const auto& row : rows) {
        std::string value;
        if (!row_field_value(row, spec.match_field, &value)) continue;
        if (!spec.include_patterns.empty() &&
            !query_match_any(spec.include_patterns, value, spec.case_sensitive)) {
            continue;
        }
        if (!spec.exclude_patterns.empty() &&
            query_match_any(spec.exclude_patterns, value, spec.case_sensitive)) {
            continue;
        }
        out.push_back(row);
    }
    return out;
}

nlohmann::json filters_summary(const QuerySpec& spec) {
    return {
        {"exclude", spec.exclude_patterns},
        {"include", spec.include_patterns},
        {"match_field", spec.match_field},
    };
}

nlohmann::json items_payload(const QuerySpec& spec, nlohmann::json items) {
    nlohmann::json data = {{"items", std::move(items)}};
    if (!spec.include_patterns.empty() || !spec.exclude_patterns.empty()) {
        data["filters"] = filters_summary(spec);
    }
    return data;
}

bool json_less(const nlohmann::json& a, const nlohmann::json& b) {
    if (a.is_number() && b.is_number()) {
        return a.get<double>() < b.get<double>();
    }
    if (a.is_string() && b.is_string()) {
        return a.get<std::string>() < b.get<std::string>();
    }
    if (a.is_boolean() && b.is_boolean()) {
        return !a.get<bool>() && b.get<bool>();
    }
    return a.dump() < b.dump();
}

/// Python's sort contract distinguishes "field absent" (error) from
/// "field present with null" (participates in ordering). Query filtering is
/// stricter and drops null rows, so it keeps using row_field_value().
bool sort_key_value(const nlohmann::json& row, const std::string& field,
                    nlohmann::json* value, bool sparse_pct = false) {
    auto it = row.find(field);
    if (it != row.end()) {
        *value = *it;
        return true;
    }
    if (field == "name") {
        auto fn = row.find("full_name");
        if (fn != row.end() && fn->is_string()) {
            const std::string& full = fn->get_ref<const std::string&>();
            if (!full.empty()) {
                const std::size_t dot = full.rfind('.');
                *value = dot == std::string::npos ? full : full.substr(dot + 1);
                return true;
            }
        }
    }
    if ((field == "file" || field == "line") && row.contains("evidence") &&
        row.at("evidence").is_object()) {
        const nlohmann::json& evidence = row.at("evidence");
        if (evidence.contains(field)) {
            *value = evidence.at(field);
            return true;
        }
    }
    if (sparse_pct) {
        *value = nullptr;
        return true;
    }
    return false;
}

std::vector<nlohmann::json> sort_rows(const std::string& action,
                                      const nlohmann::json& args,
                                      const std::vector<nlohmann::json>& rows) {
    if (!args.contains("sort") || !args.at("sort").is_object()) return rows;
    const nlohmann::json& sort = args.at("sort");
    const std::string key = sort.value("by", std::string());
    const std::string order = sort.value("order", std::string("asc"));
    if (key.empty()) {
        throw Error("INVALID_SORT_FIELD",
                    "sort.by is not supported for " + action,
                    {{"field", "None"}, {"supported", ""}});
    }
    if (order != "asc" && order != "desc") {
        throw Error("INVALID_SORT_ORDER", "sort.order must be asc or desc");
    }
    const bool sparse_pct =
        action == "scope.summary" && key != "coverage_pct" &&
        key.size() > 4 && key.compare(key.size() - 4, 4, "_pct") == 0;
    std::vector<nlohmann::json> keys(rows.size());
    for (std::size_t index = 0; index < rows.size(); ++index) {
        if (sort_key_value(rows[index], key, &keys[index], sparse_pct)) continue;
        throw Error("INVALID_SORT_FIELD",
                    "sort.by is not present in the " + action + " response variant",
                    {{"field", key}, {"row_index", index}});
    }
    std::vector<nlohmann::json> out = rows;
    std::vector<std::size_t> order_index(rows.size());
    for (std::size_t index = 0; index < order_index.size(); ++index) {
        order_index[index] = index;
    }
    auto key_less = [&](std::size_t left, std::size_t right) {
        const nlohmann::json& a = keys[left];
        const nlohmann::json& b = keys[right];
        const bool a_null = a.is_null();
        const bool b_null = b.is_null();
        if (a_null != b_null) return !a_null;  // null last in ascending order
        if (a_null) return false;
        return json_less(a, b);
    };
    if (order == "asc") {
        std::stable_sort(order_index.begin(), order_index.end(), key_less);
    } else {
        std::stable_sort(order_index.begin(), order_index.end(),
                         [&](std::size_t a, std::size_t b) {
                             return key_less(b, a);
                         });
    }
    for (std::size_t index = 0; index < out.size(); ++index) {
        out[index] = rows[order_index[index]];
    }
    return out;
}

struct OutputSlice {
    nlohmann::json summary;
    std::vector<nlohmann::json> rows;
};

struct LimitsSpec {
    std::size_t max_items = 100;
    std::string overflow = "truncate";
};

LimitsSpec parse_limits(const std::string& action, const nlohmann::json& args) {
    const nlohmann::json limits =
        args.contains("limits") && args.at("limits").is_object()
            ? args.at("limits")
            : nlohmann::json::object();
    LimitsSpec spec;
    spec.max_items = action_default_limit(action);
    if (limits.contains("max_items")) {
        spec.max_items = limits.at("max_items").is_null()
                             ? kMaxResponseRows
                             : limits.at("max_items").get<std::size_t>();
    }
    spec.overflow = limits.value("overflow", std::string("truncate"));
    if (spec.overflow != "truncate" && spec.overflow != "error" &&
        spec.overflow != "summary_only") {
        throw Error("INVALID_LIMIT", "unsupported limits.overflow",
                    {{"overflow", spec.overflow}});
    }
    return spec;
}

std::size_t resolve_returned_count(const LimitsSpec& spec, std::size_t total) {
    if (spec.overflow == "error" && total > spec.max_items) {
        throw Error("INVALID_LIMIT", "result exceeds limits.max_items",
                    {{"total_count", total}, {"max_items", spec.max_items}});
    }
    if (spec.overflow == "summary_only") return 0;
    return std::min(total, spec.max_items);
}

nlohmann::json slice_summary_json(std::size_t total, std::size_t returned) {
    const bool truncated = returned < total;
    return completeness_summary(
        total, returned, truncated, true, true,
        truncated ? std::vector<std::string>{"data.items"}
                  : std::vector<std::string>());
}

OutputSlice apply_output(const std::string& action, const nlohmann::json& args,
                         const std::vector<nlohmann::json>& rows) {
    const LimitsSpec spec = parse_limits(action, args);
    const std::size_t total = rows.size();
    const std::size_t returned = resolve_returned_count(spec, total);
    OutputSlice slice;
    if (returned > 0) {
        slice.rows.assign(rows.begin(),
                          rows.begin() + static_cast<std::ptrdiff_t>(returned));
    }
    slice.summary = slice_summary_json(total, slice.rows.size());
    return slice;
}

nlohmann::json rows_json(const std::vector<nlohmann::json>& rows) {
    nlohmann::json items = nlohmann::json::array();
    for (const auto& row : rows) items.push_back(row);
    return items;
}

nlohmann::json scope_row(const ScopeInfo& scope, bool summary,
                         const std::set<std::string>& selected_metrics) {
    nlohmann::json row = nlohmann::json::object();
    row["full_name"] = scope.full_name;
    std::vector<double> percentages;
    std::vector<MetricAggregate> present;
    for (const auto kind : {MetricKind::Line, MetricKind::Toggle, MetricKind::Branch,
                            MetricKind::Condition, MetricKind::Fsm,
                            MetricKind::Assert, MetricKind::Functional}) {
        if (!selected_metrics.empty() &&
            selected_metrics.find(metric_key(kind)) == selected_metrics.end()) {
            continue;
        }
        auto it = scope.deep_metrics.find(kind);
        if (it == scope.deep_metrics.end() ||
            scope.deep_present.find(kind) == scope.deep_present.end()) {
            continue;
        }
        present.push_back(it->second);
        if (it->second.coverable <= 0) {
            continue;
        }
        const double pct = metric_pct(it->second);
        percentages.push_back(pct);
        if (summary) row[std::string(metric_key(kind)) + "_pct"] = pct;
    }
    if (percentages.empty()) {
        row["coverage_pct"] = nullptr;
    } else {
        double total = 0.0;
        for (double value : percentages) total += value;
        row["coverage_pct"] = py_round(total / percentages.size(), 4);
    }
    // The Python contract copies covered/coverable/missing when exactly one
    // requested metric is present, even when it is coverable==0.
    if (summary && present.size() == 1) {
        row["covered"] = present[0].covered;
        row["coverable"] = present[0].coverable;
        row["missing"] = present[0].missing();
    }
    return row;
}

} // namespace

nlohmann::json Dispatcher::action_tests_list(const nlohmann::json& req) {
    Session& sess = session(req);
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    std::vector<nlohmann::json> rows;
    for (const auto& name : sess.backend->test_names()) {
        const std::size_t slash = name.rfind('/');
        rows.push_back(
            {{"name", slash == std::string::npos ? name : name.substr(slash + 1)}});
    }
    const QuerySpec query_spec = parse_query(args, "name");
    rows = filter_rows(rows, query_spec);
    const OutputSlice slice = apply_output("tests.list", args, rows);
    nlohmann::json summary_json = slice.summary;
    summary_json["session_id"] = sess.session_id;
    return ok_response(req, summary_json,
                       items_payload(query_spec, rows_json(slice.rows)));
}

nlohmann::json Dispatcher::action_scope(const nlohmann::json& req) {
    Session& sess = session(req);
    const std::string action = req.value("action", std::string());
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string scope = args.value("scope", std::string());
    const bool recursive = args.value("recursive", false);
    const bool summary = action == "scope.summary";
    std::set<std::string> selected_metrics;
    if (args.contains("metrics") && args.at("metrics").is_array()) {
        for (const auto& item : args.at("metrics")) {
            selected_metrics.insert(item.get<std::string>());
        }
    }

    sess.backend->ensure_code_and_assert_metrics();
    if (selected_metrics.empty() ||
        selected_metrics.find("functional") != selected_metrics.end()) {
        sess.backend->ensure_functional_scope_metrics();
    }

    std::vector<const ScopeInfo*> selected;
    if (action == "scope.summary") {
        if (!scope.empty()) {
            const ScopeInfo* found = sess.backend->find_scope(scope);
            if (found == nullptr) {
                throw Error("SCOPE_NOT_FOUND", "coverage scope not found",
                            {{"scope", scope},
                             {"path", "$.args.scope"},
                             {"received", scope},
                             {"expected", "existing hierarchy scope name in the opened VDB"},
                             {"next_actions",
                              nlohmann::json::array({
                                  "Call scope.summary without args.scope to list available top scopes."
                              })}});
            }
            selected.push_back(found);
        } else {
            for (const auto& name : sess.backend->top_scopes()) {
                const ScopeInfo* found = sess.backend->find_scope(name);
                if (found != nullptr) selected.push_back(found);
            }
        }
    } else if (action == "scope.children") {
        if (!scope.empty()) {
            const ScopeInfo* found = sess.backend->find_scope(scope);
            if (found != nullptr) {
                if (recursive) {
                    auto sub = sess.backend->subtree_scopes(scope, true);
                    selected.reserve(sub.size());
                    for (const ScopeInfo* row : sub) {
                        if (row != found) selected.push_back(row);
                    }
                } else {
                    selected = sess.backend->children(scope);
                }
            } else {
                throw Error("SCOPE_NOT_FOUND", "coverage scope not found",
                            {{"scope", scope},
                             {"path", "$.args.scope"},
                             {"received", scope},
                             {"expected", "existing hierarchy scope name in the opened VDB"},
                             {"next_actions",
                              nlohmann::json::array({
                                  "Call scope.summary without args.scope to list available top scopes."
                              })}});
            }
        } else {
            for (const auto& name : sess.backend->top_scopes()) {
                const ScopeInfo* found = sess.backend->find_scope(name);
                if (found != nullptr) selected.push_back(found);
            }
        }
    } else {
        if (scope.empty()) {
            selected.reserve(sess.backend->scopes().size());
            for (const auto& row : sess.backend->scopes()) {
                selected.push_back(&row);
            }
        } else {
            selected = sess.backend->subtree_scopes(scope, true);
        }
    }

    const QuerySpec query_spec = parse_query(args, "full_name");
    const bool has_sort = args.contains("sort") && args.at("sort").is_object();
    const bool simple_field =
        query_spec.match_field == "full_name" || query_spec.match_field == "name";

    auto scope_depth = [](const std::string& name) {
        std::size_t depth = 0;
        for (char ch : name) {
            if (ch == '.') ++depth;
        }
        return depth;
    };

    OutputSlice slice;
    if (!has_sort && simple_field) {
        std::vector<const ScopeInfo*> filtered;
        filtered.reserve(selected.size());
        for (const ScopeInfo* row : selected) {
            const std::string& field =
                query_spec.match_field == "name" ? row->name : row->full_name;
            if (query_value_matches(query_spec, field)) {
                filtered.push_back(row);
            }
        }
        std::stable_sort(filtered.begin(), filtered.end(),
                         [&](const ScopeInfo* a, const ScopeInfo* b) {
                             const std::size_t ad = scope_depth(a->full_name);
                             const std::size_t bd = scope_depth(b->full_name);
                             if (ad != bd) return ad < bd;
                             return a->full_name < b->full_name;
                         });
        const LimitsSpec lim = parse_limits(action, args);
        const std::size_t returned = resolve_returned_count(lim, filtered.size());
        slice.rows.reserve(returned);
        for (std::size_t i = 0; i < returned; ++i) {
            slice.rows.push_back(scope_row(*filtered[i], summary, selected_metrics));
        }
        slice.summary = slice_summary_json(filtered.size(), slice.rows.size());
    } else {
        std::vector<nlohmann::json> rows;
        rows.reserve(selected.size());
        for (const ScopeInfo* row : selected) {
            if (simple_field) {
                const std::string& field =
                    query_spec.match_field == "name" ? row->name : row->full_name;
                if (!query_value_matches(query_spec, field)) continue;
            }
            rows.push_back(scope_row(*row, summary, selected_metrics));
        }
        if (!simple_field) rows = filter_rows(rows, query_spec);
        std::stable_sort(rows.begin(), rows.end(),
                         [&](const nlohmann::json& a, const nlohmann::json& b) {
                             const std::size_t ad =
                                 scope_depth(a.value("full_name", std::string()));
                             const std::size_t bd =
                                 scope_depth(b.value("full_name", std::string()));
                             if (ad != bd) return ad < bd;
                             return a.value("full_name", std::string()) <
                                    b.value("full_name", std::string());
                         });
        rows = sort_rows(action, args, rows);
        slice = apply_output(action, args, rows);
    }

    nlohmann::json summary_json = slice.summary;
    summary_json["session_id"] = sess.session_id;
    summary_json["scope"] = scope.empty() ? nlohmann::json(nullptr) : nlohmann::json(scope);
    return ok_response(req, summary_json,
                       items_payload(query_spec, rows_json(slice.rows)));
}

namespace {

nlohmann::json code_metric_row(MetricKind kind, const MetricAggregate& aggregate) {
    nlohmann::json row = nlohmann::json::object();
    row["metric"] = metric_key(kind);
    row["covered"] = aggregate.covered;
    row["coverable"] = aggregate.coverable;
    row["missing"] = aggregate.missing();
    if (aggregate.coverable > 0) {
        row["coverage_pct"] = metric_pct(aggregate);
    } else {
        row["coverage_pct"] = nullptr;
    }
    return row;
}

bool is_descendant(const std::string& scope, const std::string& root) {
    return scope == root ||
           (scope.size() > root.size() &&
            scope.compare(0, root.size(), root) == 0 &&
            scope[root.size()] == '.');
}

} // namespace

nlohmann::json Dispatcher::action_code_coverage(const nlohmann::json& req) {
    Session& sess = session(req);
    const std::string action = req.value("action", std::string());
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string group_by = args.value("group_by", std::string("metric"));
    const std::string scope_filter = args.value("scope", std::string());
    if (group_by != "metric" && group_by != "scope") {
        throw Error("SCHEMA_INVALID", "unsupported group_by",
                    {{"path", "$.args.group_by"}});
    }
    std::vector<MetricKind> metrics = {MetricKind::Line, MetricKind::Toggle,
                                       MetricKind::Branch, MetricKind::Condition,
                                       MetricKind::Fsm, MetricKind::Assert};
    if (args.contains("metrics") && args.at("metrics").is_array()) {
        metrics.clear();
        for (const auto& item : args.at("metrics")) {
            metrics.push_back(metric_from_key(item.get<std::string>()));
        }
    }

    sess.backend->ensure_code_and_assert_metrics();
    if (std::find(metrics.begin(), metrics.end(), MetricKind::Functional) !=
        metrics.end()) {
        sess.backend->ensure_functional_scope_metrics();
    }

    const QuerySpec query_spec = parse_query(args, group_by);
    const bool has_sort = args.contains("sort") && args.at("sort").is_object();
    OutputSlice slice;

    if (group_by == "metric") {
        std::vector<nlohmann::json> rows;
        std::map<MetricKind, MetricAggregate> totals;
        std::map<MetricKind, bool> has_metric;
        for (MetricKind kind : metrics) {
            totals[kind] = MetricAggregate();
            has_metric[kind] = false;
        }
        std::vector<const ScopeInfo*> roots;
        if (!scope_filter.empty()) {
            const ScopeInfo* root = sess.backend->find_scope(scope_filter);
            if (root != nullptr) roots.push_back(root);
        } else {
            for (const auto& root_name : sess.backend->top_scopes()) {
                const ScopeInfo* root = sess.backend->find_scope(root_name);
                if (root != nullptr) roots.push_back(root);
            }
        }
        for (const ScopeInfo* root : roots) {
            for (MetricKind kind : metrics) {
                if (root->deep_present.find(kind) ==
                    root->deep_present.end()) {
                    continue;
                }
                auto it = root->deep_metrics.find(kind);
                if (it == root->deep_metrics.end()) continue;
                has_metric[kind] = true;
                totals[kind].covered += it->second.covered;
                totals[kind].coverable += it->second.coverable;
            }
        }
        for (MetricKind kind : metrics) {
            if (!has_metric[kind]) continue;
            rows.push_back(code_metric_row(kind, totals[kind]));
        }
        rows = filter_rows(rows, query_spec);
        rows = sort_rows(action, args, rows);
        slice = apply_output(action, args, rows);
    } else {
        auto build_scope_code_row = [&](const ScopeInfo& scope) {
            nlohmann::json row = nlohmann::json::object();
            row["scope"] = scope.full_name;
            std::vector<double> percentages;
            std::vector<MetricAggregate> selected;
            for (MetricKind kind : metrics) {
                if (scope.deep_present.find(kind) ==
                    scope.deep_present.end()) {
                    continue;
                }
                auto it = scope.deep_metrics.find(kind);
                if (it == scope.deep_metrics.end()) continue;
                selected.push_back(it->second);
                if (it->second.coverable > 0) {
                    percentages.push_back(metric_pct(it->second));
                }
            }
            if (percentages.empty()) {
                row["coverage_pct"] = nullptr;
            } else {
                double total = 0.0;
                for (double value : percentages) total += value;
                row["coverage_pct"] = py_round(total / percentages.size(), 4);
            }
            if (selected.size() == 1) {
                row["covered"] = selected[0].covered;
                row["coverable"] = selected[0].coverable;
                row["missing"] = selected[0].missing();
            }
            return row;
        };

        std::vector<const ScopeInfo*> candidates;
        if (!scope_filter.empty()) {
            candidates = sess.backend->subtree_scopes(scope_filter, true);
        } else {
            candidates.reserve(sess.backend->scopes().size());
            for (const auto& s : sess.backend->scopes()) candidates.push_back(&s);
        }

        if (!has_sort && query_spec.match_field == "scope") {
            std::vector<const ScopeInfo*> filtered;
            filtered.reserve(candidates.size());
            for (const ScopeInfo* s : candidates) {
                if (query_value_matches(query_spec, s->full_name)) {
                    filtered.push_back(s);
                }
            }
            std::stable_sort(filtered.begin(), filtered.end(),
                             [](const ScopeInfo* a, const ScopeInfo* b) {
                                 return a->full_name < b->full_name;
                             });
            const LimitsSpec lim = parse_limits(action, args);
            const std::size_t returned =
                resolve_returned_count(lim, filtered.size());
            slice.rows.reserve(returned);
            for (std::size_t i = 0; i < returned; ++i) {
                slice.rows.push_back(build_scope_code_row(*filtered[i]));
            }
            slice.summary = slice_summary_json(filtered.size(), slice.rows.size());
        } else {
            std::vector<nlohmann::json> rows;
            rows.reserve(candidates.size());
            for (const ScopeInfo* s : candidates) {
                rows.push_back(build_scope_code_row(*s));
            }
            std::stable_sort(rows.begin(), rows.end(),
                             [](const nlohmann::json& a, const nlohmann::json& b) {
                                 return a.value("scope", std::string()) <
                                        b.value("scope", std::string());
                             });
            rows = filter_rows(rows, query_spec);
            rows = sort_rows(action, args, rows);
            slice = apply_output(action, args, rows);
        }
    }

    nlohmann::json summary_json = slice.summary;
    summary_json["session_id"] = sess.session_id;
    summary_json["scope"] = scope_filter.empty() ? nlohmann::json(nullptr)
                                                 : nlohmann::json(scope_filter);
    summary_json["metrics"] = nlohmann::json::array();
    for (MetricKind kind : metrics) summary_json["metrics"].push_back(metric_key(kind));
    return ok_response(req, summary_json,
                       items_payload(query_spec, rows_json(slice.rows)));
}

nlohmann::json Dispatcher::action_functional(const nlohmann::json& req) {
    Session& sess = session(req);
    const std::string action = req.value("action", std::string());
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string group_by = args.value("group_by", std::string("covergroup"));
    const std::string scope_filter = args.value("scope", std::string());
    const bool has_sort = args.contains("sort") && args.at("sort").is_object();
    if (group_by == "coverpoint" || group_by == "cross") {
        const auto& level_rows = sess.backend->functional_level_rows(group_by);
        const QuerySpec query_spec = parse_query(args, group_by);
        const bool fast_field =
            query_spec.match_field == group_by ||
            query_spec.match_field == "name" ||
            query_spec.match_field == "full_name";
        OutputSlice slice;
        if (fast_field) {
            std::map<std::string, MetricAggregate> aggregated;
            for (const auto& level : level_rows) {
                if (!scope_filter.empty() &&
                    !is_descendant(level.scope, scope_filter)) {
                    continue;
                }
                const std::size_t marker = level.full_name.rfind("::");
                const std::string label =
                    marker == std::string::npos
                        ? level.full_name
                        : level.full_name.substr(marker + 2);
                const std::string& field =
                    query_spec.match_field == group_by ? label : level.full_name;
                if (!query_value_matches(query_spec, field)) continue;
                MetricAggregate& entry = aggregated[label];
                entry.covered += level.covered;
                entry.coverable += level.coverable;
            }
            auto build_level_row = [&](const std::string& label,
                                       const MetricAggregate& agg,
                                       bool include_sort_aliases) {
                nlohmann::json row = nlohmann::json::object();
                row[group_by] = label;
                if (include_sort_aliases) {
                    row["name"] = label;
                    row["full_name"] = label;
                }
                row["covered"] = agg.covered;
                row["coverable"] = agg.coverable;
                row["missing"] = agg.missing();
                if (agg.coverable > 0) {
                    row["coverage_pct"] = py_round(
                        100.0 * static_cast<double>(agg.covered) /
                            static_cast<double>(agg.coverable),
                        4);
                } else {
                    row["coverage_pct"] = nullptr;
                }
                return row;
            };
            if (!has_sort) {
                const LimitsSpec lim = parse_limits(action, args);
                const std::size_t returned =
                    resolve_returned_count(lim, aggregated.size());
                slice.rows.reserve(returned);
                std::size_t count = 0;
                for (const auto& entry : aggregated) {
                    if (count >= returned) break;
                    slice.rows.push_back(
                        build_level_row(entry.first, entry.second, false));
                    ++count;
                }
                slice.summary =
                    slice_summary_json(aggregated.size(), slice.rows.size());
            } else {
                std::vector<nlohmann::json> rows;
                rows.reserve(aggregated.size());
                for (const auto& entry : aggregated) {
                    rows.push_back(
                        build_level_row(entry.first, entry.second, true));
                }
                rows = sort_rows(action, args, rows);
                for (auto& row : rows) {
                    row.erase("name");
                    row.erase("full_name");
                }
                slice = apply_output(action, args, rows);
            }
        } else {
            std::vector<nlohmann::json> rows;
            rows.reserve(level_rows.size());
            for (const auto& level : level_rows) {
                if (!scope_filter.empty() &&
                    !is_descendant(level.scope, scope_filter)) {
                    continue;
                }
                nlohmann::json row = nlohmann::json::object();
                const std::size_t marker = level.full_name.rfind("::");
                const std::string label =
                    marker == std::string::npos
                        ? level.full_name
                        : level.full_name.substr(marker + 2);
                row[group_by] = label;
                row["name"] = level.full_name;
                row["full_name"] = level.full_name;
                row["covered"] = level.covered;
                row["coverable"] = level.coverable;
                row["missing"] = level.coverable > level.covered
                                     ? level.coverable - level.covered
                                     : 0;
                if (level.coverable > 0) {
                    row["coverage_pct"] = py_round(
                        100.0 * static_cast<double>(level.covered) /
                            static_cast<double>(level.coverable),
                        4);
                } else {
                    row["coverage_pct"] = nullptr;
                }
                rows.push_back(std::move(row));
            }
            rows = filter_rows(rows, query_spec);
            std::map<std::string, nlohmann::json> aggregated;
            for (const auto& row : rows) {
                const std::string key = row.value(group_by, std::string());
                auto it = aggregated.find(key);
                if (it == aggregated.end()) {
                    nlohmann::json copy = row;
                    aggregated.emplace(key, std::move(copy));
                } else {
                    it->second["covered"] =
                        it->second.value("covered", 0L) +
                        row.value("covered", 0L);
                    it->second["coverable"] =
                        it->second.value("coverable", 0L) +
                        row.value("coverable", 0L);
                }
            }
            rows.clear();
            for (auto& entry : aggregated) {
                nlohmann::json row = std::move(entry.second);
                const long covered = row.value("covered", 0L);
                const long coverable = row.value("coverable", 0L);
                row["missing"] = coverable > covered ? coverable - covered : 0;
                if (coverable > 0) {
                    row["coverage_pct"] = py_round(
                        100.0 * static_cast<double>(covered) /
                            static_cast<double>(coverable),
                        4);
                } else {
                    row["coverage_pct"] = nullptr;
                }
                rows.push_back(std::move(row));
            }
            rows = sort_rows(action, args, rows);
            for (auto& row : rows) {
                row.erase("name");
                row.erase("full_name");
            }
            slice = apply_output(action, args, rows);
        }
        nlohmann::json summary_json = slice.summary;
        summary_json["session_id"] = sess.session_id;
        return ok_response(req, summary_json,
                           items_payload(query_spec, rows_json(slice.rows)));
    }
    if (group_by != "covergroup") {
        throw Error("SCHEMA_INVALID", "unsupported group_by",
                    {{"path", "$.args.group_by"}});
    }
    const auto& groups = sess.backend->functional_groups();
    const QuerySpec query_spec = parse_query(args, group_by);
    const bool simple_field =
        query_spec.match_field == "covergroup" ||
        query_spec.match_field == "name" ||
        query_spec.match_field == "full_name";

    std::vector<const UcapiBackend::FunctionalGroup*> matched;
    matched.reserve(groups.size());
    for (const auto& group : groups) {
        if (!scope_filter.empty()) {
            const std::size_t marker = group.full_name.find("::");
            const std::string scope_name =
                marker == std::string::npos ? group.full_name
                                            : group.full_name.substr(0, marker);
            if (!is_descendant(scope_name, scope_filter)) continue;
        }
        if (simple_field && !query_value_matches(query_spec, group.full_name)) {
            continue;
        }
        matched.push_back(&group);
    }
    std::stable_sort(
        matched.begin(), matched.end(),
        [](const UcapiBackend::FunctionalGroup* a,
           const UcapiBackend::FunctionalGroup* b) {
            return a->full_name < b->full_name;
        });

    auto build_cg_row = [](const UcapiBackend::FunctionalGroup* group,
                           bool include_aliases) {
        nlohmann::json row = nlohmann::json::object();
        row["covergroup"] = group->full_name;
        if (include_aliases) {
            row["name"] = group->full_name;
            row["full_name"] = group->full_name;
        }
        row["covered"] = group->covered;
        row["coverable"] = group->coverable;
        row["missing"] = group->coverable > group->covered
                             ? group->coverable - group->covered
                             : 0;
        if (group->score_item_count > 0) {
            row["coverage_pct"] = py_round(group->score_pct, 4);
        } else {
            row["coverage_pct"] = nullptr;
        }
        return row;
    };

    OutputSlice slice;
    if (!has_sort && simple_field) {
        const LimitsSpec lim = parse_limits(action, args);
        const std::size_t returned = resolve_returned_count(lim, matched.size());
        slice.rows.reserve(returned);
        for (std::size_t i = 0; i < returned; ++i) {
            slice.rows.push_back(build_cg_row(matched[i], false));
        }
        slice.summary = slice_summary_json(matched.size(), slice.rows.size());
    } else {
        std::vector<nlohmann::json> rows;
        rows.reserve(matched.size());
        for (const auto* group : matched) {
            rows.push_back(build_cg_row(group, true));
        }
        if (!simple_field) rows = filter_rows(rows, query_spec);
        rows = sort_rows(action, args, rows);
        for (auto& row : rows) {
            row.erase("name");
            row.erase("full_name");
        }
        slice = apply_output(action, args, rows);
    }
    nlohmann::json summary_json = slice.summary;
    summary_json["session_id"] = sess.session_id;
    return ok_response(req, summary_json,
                       items_payload(query_spec, rows_json(slice.rows)));
}

nlohmann::json Dispatcher::action_assert(const nlohmann::json& req) {
    Session& sess = session(req);
    const std::string action = req.value("action", std::string());
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string scope_filter = args.value("scope", std::string());
    if (!scope_filter.empty() && sess.backend->find_scope(scope_filter) == nullptr) {
        throw Error("SCOPE_NOT_FOUND", "coverage scope not found",
                    {{"scope", scope_filter},
                     {"path", "$.args.scope"},
                     {"received", scope_filter},
                     {"expected", "existing hierarchy scope name in the opened VDB"},
                     {"next_actions",
                      nlohmann::json::array({
                          "Call scope.summary without args.scope to list available top scopes."
                      })}});
    }
    const auto& assertion_rows = sess.backend->assertions();
    const QuerySpec query_spec = parse_query(args, "full_name");
    const bool has_sort = args.contains("sort") && args.at("sort").is_object();
    const bool simple_field =
        query_spec.match_field == "full_name" || query_spec.match_field == "name";

    std::vector<const UcapiBackend::AssertionRow*> matched;
    matched.reserve(assertion_rows.size());
    for (const auto& item : assertion_rows) {
        if (!scope_filter.empty()) {
            const std::size_t dot = item.full_name.rfind('.');
            const std::string scope_name =
                dot == std::string::npos ? std::string()
                                         : item.full_name.substr(0, dot);
            if (!is_descendant(scope_name, scope_filter)) continue;
        }
        if (simple_field) {
            const std::string& field =
                query_spec.match_field == "name" ? item.name : item.full_name;
            if (!query_value_matches(query_spec, field)) continue;
        }
        matched.push_back(&item);
    }
    std::stable_sort(
        matched.begin(), matched.end(),
        [](const UcapiBackend::AssertionRow* a,
           const UcapiBackend::AssertionRow* b) {
            if (a->name != b->name) return a->name < b->name;
            return a->full_name < b->full_name;
        });

    auto build_assert_row = [](const UcapiBackend::AssertionRow* item) {
        const long success =
            item->type == 1 ? item->all_successes : item->real_successes;
        const bool covered = success > 0;
        nlohmann::json row = nlohmann::json::object();
        row["full_name"] = item->full_name;
        row["status"] = item->excluded ? "excluded"
                                       : (covered ? "covered" : "not_covered");
        row["attempts"] = item->attempts;
        row["real_successes"] = success;
        return row;
    };

    OutputSlice slice;
    if (!has_sort && simple_field) {
        const LimitsSpec lim = parse_limits(action, args);
        const std::size_t returned = resolve_returned_count(lim, matched.size());
        slice.rows.reserve(returned);
        for (std::size_t i = 0; i < returned; ++i) {
            slice.rows.push_back(build_assert_row(matched[i]));
        }
        slice.summary = slice_summary_json(matched.size(), slice.rows.size());
    } else {
        std::vector<nlohmann::json> rows;
        rows.reserve(matched.size());
        for (const auto* item : matched) {
            rows.push_back(build_assert_row(item));
        }
        if (!simple_field) rows = filter_rows(rows, query_spec);
        rows = sort_rows(action, args, rows);
        slice = apply_output(action, args, rows);
    }
    nlohmann::json summary_json = slice.summary;
    summary_json["session_id"] = sess.session_id;
    summary_json["scope"] = scope_filter.empty() ? nlohmann::json(nullptr)
                                                 : nlohmann::json(scope_filter);
    return ok_response(req, summary_json,
                       items_payload(query_spec, rows_json(slice.rows)));
}

nlohmann::json Dispatcher::action_export(const nlohmann::json& req) {
    Session& sess = session(req);
    const std::string action = req.value("action", std::string());
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const nlohmann::json output = args.value("output", nlohmann::json::object());
    const std::string requested_path = output.value("path", std::string());
    if (requested_path.empty()) {
        throw Error("SCHEMA_INVALID", "output.path is required",
                    {{"path", "$.args.output.path"}});
    }
    const bool allow_absolute = output.value("allow_absolute_path", false);
    const std::string raw_path =
        resolve_artifact_path(requested_path, allow_absolute, "args.output.path");
    if (file_exists(raw_path)) {
        throw Error("OUTPUT_ALREADY_EXISTS",
                    "export output directory already exists",
                    {{"path", raw_path}});
    }
    ensure_directory(raw_path);

    if (action == "export.assert") {
        nlohmann::json gaps = nlohmann::json::array();
        const std::string assert_scope_filter =
            args.value("scope", std::string());
        int index = 0;
        for (const auto& item : sess.backend->assertions()) {
            if (item.excluded) continue;
            if (!assert_scope_filter.empty()) {
                const std::size_t dot = item.full_name.rfind('.');
                const std::string item_scope =
                    dot == std::string::npos ? std::string()
                                             : item.full_name.substr(0, dot);
                if (!is_descendant(item_scope, assert_scope_filter)) continue;
            }
            const long success =
                item.type == 1 ? item.all_successes : item.real_successes;
            if (success > 0) continue;
            ++index;
            const std::size_t dot = item.full_name.rfind('.');
            nlohmann::json gap = nlohmann::json::object();
            gap["gap_id"] = "A" + std::string(4 - std::min<std::size_t>(4, std::to_string(index).size()), '0') + std::to_string(index);
            const std::string assert_scope =
                dot == std::string::npos ? std::string()
                                         : item.full_name.substr(0, dot);
            gap["scope"] = assert_scope;
            gap["kind"] = item.type == 1 ? "npiCovCoverProperty" : "npiCovAssert";
            gap["full_name"] = item.full_name;
            gap["count"] = 0;
            nlohmann::json ref_row = {
                {"metric", "assert"},
                {"scope", assert_scope},
                {"name", item.name},
                {"full_name", item.full_name},
                {"type", "assert"},
            };
            const std::string ref_value = coverage_ref(ref_row);
            gap["coverage_ref"] = ref_value;
            sess.backend->register_ref(ref_value, assert_scope, "assert",
                                       item.full_name);
            gaps.push_back(gap);
        }
        const std::string raw_text_path = raw_path + "/asserts.txt";
        const std::string markdown_path = raw_path + "/assert.md";
        std::string raw_text = "# xcov assertion gaps\n";
        std::string markdown = "# Assertion gaps\n\n| gap_id | scope | assertion |\n|---|---|---|\n";
        for (const auto& gap : gaps) {
            raw_text += gap.value("full_name", std::string()) + "\n";
            markdown += "| " + gap.value("gap_id", std::string()) + " | " +
                        gap.value("scope", std::string()) + " | " +
                        gap.value("full_name", std::string()) + " |\n";
        }
        write_file(raw_text_path, raw_text);
        write_file(markdown_path, markdown);
        const std::string json_path = raw_path + "/assert.json";
        const std::string xout_path = raw_path + "/assert.xout";
        nlohmann::json payload = {
            {"artifact_format", "xcov_assert_gaps.v1"},
            {"metric", "assert"},
            {"exclusion_locator",
             {{"vdb", sess.vdb}, {"version", "xcov.urg_semantic.v1"}}},
            {"source_files", nlohmann::json::array()},
            {"gap_count", gaps.size()},
            {"gaps", gaps},
        };
        write_file(json_path, payload.dump() + "\n");
        std::ostringstream ax;
        ax << "@xcov.export.assert.v1\n\ngap_count: " << gaps.size() << "\n";
        if (!gaps.empty()) {
            ax << "\ngaps:\n  gap_id  kind  full_name\n";
            for (const auto& gap : gaps) {
                ax << "  " << gap.value("gap_id", std::string()) << "  "
                   << gap.value("kind", std::string()) << "  "
                   << gap.value("full_name", std::string()) << "\n";
            }
        }
        write_file(xout_path, ax.str());
        nlohmann::json summary_json = completeness_summary(0, 0, false, true, true, {}, false);
        summary_json["session_id"] = sess.session_id;
        summary_json["scope"] = args.value("scope", nlohmann::json(nullptr));
        summary_json["output_dir"] = raw_path;
        summary_json["output_mode"] = "file";
        return ok_response(
            req, summary_json,
            {{"structured",
              {{"metric", "assert"},
               {"json", json_path},
               {"xout", xout_path},
               {"gap_count", gaps.size()}}}});
    }
    if (action == "export.code_coverage") {
        const nlohmann::json scopes =
            args.value("scopes", nlohmann::json::array());
        if (!scopes.is_array() || scopes.empty()) {
            throw Error("SCHEMA_INVALID", "scopes is required",
                        {{"path", "$.args.scopes"}});
        }
        // Ensure subtree deep_metrics are populated for every scope and child
        // before emitting navigation.{json,xout}, even on a fresh session.
        sess.backend->ensure_code_and_assert_metrics();
        nlohmann::json items = nlohmann::json::array();
        std::string raw_text = "# xcov ucapi code coverage raw evidence\n";
        std::size_t index = 0;
        for (const auto& scope_value : scopes) {
            const std::string scope_name = scope_value.get<std::string>();
            const ScopeInfo* scope = sess.backend->find_scope(scope_name);
            if (scope == nullptr) {
                throw Error("SCOPE_NOT_FOUND", "scope was not found",
                            {{"scope_name", scope_name},
                             {"invalid_arg", "args.scopes"},
                             {"received", scope_name},
                             {"expected", "existing hierarchy scope name in the opened VDB"},
                             {"next_actions",
                              nlohmann::json::array({
                                  "Call scope.summary without args.scope to list available top scopes."
                              })}});
            }
            ++index;
            char dirname[64];
            std::snprintf(dirname, sizeof dirname, "instance-%04zu", index);
            const std::string dir = raw_path + "/" + dirname;
            ensure_directory(dir);
            std::set<std::string> requested_metrics;
            if (args.contains("metrics") && args.at("metrics").is_array()) {
                for (const auto& item : args.at("metrics")) {
                    requested_metrics.insert(item.get<std::string>());
                }
            }
            if (requested_metrics.empty()) {
                requested_metrics = {"line", "toggle", "branch", "condition",
                                     "fsm"};
            }
            sess.backend->ensure_scope_code_self(*scope);
            const auto scan = sess.backend->scan_code(*scope, requested_metrics);
            const auto& gaps = scan.gaps;
            std::map<std::string, std::size_t> gap_counters;
            nlohmann::json metrics_meta = nlohmann::json::array();
            for (const char* metric : {"line", "toggle", "branch", "condition", "fsm"}) {
                if (requested_metrics.find(metric) == requested_metrics.end()) {
                    continue;
                }
                nlohmann::json rows = nlohmann::json::array();
                for (const auto& gap : gaps) {
                    if (gap.metric != metric) continue;
                    nlohmann::json row = nlohmann::json::object();
                    const char prefix =
                        gap.metric == "line" ? 'L'
                        : gap.metric == "toggle" ? 'T'
                        : gap.metric == "branch" ? 'B'
                        : gap.metric == "condition" ? 'C'
                                                    : 'F';
                    char gap_id[16];
                    std::snprintf(gap_id, sizeof gap_id, "%c%04zu", prefix,
                                  ++gap_counters[gap.metric]);
                    row["gap_id"] = gap_id;
                    raw_text += scope_name + " " + gap.metric + " " +
                                gap.full_name + "\n";
                    row["object"] = gap.name;
                    row["name"] = gap.name;
                    if (gap.metric == "toggle") {
                        // Python's URG semantic contract names the signal and
                        // the missing edge separately. Keep C++'s full leaf
                        // identity, but expose the cross-backend fields too.
                        if (!gap.object_name.empty()) {
                            row["object"] = gap.object_name;
                        } else {
                            std::string parent = gap.full_name;
                            const std::string suffix = "." + gap.name;
                            if (parent.size() > suffix.size() &&
                                parent.compare(parent.size() - suffix.size(),
                                               suffix.size(), suffix) == 0) {
                                parent.resize(parent.size() - suffix.size());
                                const std::size_t dot = parent.rfind('.');
                                row["object"] = dot == std::string::npos
                                                    ? parent
                                                    : parent.substr(dot + 1);
                            }
                        }
                        std::string edge = gap.name;
                        const std::size_t arrow = edge.find(" -> ");
                        if (arrow != std::string::npos) {
                            edge.replace(arrow, 4, "->");
                        }
                        nlohmann::json edges = nlohmann::json::array();
                        if (!gap.missing_edges.empty()) {
                            for (const auto& missing : gap.missing_edges) {
                                std::string normalized = missing;
                                const std::size_t arrow =
                                    normalized.find(" -> ");
                                if (arrow != std::string::npos) {
                                    normalized.replace(arrow, 4, "->");
                                }
                                edges.push_back(normalized);
                            }
                        } else {
                            edges.push_back(edge);
                        }
                        row["missing_edges"] = edges;
                        row["object_kind"] =
                            gap.object_kind.empty() ? "signal" : gap.object_kind;
                    } else if (gap.metric == "fsm") {
                        row["object_kind"] = gap.object_kind.empty()
                                                 ? "transition"
                                                 : gap.object_kind;
                    }
                    row["metric"] = gap.metric;
                    row["scope"] = scope_name;
                    if (gap.metric == "fsm") {
                        row["type"] = (row["object_kind"] == "state")
                                          ? "npiCovStateBin"
                                          : "npiCovTransBin";
                    } else {
                        row["type"] = coverage_type_for_metric(gap.metric);
                    }
                    row["full_name"] = gap.full_name;
                    row["coverable"] = gap.coverable;
                    row["covered"] = 0;
                    if (!gap.file.empty() || gap.line_no > 0) {
                        row["evidence"] = {{"file", gap.file},
                                           {"line", gap.line_no}};
                    }
                    const std::string ref_value = coverage_ref(row);
                    row["coverage_ref"] = ref_value;
                    sess.backend->register_ref(ref_value, scope_name,
                                               gap.metric, gap.full_name);
                    if (gap.metric == "toggle") {
                        std::vector<std::string> toggle_edges;
                        for (const auto& edge_value :
                             row.value("missing_edges",
                                       nlohmann::json::array())) {
                            toggle_edges.push_back(
                                edge_value.get<std::string>());
                        }
                        sess.backend->register_toggle_ref(
                            ref_value, scope_name,
                            row.value("object", gap.name), toggle_edges);
                    }
                    rows.push_back(row);
                }
                nlohmann::json line_groups = nlohmann::json::array();
                if (std::string(metric) == "line") {
                    std::map<std::pair<std::string, int>, nlohmann::json> groups;
                    int gap_index = 0;
                    for (const auto& leaf : scan.line_leaves) {
                        const std::pair<std::string, int> key{
                            leaf.block_file.empty() ? leaf.file
                                                    : leaf.block_file,
                            leaf.block_line > 0 ? leaf.block_line
                                                : leaf.line_no};
                        auto& group = groups[key];
                        if (!group.contains("context")) {
                            group["context"] = nlohmann::json::object();
                            const std::string kind =
                                leaf.block_kind.empty() ? leaf.parent_kind
                                                        : leaf.block_kind;
                            group["context"]["kind"] = lower_copy(kind);
                            group["context"]["at"] = key.first + ":" +
                                                     std::to_string(key.second);
                            group["context"]["covered"] = 0;
                            group["context"]["coverable"] = 0;
                            group["context"]["missing"] = 0;
                            group["context"]["pct"] = nullptr;
                            group["uncovered"] = nlohmann::json::array();
                        }
                        group["context"]["covered"] =
                            group["context"]["covered"].get<long>() + leaf.covered;
                        group["context"]["coverable"] =
                            group["context"]["coverable"].get<long>() +
                            leaf.coverable;
                        group["context"]["missing"] =
                            group["context"]["coverable"].get<long>() -
                            group["context"]["covered"].get<long>();
                        const long coverable =
                            group["context"]["coverable"].get<long>();
                        const long covered =
                            group["context"]["covered"].get<long>();
                        if (coverable > 0) {
                            group["context"]["pct"] =
                                py_round(100.0 * static_cast<double>(covered) /
                                             static_cast<double>(coverable), 2);
                        }
                        if (leaf.coverable > leaf.covered) {
                            ++gap_index;
                            char gap_id[16];
                            std::snprintf(gap_id, sizeof gap_id, "L%04d",
                                          gap_index);
                            std::string statement =
                                read_source_line(leaf.file, leaf.line_no);
                            if (statement.empty()) statement = leaf.name;
                            group["uncovered"].push_back(
                                {{"gap_id", gap_id},
                                 {"at", leaf.file + ":" +
                                            std::to_string(leaf.line_no)},
                                 {"statement", statement}});
                        }
                    }
                    int group_index = 0;
                    for (auto& entry : groups) {
                        if (entry.second["uncovered"].empty()) continue;
                        ++group_index;
                        char group_id[16];
                        std::snprintf(group_id, sizeof group_id, "LG%04d",
                                      group_index);
                        entry.second["group_id"] = group_id;
                        line_groups.push_back(entry.second);
                    }
                }
                const std::string name = std::string(metric) + ".json";
                const MetricKind kind_for_metric =
                    metric_from_key(std::string(metric));
                long covered = 0;
                long coverable = 0;
                auto deep = scope->metrics.find(kind_for_metric);
                if (deep != scope->metrics.end()) {
                    covered = deep->second.covered;
                    coverable = deep->second.coverable;
                }
                nlohmann::json coverage = nlohmann::json::object();
                coverage["covered"] = covered;
                coverage["coverable"] = coverable;
                coverage["missing"] =
                    coverable > covered ? coverable - covered : 0;
                if (coverable > 0) {
                    coverage["pct"] = py_round(
                        100.0 * static_cast<double>(covered) /
                            static_cast<double>(coverable), 2);
                } else {
                    coverage["pct"] = nullptr;
                }
                nlohmann::json payload = {
                    {"schema", "xcov.code_coverage.gap.v1"},
                    {"metric", metric},
                    {"scope", scope_name},
                    {"coverage_basis", "self"},
                    {"exclusion_locator",
                     {{"vdb", sess.vdb},
                      {"version", "xcov.urg_semantic.v1"}}},
                    {"analysis_complete", true},
                    {"coverage", coverage},
                    {"gap_count", rows.size()},
                };
                std::map<std::string, const nlohmann::json*> rows_by_gap_id;
                for (const auto& r : rows) {
                    const std::string gid = r.value("gap_id", std::string());
                    if (!gid.empty()) rows_by_gap_id[gid] = &r;
                }
                std::set<std::string> grouped_gap_ids;
                auto attach_row_locator = [&](nlohmann::json& entry, const std::string& gid) {
                    grouped_gap_ids.insert(gid);
                    auto found = rows_by_gap_id.find(gid);
                    if (found != rows_by_gap_id.end()) {
                        const nlohmann::json& src = *found->second;
                        if (src.contains("coverage_ref")) entry["coverage_ref"] = src.at("coverage_ref");
                        if (src.contains("name")) entry["name"] = src.at("name");
                        if (src.contains("full_name")) entry["full_name"] = src.at("full_name");
                    }
                };
                if (std::string(metric) == "line") {
                    for (auto& grp : line_groups) {
                        for (auto& u : grp.at("uncovered")) {
                            attach_row_locator(u, u.value("gap_id", std::string()));
                        }
                    }
                    payload["schema"] = "xcov.code_coverage.line.v2";
                    payload["line_group_count"] = line_groups.size();
                    payload["line_groups"] = line_groups;
                    nlohmann::json leftover = nlohmann::json::array();
                    for (const auto& r : rows) {
                        if (!grouped_gap_ids.count(r.value("gap_id", std::string()))) {
                            leftover.push_back(r);
                        }
                    }
                    if (!leftover.empty()) payload["gaps"] = leftover;
                } else if (std::string(metric) == "condition" ||
                           std::string(metric) == "branch") {
                    nlohmann::json groups = nlohmann::json::array();
                    int covered_object_gaps = 0;
                    int group_index = 0;
                    const auto& dgroups =
                        std::string(metric) == "condition"
                            ? scan.condition_groups
                            : scan.branch_groups;
                    for (const auto& group : dgroups) {
                        nlohmann::json entry = nlohmann::json::object();
                        char group_id[16];
                        std::snprintf(group_id, sizeof group_id, "DG%04d",
                                      ++group_index);
                        entry["group_id"] = group_id;
                        const std::string at =
                            group.file + ":" + std::to_string(group.line_no);
                        if (std::string(metric) == "condition") {
                            entry["condition"] = {{"at", at},
                                                  {"expression", group.expression}};
                        } else {
                            entry["decision_path"] = nlohmann::json::array();
                            if (!group.decision_nodes.empty()) {
                                std::size_t node_idx = 0;
                                for (const auto& node : group.decision_nodes) {
                                    ++node_idx;
                                    const std::string node_file =
                                        node.file.empty() ? group.file : node.file;
                                    const int node_line =
                                        node.line_no > 0 ? node.line_no : group.line_no;
                                    const std::string node_at =
                                        node_file + ":" + std::to_string(node_line);
                                    const std::string src =
                                        trimmed_source_line(node_file, node_line);
                                    std::string inferred = infer_branch_kind(src);
                                    if (inferred == "branch" && !node.kind.empty()) {
                                        inferred = node.kind;
                                    }
                                    entry["decision_path"].push_back(
                                        {{"marker", "-" + std::to_string(node_idx) + "-"},
                                         {"kind", inferred},
                                         {"at", node_at},
                                         {"expression", node.expression},
                                         {"source", src.empty() ? node.expression : src}});
                                }
                            } else {
                                const std::string src =
                                    trimmed_source_line(group.file, group.line_no);
                                entry["decision_path"].push_back(
                                    {{"marker", "-1-"},
                                     {"kind", infer_branch_kind(src)},
                                     {"at", at},
                                     {"expression", group.expression},
                                     {"source", src.empty() ? group.expression : src}});
                            }
                        }
                        auto format_branch_condition =
                            [&](const UcapiBackend::DecisionArm& arm) -> std::string {
                            if (arm.decision_values.empty()) return std::string();
                            std::string out;
                            for (std::size_t idx = 0; idx < arm.decision_values.size();
                                 ++idx) {
                                const std::string& val = arm.decision_values[idx];
                                if (val.empty() || val == "-") continue;
                                std::string lhs;
                                if (idx < group.decision_nodes.size() &&
                                    !group.decision_nodes[idx].expression.empty()) {
                                    lhs = group.decision_nodes[idx].expression;
                                } else {
                                    lhs = "-" + std::to_string(idx + 1) + "-";
                                }
                                if (!out.empty()) out += ", ";
                                out += lhs + "=" + val;
                            }
                            return out;
                        };
                        nlohmann::json terms = nlohmann::json::array();
                        nlohmann::json uncovered = nlohmann::json::array();
                        for (const auto& arm : group.arms) {
                            if (std::string(metric) == "branch") {
                                const std::string arm_file =
                                    arm.file.empty() ? group.file : arm.file;
                                const std::string arm_src =
                                    trimmed_source_line(arm_file, arm.line_no);
                                const std::string branch_cond =
                                    format_branch_condition(arm);
                                std::string arm_expr;
                                if (!branch_cond.empty() && !arm_src.empty()) {
                                    arm_expr = branch_cond + " | " + arm_src;
                                } else if (!branch_cond.empty()) {
                                    arm_expr = branch_cond;
                                } else if (!arm_src.empty()) {
                                    arm_expr = arm_src;
                                } else {
                                    arm_expr = (!arm.expression.empty() &&
                                                arm.expression != arm.pattern)
                                                   ? arm.expression
                                                   : (group.expression + " [" +
                                                      arm.pattern + "]");
                                }
                                nlohmann::json term_obj = {
                                    {"marker", arm.pattern},
                                    {"expression", arm_expr},
                                };
                                if (!arm.decision_values.empty()) {
                                    term_obj["decision_values"] =
                                        arm.decision_values;
                                }
                                if (!arm_file.empty() && arm.line_no > 0) {
                                    term_obj["at"] =
                                        arm_file + ":" + std::to_string(arm.line_no);
                                }
                                terms.push_back(std::move(term_obj));
                            } else {
                                terms.push_back({{"marker", arm.pattern},
                                                 {"expression", arm.expression}});
                            }
                        }
                        // Emit the arms that are genuinely uncovered first;
                        // anything left is a leaf deeper in the subtree that
                        // has no matching cross arm.
                        long arm_gaps = 0;
                        for (const auto& arm : group.arms) {
                            const long missing_arms =
                                arm.coverable > arm.covered
                                    ? arm.coverable - arm.covered
                                    : 0;
                            const std::string arm_file =
                                arm.file.empty() ? group.file : arm.file;
                            const std::string arm_at =
                                (!arm_file.empty() && arm.line_no > 0)
                                    ? (arm_file + ":" + std::to_string(arm.line_no))
                                    : std::string();
                            const std::string branch_cond =
                                std::string(metric) == "branch"
                                    ? format_branch_condition(arm)
                                    : std::string();
                            for (long k = 0; k < missing_arms; ++k) {
                                ++covered_object_gaps;
                                ++arm_gaps;
                                char gap_id[16];
                                std::snprintf(gap_id, sizeof gap_id, "%c%04d",
                                              std::string(metric) == "condition" ? 'C' : 'B',
                                              covered_object_gaps);
                                nlohmann::json u = {{"gap_id", gap_id},
                                                    {"values", arm.pattern},
                                                    {"status", "not_covered"}};
                                if (!arm.decision_values.empty()) {
                                    u["decision_values"] = arm.decision_values;
                                }
                                if (!branch_cond.empty()) {
                                    u["branch_condition"] = branch_cond;
                                }
                                if (!arm_at.empty()) u["at"] = arm_at;
                                attach_row_locator(u, gap_id);
                                uncovered.push_back(std::move(u));
                            }
                        }
                        for (long k = arm_gaps; k < group.missing_gaps; ++k) {
                            ++covered_object_gaps;
                            char gap_id[16];
                            std::snprintf(gap_id, sizeof gap_id, "%c%04d",
                                          std::string(metric) == "condition" ? 'C' : 'B',
                                          covered_object_gaps);
                            nlohmann::json u = {{"gap_id", gap_id},
                                                {"values", std::string()},
                                                {"status", "unattributed"}};
                            attach_row_locator(u, gap_id);
                            uncovered.push_back(std::move(u));
                        }
                        entry["terms"] = terms;
                        entry["uncovered"] = uncovered;
                        groups.push_back(entry);
                    }
                    const long missing_total =
                        coverage["missing"].get<long>();
                    if (std::string(metric) == "condition") {
                        payload["schema"] = "xcov.code_coverage.condition.v2";
                        payload["condition_group_count"] = groups.size();
                        payload["coverage_object_gap_count"] = missing_total;
                        payload["unattributed_gap_count"] =
                            missing_total - covered_object_gaps;
                        payload["condition_groups"] = groups;
                    } else {
                        payload["schema"] = "xcov.code_coverage.branch.v2";
                        payload["decision_group_count"] = groups.size();
                        payload["coverage_object_gap_count"] = missing_total;
                        payload["unattributed_gap_count"] =
                            missing_total - covered_object_gaps;
                        payload["decision_groups"] = groups;
                    }
                    nlohmann::json leftover = nlohmann::json::array();
                    for (const auto& r : rows) {
                        if (!grouped_gap_ids.count(r.value("gap_id", std::string()))) {
                            leftover.push_back(r);
                        }
                    }
                    if (!leftover.empty()) payload["gaps"] = leftover;
                } else {
                    if (std::string(metric) == "toggle") {
                        payload["schema"] = "xcov.code_coverage.toggle.v2";
                    } else if (std::string(metric) == "fsm") {
                        payload["schema"] = "xcov.code_coverage.fsm.v2";
                        std::size_t state_gaps = 0;
                        std::size_t transition_gaps = 0;
                        for (const auto& r : rows) {
                            if (r.value("object_kind", std::string()) == "state") {
                                ++state_gaps;
                            } else {
                                ++transition_gaps;
                            }
                        }
                        payload["state_gap_count"] = state_gaps;
                        payload["transition_gap_count"] = transition_gaps;
                        payload["coverage_metric_unit"] = "transitions";
                    }
                    payload["gaps"] = rows;
                }
                write_file(dir + "/" + name, payload.dump() + "\n");
                std::ostringstream mx;
                const std::string metric_str(metric);
                mx << "@xcov.code_coverage." << metric_str << ".v2\n"
                   << "scope: " << scope_name << "\n"
                   << "coverage: covered=" << coverage["covered"].get<long>()
                   << " coverable=" << coverage["coverable"].get<long>()
                   << " missing=" << coverage["missing"].get<long>()
                   << " pct=" << (coverage["pct"].is_null() ? std::string("null") : coverage["pct"].dump()) << "\n"
                   << "gap_count: " << rows.size() << "\n";
                if (metric_str == "fsm") {
                    mx << "state_gap_count: "
                       << payload.value("state_gap_count", std::size_t(0))
                       << "  transition_gap_count: "
                       << payload.value("transition_gap_count", std::size_t(0))
                       << "  (coverage counts transitions)\n";
                }
                if (metric_str == "line" && !line_groups.empty()) {
                    mx << "\nline_groups:\n";
                    for (const auto& grp : line_groups) {
                        const auto& ctx = grp.at("context");
                        mx << "- group_id: " << grp.value("group_id", std::string())
                           << " (" << ctx.value("kind", std::string()) << " "
                           << ctx.value("at", std::string()) << " "
                           << ctx.value("covered", 0L) << "/" << ctx.value("coverable", 0L) << ")\n";
                        for (const auto& u : grp.at("uncovered")) {
                            mx << "  " << u.value("gap_id", std::string()) << "  "
                               << u.value("at", std::string()) << "  "
                               << u.value("statement", std::string()) << "\n";
                        }
                    }
                } else if (metric_str == "condition" && payload.contains("condition_groups") &&
                           !payload.at("condition_groups").empty()) {
                    mx << "\ncondition_groups:\n";
                    for (const auto& grp : payload.at("condition_groups")) {
                        const auto& cond = grp.at("condition");
                        mx << "- group_id: " << grp.value("group_id", std::string())
                           << "  at=" << cond.value("at", std::string())
                           << "  expr=" << cond.value("expression", std::string()) << "\n";
                        for (const auto& t : grp.at("terms")) {
                            mx << "  term " << t.value("marker", std::string()) << ": "
                               << t.value("expression", std::string()) << "\n";
                        }
                        for (const auto& u : grp.at("uncovered")) {
                            mx << "  " << u.value("gap_id", std::string()) << "  "
                               << u.value("values", std::string()) << "  "
                               << u.value("status", std::string()) << "\n";
                        }
                    }
                } else if (metric_str == "branch" && payload.contains("decision_groups") &&
                           !payload.at("decision_groups").empty()) {
                    mx << "\ndecision_groups:\n";
                    for (const auto& grp : payload.at("decision_groups")) {
                        mx << "- group_id: " << grp.value("group_id", std::string()) << "\n";
                        for (const auto& dp : grp.at("decision_path")) {
                            const std::string expr = dp.value("expression", std::string());
                            const std::string src = dp.value("source", std::string());
                            mx << "  path " << dp.value("marker", std::string()) << " "
                               << dp.value("kind", std::string("branch")) << " "
                               << dp.value("at", std::string()) << " " << expr;
                            if (!src.empty() && src != expr) mx << "  | " << src;
                            mx << "\n";
                        }
                        if (grp.contains("terms") && grp.at("terms").is_array()) {
                            for (const auto& t : grp.at("terms")) {
                                mx << "  term " << t.value("marker", std::string());
                                const std::string tat = t.value("at", std::string());
                                if (!tat.empty()) mx << " (" << tat << ")";
                                mx << ": " << t.value("expression", std::string()) << "\n";
                            }
                        }
                        for (const auto& u : grp.at("uncovered")) {
                            mx << "  " << u.value("gap_id", std::string()) << "  "
                               << u.value("values", std::string()) << "  "
                               << u.value("status", std::string());
                            const std::string cond =
                                u.value("branch_condition", std::string());
                            if (!cond.empty()) mx << "  [" << cond << "]";
                            const std::string uat = u.value("at", std::string());
                            if (!uat.empty()) mx << "  at=" << uat;
                            mx << "\n";
                        }
                    }
                } else if (!rows.empty()) {
                    mx << "\ngaps:\n";
                    for (const auto& row : rows) {
                        mx << "  " << row.value("gap_id", std::string());
                        if (row.contains("object_kind") && row.at("object_kind").is_string()) {
                            mx << "  " << row.at("object_kind").get<std::string>();
                        }
                        mx << "  " << row.value("object", row.value("name", std::string()));
                        if (row.contains("missing_edges") && row.at("missing_edges").is_array()) {
                            mx << "  missing=";
                            bool first_edge = true;
                            for (const auto& edge : row.at("missing_edges")) {
                                if (!first_edge) mx << ",";
                                mx << edge.get<std::string>();
                                first_edge = false;
                            }
                        }
                        if (row.contains("evidence") && row.at("evidence").is_object()) {
                            const auto& ev = row.at("evidence");
                            const std::string f = ev.value("file", std::string());
                            const int ln = ev.value("line", 0);
                            if (!f.empty()) {
                                mx << "  at=" << f;
                                if (ln > 0) mx << ":" << ln;
                            }
                        }
                        mx << "\n";
                    }
                }
                write_file(dir + "/" + metric_str + ".xout", mx.str());
                metrics_meta.push_back(metric);
            }
            auto scope_nav_metrics = [](const ScopeInfo& info) {
                nlohmann::json m = nlohmann::json::object();
                for (const char* key : {"line", "toggle", "branch", "condition", "fsm"}) {
                    const MetricKind mk = metric_from_key(key);
                    auto it = info.deep_metrics.find(mk);
                    if (it == info.deep_metrics.end() || it->second.coverable <= 0) {
                        continue;
                    }
                    const auto& agg = it->second;
                    m[key] = {
                        {"covered", agg.covered},
                        {"coverable", agg.coverable},
                        {"missing", agg.missing()},
                        {"pct", py_round(agg.pct(), 2)},
                    };
                }
                return m;
            };
            nlohmann::json nav_children = nlohmann::json::array();
            for (const ScopeInfo* child : sess.backend->children(scope_name)) {
                if (child == nullptr) continue;
                nav_children.push_back({
                    {"scope", child->full_name},
                    {"metrics", scope_nav_metrics(*child)},
                });
            }
            nlohmann::json nav_json = {
                {"schema", "xcov.code_coverage.navigation.v1"},
                {"scope", scope_name},
                {"selected", scope_nav_metrics(*scope)},
                {"children", nav_children},
            };
            write_file(dir + "/navigation.json", nav_json.dump() + "\n");
            std::ostringstream nx;
            nx << "@xcov.code_coverage.navigation.v1\n"
               << "scope: " << scope_name << "\n\nselected:\n";
            for (auto it = nav_json["selected"].begin(); it != nav_json["selected"].end(); ++it) {
                const auto& r = it.value();
                nx << "  " << it.key() << ": " << r["covered"].get<long>() << "/"
                   << r["coverable"].get<long>() << " (" << r["pct"].dump() << "%)\n";
            }
            if (!nav_children.empty()) {
                nx << "\nchildren:\n";
                for (const auto& ch : nav_children) {
                    nx << "- scope: " << ch.value("scope", std::string()) << "\n";
                    for (auto it = ch.at("metrics").begin(); it != ch.at("metrics").end(); ++it) {
                        const auto& r = it.value();
                        nx << "  " << it.key() << ": " << r["covered"].get<long>() << "/"
                           << r["coverable"].get<long>() << " (" << r["pct"].dump() << "%)\n";
                    }
                }
            }
            write_file(dir + "/navigation.xout", nx.str());
            items.push_back(
                {{"scope", scope_name},
                 {"directory", dir},
                 {"metrics", metrics_meta}});
        }
        ensure_directory(raw_path + "/raw");
        write_file(raw_path + "/raw/modinfo.urg.txt", raw_text);
        nlohmann::json summary_json =
            completeness_summary(items.size(), items.size());
        summary_json["session_id"] = sess.session_id;
        summary_json["output_dir"] = raw_path;
        summary_json["output_mode"] = "file";
        return ok_response(req, summary_json, {{"items", items}});
    }
    if (action == "export.functional_coverage") {
        const std::string export_scope =
            args.value("scope", std::string());
        const auto gaps = sess.backend->functional_gaps_for_scope(export_scope);
        nlohmann::json rows = nlohmann::json::array();
        int index = 0;
        for (const auto& gap : gaps) {
            ++index;
            char id[16];
            std::snprintf(id, sizeof id, "FC%04d", index);
            nlohmann::json row = nlohmann::json::object();
            row["gap_id"] = id;
            row["scope"] = gap.scope;
            row["kind"] = "npiCovCoverBin";
            row["full_name"] = gap.full_name;
            row["covergroup"] = gap.covergroup;
            if (!gap.coverpoint.empty()) row["coverpoint"] = gap.coverpoint;
            if (!gap.cross.empty()) row["cross"] = gap.cross;
            row["bin"] = gap.bin;
            row["count"] = 0;
            rows.push_back(row);
        }
        const std::string raw_text_path = raw_path + "/functional.txt";
        const std::string markdown_path = raw_path + "/functional.md";
        std::string raw_text = "# xcov functional gaps\n";
        std::string markdown = "# Functional gaps\n\n| gap_id | covergroup | coverpoint | cross | bin |\n|---|---|---|---|---|\n";
        for (const auto& gap : rows) {
            const std::string coverpoint =
                gap.contains("coverpoint") && gap["coverpoint"].is_string()
                    ? gap["coverpoint"].get<std::string>()
                    : std::string();
            const std::string cross =
                gap.contains("cross") && gap["cross"].is_string()
                    ? gap["cross"].get<std::string>()
                    : std::string();
            raw_text += gap.value("full_name", std::string()) + "\n";
            markdown += "| " + gap.value("gap_id", std::string()) + " | " +
                        gap.value("covergroup", std::string()) + " | " +
                        coverpoint + " | " + cross + " | " +
                        gap.value("bin", std::string()) + " |\n";
        }
        write_file(raw_text_path, raw_text);
        write_file(markdown_path, markdown);
        const std::string json_path = raw_path + "/functional.json";
        const std::string xout_path = raw_path + "/functional.xout";
        nlohmann::json payload = {
            {"artifact_format", "xcov_functional_gaps.v1"},
            {"metric", "functional"},
            {"exclusion_locator",
             {{"vdb", sess.vdb}, {"version", "xcov.urg_semantic.v1"}}},
            {"source_files", nlohmann::json::array()},
            {"gap_count", rows.size()},
            {"gaps", rows},
        };
        write_file(json_path, payload.dump() + "\n");
        std::ostringstream fx;
        fx << "@xcov.export.functional_coverage.v1\n\ngap_count: " << rows.size() << "\n";
        if (!rows.empty()) {
            const std::array<std::string, 6> headers = {
                "gap_id", "scope", "covergroup", "coverpoint", "cross", "bin"};
            std::array<std::size_t, 6> widths{};
            for (std::size_t i = 0; i < headers.size(); ++i) {
                widths[i] = headers[i].size();
            }
            std::vector<std::array<std::string, 6>> table;
            table.reserve(rows.size());
            for (const auto& row : rows) {
                const std::string cp =
                    (row.contains("coverpoint") && row["coverpoint"].is_string() &&
                     !row["coverpoint"].get<std::string>().empty())
                        ? row["coverpoint"].get<std::string>()
                        : "-";
                const std::string cr =
                    (row.contains("cross") && row["cross"].is_string() &&
                     !row["cross"].get<std::string>().empty())
                        ? row["cross"].get<std::string>()
                        : "-";
                std::array<std::string, 6> cells = {
                    row.value("gap_id", std::string()),
                    row.value("scope", std::string()),
                    row.value("covergroup", std::string()),
                    cp,
                    cr,
                    row.value("bin", std::string()),
                };
                for (std::size_t i = 0; i < cells.size(); ++i) {
                    if (cells[i].size() > widths[i]) widths[i] = cells[i].size();
                }
                table.push_back(std::move(cells));
            }
            auto emit_row = [&](const std::array<std::string, 6>& cols) {
                fx << "  ";
                for (std::size_t i = 0; i < cols.size(); ++i) {
                    fx << cols[i];
                    if (i + 1 < cols.size()) {
                        fx << std::string(widths[i] - cols[i].size() + 2, ' ');
                    }
                }
                fx << "\n";
            };
            fx << "\ngaps:\n";
            emit_row(headers);
            for (const auto& cols : table) emit_row(cols);
        }
        write_file(xout_path, fx.str());
        nlohmann::json summary_json = completeness_summary(0, 0, false, true, true, {}, false);
        summary_json["session_id"] = sess.session_id;
        summary_json["scope"] = args.value("scope", nlohmann::json(nullptr));
        summary_json["output_dir"] = raw_path;
        summary_json["output_mode"] = "file";
        return ok_response(
            req, summary_json,
            {{"structured",
              {{"metric", "functional"},
               {"json", json_path},
               {"xout", xout_path},
               {"gap_count", rows.size()}}}});
    }
    throw Error("ACTION_NOT_IMPLEMENTED",
                "this export action is not implemented by the C++ backend yet",
                {{"action", action}});
}

namespace {

std::string make_temp_baseline(const char* prefix);
void remove_temp_baseline(const std::string& path);

void clear_removed_ref_tombstone(
    Session& sess, const ExclusionRecord& record,
    const std::vector<std::string>& affected_full_names = {}) {
    std::set<std::string> affected(affected_full_names.begin(),
                                   affected_full_names.end());
    for (auto it = sess.removed_ref_names.begin();
         it != sess.removed_ref_names.end();) {
        const std::string& locator = it->second;
        const std::size_t first = locator.find('\x1f');
        const std::size_t second =
            first == std::string::npos
                ? std::string::npos
                : locator.find('\x1f', first + 1);
        if (first == std::string::npos || second == std::string::npos) {
            ++it;
            continue;
        }
        const std::string ref_scope = locator.substr(0, first);
        const std::string ref_metric =
            locator.substr(first + 1, second - first - 1);
        const std::string ref_name = locator.substr(second + 1);
        const bool metric_match =
            record.kind == "assertion" ? ref_metric == "assert"
                                       : ref_metric == record.metric;
        bool match = ref_scope == record.scope && metric_match &&
                     (ref_name == record.full_name ||
                      affected.find(ref_name) != affected.end());
        if (!match && !record.name.empty()) {
            const std::string suffix = "." + record.name;
            match = ref_scope == record.scope &&
                    ref_metric == record.metric &&
                    ref_name.size() > suffix.size() &&
                    ref_name.compare(ref_name.size() - suffix.size(),
                                     suffix.size(), suffix) == 0;
        }
        if (match) {
            sess.removed_refs.erase(it->first);
            it = sess.removed_ref_names.erase(it);
        } else {
            ++it;
        }
    }
}

bool ensure_family_baseline(Session& sess) {
    if (!sess.family_baseline.empty()) return true;
    std::string path;
    try {
        path = make_temp_baseline("xcov-family-");
        sess.backend->save_exclusions(path);
        if (!file_exists(path)) {
            remove_temp_baseline(path);
            return false;
        }
    } catch (const Error&) {
        if (!path.empty()) remove_temp_baseline(path);
        return false;
    }
    sess.family_baseline = path;
    return true;
}

bool parse_canonical_line(const std::string& text, int* out);

void check_instance_owner_conflict(const Session& sess,
                                   const std::string& scope,
                                   const std::string& expansion_root,
                                   const std::string& reason) {
    for (const auto& existing : sess.exclusion_records) {
        const ExclusionRecord& previous = existing.second;
        if (previous.target_kind != "instance" || previous.scope != scope) {
            continue;
        }
        if (previous.expansion_root != expansion_root ||
            previous.reason != reason) {
            throw Error("TARGET_OWNERSHIP_CONFLICT",
                        "instance target is already owned by a different "
                        "expansion root or reason",
                        {{"scope", scope},
                         {"existing_reason", previous.reason},
                         {"requested_reason", reason}});
        }
    }
}

std::string assertion_kind_for_record(const Session& sess,
                                       const std::string& full_name) {
    for (const auto& row : sess.backend->assertions()) {
        if (row.full_name != full_name) continue;
        if (row.type == 1) return "cover_property";
        if (row.type == 2) return "cover_sequence";
        return "assertion";
    }
    return "assertion";
}

bool reapply_exclusion_record(Session& sess, const ExclusionRecord& record) {
    if (record.kind == "assertion") {
        return !record.full_name.empty() &&
               sess.backend->exclude_assertion(record.full_name, true,
                                               record.reason);
    }
    if (record.target_kind == "instance") {
        const std::size_t changed =
            sess.backend->exclude_scope(record.scope, false, record.reason);
        const ScopeInfo* target = sess.backend->find_scope(record.scope);
        return changed > 0 || (target != nullptr && target->handle != nullptr);
    }
    if (!record.target_kind.empty()) {
        const std::size_t changed = sess.backend->exclude_functional(
            record.scope, record.covergroup, record.target_kind, record.item,
            record.reason);
        return changed > 0 ||
               sess.backend->functional_target_exists(
                   record.scope, record.covergroup, record.target_kind,
                   record.item);
    }
    if (!record.coverage_ref.empty()) {
        return sess.backend->set_exclusion(record.coverage_ref, true,
                                           record.reason);
    }
    if (record.kind == "code") {
        if (record.metric == "toggle" && !record.bin.empty()) {
            return sess.backend->set_toggle_edge(record.scope, record.name,
                                                 record.bin, true,
                                                 record.reason);
        }
        if (record.metric == "line" && record.name.empty() &&
            !record.line.empty()) {
            int line_no = 0;
            return parse_canonical_line(record.line, &line_no) &&
                   sess.backend->exclude_line(record.scope, line_no,
                                              record.reason,
                                              record.source_file) > 0;
        }
        return sess.backend->exclude_leaf(record.scope, record.metric,
                                          record.name, record.reason);
    }
    return false;
}

bool same_record(const ExclusionRecord& a, const ExclusionRecord& b) {
    return a.kind == b.kind && a.coverage_ref == b.coverage_ref &&
           a.reason == b.reason && a.scope == b.scope &&
           a.metric == b.metric && a.name == b.name &&
           a.full_name == b.full_name && a.target_kind == b.target_kind &&
           a.covergroup == b.covergroup && a.item == b.item &&
           a.bin == b.bin && a.line == b.line &&
           a.source_file == b.source_file &&
           a.expansion_root == b.expansion_root;
}

/// Insert/update one reason record under the canonical key. Returns true when
/// the session metadata actually changed.
bool put_exclusion_record(Session& sess, const ExclusionRecord& record) {
    const std::string key = exclusion_record_key(record);
    auto it = sess.exclusion_records.find(key);
    if (it != sess.exclusion_records.end() && same_record(it->second, record)) {
        return false;
    }
    sess.exclusion_records[key] = record;
    return true;
}

bool erase_exclusion_record_by_ref(Session& sess, const std::string& ref) {
    for (auto it = sess.exclusion_records.begin();
         it != sess.exclusion_records.end();) {
        if (it->second.coverage_ref == ref) {
            it = sess.exclusion_records.erase(it);
            return true;
        }
        ++it;
    }
    return false;
}

/// Locators store the fully-qualified leaf name (see export actions). Derive
/// the short object name and a non-duplicated full_name for CSV output.
void assign_locator_record(const std::string& scope, const std::string& metric,
                           const std::string& locator_name,
                           ExclusionRecord* record) {
    record->scope = scope;
    record->metric = metric;
    const std::string prefix = scope + ".";
    if (locator_name.compare(0, prefix.size(), prefix) == 0) {
        record->full_name = locator_name;
        // Keep the fully qualified name in the CSV object column: the apply
        // path resolves refs by accumulated path and cannot disambiguate a
        // bare leaf name such as a toggle transition.
        record->name = locator_name;
    } else {
        record->full_name = scope.empty() ? locator_name
                                          : scope + "." + locator_name;
        record->name = record->full_name;
    }
}

} // namespace

namespace {

std::string make_temp_baseline(const char* prefix) {
    const char* configured = std::getenv("TMPDIR");
    std::string tmpl = configured != nullptr && *configured != '\0'
                           ? std::string(configured)
                           : std::string(P_tmpdir);
    if (tmpl.empty() || tmpl.back() != '/') tmpl.push_back('/');
    tmpl += prefix;
    tmpl += "XXXXXX";
    std::vector<char> buffer(tmpl.begin(), tmpl.end());
    buffer.push_back('\0');
    char* directory = ::mkdtemp(buffer.data());
    if (directory == nullptr) {
        throw Error("EXCLUSION_BASELINE_FAILED",
                    "cannot create a temporary exclusion baseline directory");
    }
    return std::string(directory) + "/baseline.el";
}

void remove_temp_baseline(const std::string& path) {
    if (path.empty()) return;
    ::unlink(path.c_str());
    const std::size_t slash = path.find_last_of('/');
    if (slash != std::string::npos && slash > 0) {
        ::rmdir(path.substr(0, slash).c_str());
    }
}

struct TempBaselineGuard {
    std::string path;
    explicit TempBaselineGuard(const char* prefix)
        : path(make_temp_baseline(prefix)) {}
    ~TempBaselineGuard() { remove_temp_baseline(path); }
    TempBaselineGuard(const TempBaselineGuard&) = delete;
    TempBaselineGuard& operator=(const TempBaselineGuard&) = delete;
};

}

std::optional<nlohmann::json> find_export_gap(const nlohmann::json& node,
                                               const std::string& gap_id) {
    if (node.is_object()) {
        if (node.contains("gap_id") && node.at("gap_id").is_string() &&
            node.at("gap_id").get<std::string>() == gap_id) {
            return node;
        }
        for (auto it = node.begin(); it != node.end(); ++it) {
            auto found = find_export_gap(*it, gap_id);
            if (found) return found;
        }
    } else if (node.is_array()) {
        for (const auto& child : node) {
            auto found = find_export_gap(child, gap_id);
            if (found) return found;
        }
    }
    return std::nullopt;
}

nlohmann::json Dispatcher::action_exclude(const nlohmann::json& req) {
    Session& sess = session(req);
    const std::string action = req.value("action", std::string());
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    nlohmann::json items = nlohmann::json::array();

    if (action == "exclude.load") {
        const nlohmann::json paths = args.value("paths", nlohmann::json::array());
        TempBaselineGuard baseline_guard("xcov-load-");
        try {
            sess.backend->save_exclusions(baseline_guard.path);
        } catch (const Error& exc) {
            throw Error("EXCLUSION_BASELINE_FAILED",
                        "cannot snapshot the current exclusion state before load",
                        {{"cause_message", exc.message()}});
        }
        const auto baseline_entries = sess.loaded_el_entries;
        const auto baseline_paths = sess.loaded_el_paths;
        try {
            for (const auto& path_value : paths) {
                const std::string path = path_value.get<std::string>();
                // Parse first so a malformed file is rejected before UCAPI
                // mutates the database; the request itself is atomic because
                // any later failure reloads the pre-load baseline.
                const ElDocument document = parse_el(path);
                sess.backend->load_exclusions(path);
                sess.loaded_el_paths.push_back(path);
                for (const auto& entry : document.entries) {
                    ElEntry loaded = entry;
                    loaded.source_path = path;
                    sess.loaded_el_entries.push_back(std::move(loaded));
                }
                items.push_back({{"path", path}, {"status", "loaded"}});
            }
            // Keep explicit removals across loads; they are honored after
            // every family restore.
        } catch (...) {
            sess.backend->unload_exclusions();
            sess.backend->load_exclusions(baseline_guard.path);
            sess.loaded_el_entries = baseline_entries;
            sess.loaded_el_paths = baseline_paths;
            throw;
        }
        return ok_response(req, completeness_summary(items.size(), items.size()),
                           {{"items", items}});
    }
    if (action == "exclude.unload_all") {
        if (!args.value("confirm", false)) {
            throw Error("CONFIRMATION_REQUIRED",
                        "exclude.unload_all requires confirm=true",
                        {{"path", "$.args.confirm"},
                         {"expected", "true"},
                         {"next_actions", nlohmann::json::array(
                             {"Set args.confirm=true to unload all exclusions."})}});
        }
        const std::size_t before = sess.exclusion_records.size();
        sess.backend->unload_exclusions();
        sess.exclusion_records.clear();
        sess.loaded_el_entries.clear();
        sess.loaded_el_paths.clear();
        sess.instance_target_counts.clear();
        sess.removed_refs.clear();
        sess.removed_ref_names.clear();
        if (!sess.family_baseline.empty()) {
            remove_temp_baseline(sess.family_baseline);
            sess.family_baseline.clear();
        }
        // Removing every exclusion also clears the dirty reason set; this
        // mirrors Python clear_exclusions().
        sess.mark_reasons_persisted();
        items.push_back({{"status", "changed"},
                         {"before_count", before},
                         {"after_count", 0}});
        return ok_response(req, completeness_summary(items.size(), items.size()),
                           {{"items", items}});
    }
    const bool adding = action == "exclude.add";
    nlohmann::json refs = args.value("coverage_refs", nlohmann::json::array());
    if (args.contains("exports") && !args.at("exports").is_null()) {
        if (!adding) {
            throw Error("SCHEMA_INVALID",
                        "exports are only valid for exclude.add",
                        {{"path", "$.args.exports"}});
        }
        if (!refs.empty()) {
            throw Error("SCHEMA_INVALID",
                        "refs and exports are mutually exclusive",
                        {{"path", "$.args.coverage_refs"},
                         {"expected", "provide only one of coverage_refs or exports"},
                         {"mutually_exclusive",
                          nlohmann::json::array({"args.coverage_refs", "args.exports"})}});
        }
        nlohmann::json synthesized = nlohmann::json::array();
        for (const auto& export_entry : args.at("exports")) {
            if (!export_entry.is_object()) {
                throw Error("SCHEMA_INVALID", "export entry must be an object",
                            {{"path", "$.args.exports"}});
            }
            const std::string requested_path =
                export_entry.value("path", std::string());
            if (requested_path.empty()) {
                throw Error("SCHEMA_INVALID", "export path is required",
                            {{"path", "$.args.exports"}});
            }
            const std::string path =
                resolve_artifact_path(requested_path, true, "args.exports[].path");
            nlohmann::json payload;
            try {
                payload = nlohmann::json::parse(read_file(path));
            } catch (const std::exception& exc) {
                throw Error("EXCLUSION_EXPORT_PREFLIGHT_FAILED",
                            "cannot parse export artifact",
                            {{"path", path},
                             {"cause_message", exc.what()}});
            }
            const nlohmann::json items =
                export_entry.value("items", nlohmann::json::array());
            if (!items.is_array() || items.empty()) {
                throw Error("SCHEMA_INVALID",
                            "export items must be a non-empty array",
                            {{"path", "$.args.exports.items"}});
            }
            for (const auto& item : items) {
                const std::string gap_id =
                    item.value("gap_id", std::string());
                const std::string reason =
                    item.value("reason", std::string());
                auto found = find_export_gap(payload, gap_id);
                if (!found) {
                    throw Error("EXCLUSION_EXPORT_PREFLIGHT_FAILED",
                                "gap_id was not found in export artifact",
                                {{"path", path}, {"gap_id", gap_id}});
                }
                nlohmann::json row = *found;
                if (!row.contains("scope") && payload.contains("scope")) {
                    row["scope"] = payload.at("scope");
                }
                if (!row.contains("metric") && payload.contains("metric")) {
                    row["metric"] = payload.at("metric");
                }
                if (!row.contains("type")) {
                    row["type"] = coverage_type_for_metric(
                        row.value("metric", std::string()));
                }
                if (!row.contains("name") && row.contains("object")) {
                    row["name"] = row.at("object");
                }
                if (!row.contains("name") && row.contains("bin")) {
                    row["name"] = row.at("bin");
                }
                if (!row.contains("name") && row.contains("full_name") &&
                    row.at("full_name").is_string()) {
                    const std::string& fn =
                        row.at("full_name").get_ref<const std::string&>();
                    const std::size_t dot = fn.rfind('.');
                    row["name"] = dot == std::string::npos ? fn : fn.substr(dot + 1);
                }
                if (!row.contains("full_name") && row.contains("name")) {
                    row["full_name"] = row.at("name");
                }
                if (!row.contains("scope") || !row.contains("metric") ||
                    !row.contains("name")) {
                    throw Error("EXCLUSION_EXPORT_PREFLIGHT_FAILED",
                                "export gap lacks scope/metric/name",
                                {{"path", path}, {"gap_id", gap_id}});
                }
                nlohmann::json normalized = nlohmann::json::object();
                for (const char* key : {"scope", "metric", "type", "full_name",
                                        "name", "object", "missing_edges",
                                        "toggle_bit",
                                        "toggle_transition", "branch",
                                        "branch_bin", "condition",
                                        "condition_bin", "fsm", "assert_kind",
                                        "assert_object", "covergroup",
                                        "coverpoint", "cross", "bin"}) {
                    if (row.contains(key)) normalized[key] = row.at(key);
                }
                const std::string ref = coverage_ref(normalized);
                const std::string scope = normalized.at("scope");
                const std::string metric = normalized.at("metric");
                const std::string name = normalized.at("name");
                sess.backend->register_ref(ref, scope, metric,
                                           normalized.value("full_name", name));
                nlohmann::json synthesized_entry = {
                    {"coverage_ref", ref}, {"reason", reason}};
                if (metric == "toggle" && row.contains("object")) {
                    synthesized_entry["toggle_object"] = row.at("object");
                    if (row.contains("missing_edges") &&
                        row.at("missing_edges").is_array()) {
                        synthesized_entry["toggle_edges"] =
                            row.at("missing_edges");
                        std::vector<std::string> edges;
                        for (const auto& edge : row.at("missing_edges")) {
                            if (edge.is_string()) {
                                edges.push_back(edge.get<std::string>());
                            }
                        }
                        if (!edges.empty() && row.at("object").is_string()) {
                            sess.backend->register_toggle_ref(
                                ref, scope, row.at("object").get<std::string>(),
                                edges);
                        }
                    }
                }
                if (metric == "functional") {
                    for (const char* key : {"covergroup", "coverpoint", "cross"}) {
                        if (row.contains(key) && row.at(key).is_string()) {
                            synthesized_entry[std::string("functional_") + key] =
                                row.at(key);
                        }
                    }
                    if (row.contains("bin") && row.at("bin").is_string()) {
                        synthesized_entry["functional_bin"] = row.at("bin");
                    }
                }
                synthesized.push_back(std::move(synthesized_entry));
            }
        }
        refs = std::move(synthesized);
    }
    if (adding && refs.empty()) {
        throw Error(
            "SCHEMA_INVALID",
            "exclude.add requires at least one coverage_ref or exports item",
            {{"path", "$.args.coverage_refs"},
             {"expected", "non-empty coverage_refs or exports"},
             {"required_any_of",
              nlohmann::json::array({"args.coverage_refs", "args.exports"})}});
    }
    if (!adding && refs.empty()) {
        throw Error(
            "SCHEMA_INVALID",
            "exclude.remove requires a non-empty coverage_refs array",
            {{"path", "$.args.coverage_refs"},
             {"expected", "non-empty coverage_refs array"}});
    }
    if (args.contains("exports") && !args.at("exports").is_null() &&
        args.at("exports").is_array() && args.at("exports").empty() && adding) {
        throw Error(
            "SCHEMA_INVALID",
            "exclude.add exports must contain at least one item",
            {{"path", "$.args.exports"},
             {"expected", "non-empty exports array"}});
    }
    // A refs/exports request is atomic: if any item fails, no earlier item
    // may remain applied and no reason record may leak into CSV/EL export.
    TempBaselineGuard refs_baseline("xcov-refs-");
    const bool refs_atomic = refs.size() > 1;
    if (refs_atomic) {
        try {
            sess.backend->save_exclusions(refs_baseline.path);
        } catch (const Error& exc) {
            throw Error("EXCLUSION_BASELINE_FAILED",
                        "cannot snapshot the current exclusion state",
                        {{"cause_message", exc.message()}});
        }
    }
    const std::map<std::string, ExclusionRecord> refs_baseline_records =
        sess.exclusion_records;
    const auto refs_baseline_removed = sess.removed_refs;
    const auto refs_baseline_removed_names = sess.removed_ref_names;
    bool records_changed = false;
    bool refs_failed = false;
    std::string failed_ref;
    for (const auto& entry : refs) {
        const std::string ref =
            entry.is_string() ? entry.get<std::string>()
                              : entry.value("coverage_ref", std::string());
        nlohmann::json item = nlohmann::json::object();
        item["coverage_ref"] = ref;
        try {
            const std::string reason =
                entry.is_string() ? std::string()
                                  : entry.value("reason", std::string());
            const ExclusionResult res =
                sess.backend->apply_exclusion(ref, adding, reason);
            if (res == ExclusionResult::AlreadyInState) {
                item["status"] = "already_in_state";
                item["error"] = nullptr;
                if (adding) {
                    sess.removed_refs.erase(ref);
                    sess.removed_ref_names.erase(ref);
                }
                if (!adding) {
                    sess.removed_refs.insert(ref);
                    std::string r_scope;
                    std::string r_metric;
                    std::string r_name;
                    if (sess.backend->locator_for_ref(ref, &r_scope, &r_metric,
                                                      &r_name)) {
                        sess.removed_ref_names[ref] =
                            r_scope + "\x1f" + r_metric + "\x1f" + r_name;
                    }
                    records_changed |= erase_exclusion_record_by_ref(sess, ref);
                    items.push_back(item);
                    continue;
                }
                if (adding && !reason.empty()) {
                    ExclusionRecord record;
                    record.coverage_ref = ref;
                    record.reason = reason;
                    std::string locator_scope;
                    std::string locator_metric;
                    std::string locator_name;
                    sess.backend->locator_for_ref(ref, &locator_scope,
                                                  &locator_metric, &locator_name);
                    assign_locator_record(locator_scope, locator_metric,
                                          locator_name, &record);
                    record.kind =
                        record.metric == "assert" ? "assertion" : "code";
                    if (record.kind == "assertion") {
                        record.target_kind = assertion_kind_for_record(
                            sess, record.full_name);
                    }
                    records_changed |= put_exclusion_record(sess, record);
                }
                items.push_back(item);
                continue;
            }
            const bool known = (res != ExclusionResult::NotFound);
            bool applied = (res == ExclusionResult::Changed);
            bool functional_already_in_state = false;
            if (!applied && !known) {
                std::string locator_scope;
                std::string locator_metric;
                std::string locator_name;
                if (sess.backend->locator_for_ref(ref, &locator_scope,
                                                  &locator_metric,
                                                  &locator_name)) {
                    if (locator_metric == "assert") {
                        applied = sess.backend->exclude_assertion(
                            locator_name, adding, reason);
                    } else if (locator_metric == "toggle" &&
                               entry.is_object() &&
                               entry.contains("toggle_object")) {
                        const std::string object =
                            entry.value("toggle_object", std::string());
                        if (entry.contains("toggle_edges")) {
                            for (const auto& edge_value :
                                 entry.at("toggle_edges")) {
                                if (sess.backend->set_toggle_edge(
                                        locator_scope, object,
                                        edge_value.get<std::string>(), adding,
                                        reason)) {
                                    applied = true;
                                }
                            }
                        }
                    } else if (locator_metric == "functional") {
                        std::string covergroup =
                            entry.is_object()
                                ? entry.value("functional_covergroup",
                                              std::string())
                                : std::string();
                        std::string bin =
                            entry.is_object()
                                ? entry.value("functional_bin", std::string())
                                : std::string();
                        std::string coverpoint =
                            entry.is_object()
                                ? entry.value("functional_coverpoint",
                                              std::string())
                                : std::string();
                        std::string cross =
                            entry.is_object()
                                ? entry.value("functional_cross", std::string())
                                : std::string();
                        std::string target_kind;
                        std::string item_str;
                        if (!covergroup.empty()) {
                            target_kind =
                                !bin.empty()
                                    ? "bin"
                                    : !cross.empty()
                                          ? "cross"
                                          : !coverpoint.empty() ? "coverpoint"
                                                                : "covergroup";
                            item_str = !bin.empty()
                                           ? bin
                                           : !cross.empty() ? cross
                                                            : coverpoint;
                            if (!bin.empty() &&
                                (!cross.empty() || !coverpoint.empty())) {
                                item_str = (cross.empty() ? coverpoint : cross) +
                                           "\x1f" + bin;
                            }
                        } else {
                            for (const auto& kv : sess.exclusion_records) {
                                if (kv.second.kind == "functional" &&
                                    kv.second.coverage_ref == ref) {
                                    covergroup = kv.second.covergroup;
                                    target_kind = kv.second.target_kind;
                                    item_str = kv.second.item;
                                    break;
                                }
                            }
                        }
                        if (!covergroup.empty() && !target_kind.empty()) {
                            bool matched_target = false;
                            applied = sess.backend->exclude_functional(
                                          locator_scope, covergroup,
                                          target_kind, item_str, reason,
                                          adding, &matched_target) > 0;
                            if (!applied && matched_target) {
                                functional_already_in_state = true;
                            }
                        }
                    } else if (locator_metric != "functional") {
                        applied = adding
                                      ? sess.backend->exclude_leaf(
                                            locator_scope, locator_metric,
                                            locator_name, reason)
                                      : sess.backend->restore_leaf(
                                            locator_scope, locator_metric,
                                            locator_name);
                    }
                }
            }
            if (adding && (applied || functional_already_in_state)) {
                sess.removed_refs.erase(ref);
                sess.removed_ref_names.erase(ref);
            }
            item["status"] = applied
                                 ? "changed"
                                 : (functional_already_in_state
                                        ? "already_in_state"
                                        : (known ? "failed" : "invalid"));
            item["error"] = nullptr;
            if ((applied || functional_already_in_state) && adding) {
                item["reason"] = reason;
                ExclusionRecord record;
                record.coverage_ref = ref;
                record.reason = reason;
                std::string locator_scope;
                std::string locator_metric;
                std::string locator_name;
                sess.backend->locator_for_ref(ref, &locator_scope,
                                              &locator_metric, &locator_name);
                assign_locator_record(locator_scope, locator_metric,
                                      locator_name, &record);
                if (locator_metric == "functional" && entry.is_object() &&
                    entry.contains("functional_covergroup")) {
                    const std::string covergroup =
                        entry.value("functional_covergroup", std::string());
                    const std::string bin =
                        entry.value("functional_bin", std::string());
                    const std::string coverpoint =
                        entry.value("functional_coverpoint", std::string());
                    const std::string cross =
                        entry.value("functional_cross", std::string());
                    record.kind = "functional";
                    record.covergroup = covergroup;
                    record.bin = bin;
                    record.target_kind =
                        !bin.empty()
                            ? "bin"
                            : (!cross.empty()
                                   ? "cross"
                                   : (!coverpoint.empty() ? "coverpoint"
                                                          : "covergroup"));
                    std::string item_str =
                        !bin.empty() ? bin
                                     : (!cross.empty() ? cross : coverpoint);
                    if (!bin.empty() &&
                        (!cross.empty() || !coverpoint.empty())) {
                        item_str = (cross.empty() ? coverpoint : cross) +
                                   "\x1f" + bin;
                    }
                    record.item = item_str;
                    record.name = !bin.empty()
                                      ? bin
                                      : (item_str.empty() ? covergroup
                                                          : item_str);
                    record.full_name = record.scope.empty()
                                           ? record.name
                                           : (record.scope + "." + record.name);
                } else {
                    record.kind =
                        record.metric == "assert" ? "assertion" : "code";
                    if (record.kind == "assertion") {
                        record.target_kind =
                            assertion_kind_for_record(sess, record.full_name);
                    }
                }
                records_changed |= put_exclusion_record(sess, record);
            } else if (applied || functional_already_in_state) {
                sess.removed_refs.insert(ref);
                std::string r_scope;
                std::string r_metric;
                std::string r_name;
                if (sess.backend->locator_for_ref(ref, &r_scope, &r_metric,
                                                  &r_name)) {
                    sess.removed_ref_names[ref] =
                        r_scope + "\x1f" + r_metric + "\x1f" + r_name;
                }
                records_changed |= erase_exclusion_record_by_ref(sess, ref);
            }
        } catch (const Error& exc) {
            item["status"] = "failed";
            item["error"] = exc.message();
        }
        if (refs_atomic &&
            (item["status"] == "failed" || item["status"] == "invalid")) {
            refs_failed = true;
            if (failed_ref.empty()) {
                failed_ref = item.value("coverage_ref", std::string());
            }
        }
        items.push_back(item);
    }
    if (refs_failed) {
        std::size_t failed_count = 0;
        for (const auto& it_item : items) {
            const std::string st = it_item.value("status", std::string());
            if (st == "failed" || st == "invalid") ++failed_count;
        }
        sess.backend->unload_exclusions();
        try {
            sess.backend->load_exclusions(refs_baseline.path);
        } catch (const Error& exc) {
            throw Error("EXCLUSION_ROLLBACK_FAILED",
                        "batch exclusion failed and baseline could not be restored",
                        {{"cause_message", exc.message()}});
        }
        sess.exclusion_records = refs_baseline_records;
        sess.removed_refs = refs_baseline_removed;
        sess.removed_ref_names = refs_baseline_removed_names;
        throw Error("EXCLUSION_APPLY_FAILED",
                    "every coverage_ref in the batch must resolve; no changes applied",
                    {{"failed_ref", failed_ref},
                     {"failed_count", failed_count > 0 ? failed_count : 1}});
    }
    if (records_changed) sess.mark_reason_mutation();
    return ok_response(req, completeness_summary(items.size(), items.size()),
                       {{"items", items}});
}

nlohmann::json Dispatcher::action_export_exclude(const nlohmann::json& req) {
    Session& sess = session(req);
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const nlohmann::json output = args.value("output", nlohmann::json::object());
    const std::string requested_path = output.value("path", std::string());
    if (requested_path.empty()) {
        throw Error("SCHEMA_INVALID", "output.path is required",
                    {{"path", "$.args.output.path"}});
    }
    const bool allow_absolute = output.value("allow_absolute_path", false);
    const std::string path =
        resolve_artifact_path(requested_path, allow_absolute, "args.output.path");
    const std::size_t slash = path.find_last_of('/');
    if (slash != std::string::npos && slash > 0) {
        ensure_directory(path.substr(0, slash));
    }
    sess.backend->save_exclusions(path);
    // Native UCAPI writes covergroup/coverpoint/cross exclusions with
    // checksums. Only synthesize a fallback coveritem block if a recorded
    // coverpoint/cross item is absent from the native EL text.
    std::string existing;
    if (file_exists(path)) existing = read_file(path);
    std::string functional_el;
    for (const auto& record : sess.exclusion_records) {
        const ExclusionRecord& row = record.second;
        if ((row.target_kind != "coverpoint" && row.target_kind != "cross") ||
            row.covergroup.empty() || row.item.empty()) {
            continue;
        }
        const std::string escaped_item = escape_el_text(row.item);
        if (existing.find("coveritem \"" + escaped_item + "\"") !=
            std::string::npos) {
            continue;
        }
        if (functional_el.empty()) {
            functional_el =
                "//==================================================\n"
                "// This file contains the Excluded objects\n"
                "// Format Version: 2\n"
                "//==================================================\n";
        }
        functional_el += "ANNOTATION: \"" + escape_el_text(row.reason) + "\"\n";
        functional_el += "covergroup " + row.covergroup + "\n";
        functional_el += "\tcoveritem \"" + escaped_item + "\"\n";
    }
    if (!functional_el.empty()) {
        write_file(path, existing + functional_el);
    }
    nlohmann::json summary_json = completeness_summary(0, 0, false, true, true, {}, false);
    summary_json["session_id"] = sess.session_id;
    summary_json["output_path"] = path;
    summary_json["output_mode"] = "file";
    return ok_response(req, summary_json, nlohmann::json::object());
}

namespace {

std::string trim_copy(const std::string& value) {
    std::size_t start = 0;
    std::size_t end = value.size();
    while (start < end &&
           (value[start] == ' ' || value[start] == '\t' ||
            value[start] == '\r' || value[start] == '\n')) {
        ++start;
    }
    while (end > start &&
           (value[end - 1] == ' ' || value[end - 1] == '\t' ||
            value[end - 1] == '\r' || value[end - 1] == '\n')) {
        --end;
    }
    return value.substr(start, end - start);
}

bool parse_canonical_line(const std::string& text, int* out) {
    if (text.empty()) return false;
    std::size_t consumed = 0;
    long parsed = 0;
    try {
        parsed = std::stol(text, &consumed);
    } catch (const std::exception&) {
        return false;
    }
    if (consumed != text.size() || parsed <= 0 ||
        parsed > std::numeric_limits<int>::max() ||
        std::to_string(parsed) != text) {
        return false;
    }
    *out = static_cast<int>(parsed);
    return true;
}

std::string csv_escape(const std::string& value) {
    if (value.find_first_of(",\"\n") == std::string::npos) return value;
    std::string out = "\"";
    for (char ch : value) {
        if (ch == '"') out.push_back('"');
        out.push_back(ch);
    }
    out.push_back('"');
    return out;
}

} // namespace

nlohmann::json Dispatcher::action_csv_export(const nlohmann::json& req) {
    Session& sess = session(req);
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string requested_directory =
        args.value("directory", std::string());
    if (requested_directory.empty()) {
        throw Error("SCHEMA_INVALID", "directory is required",
                    {{"path", "$.args.directory"}});
    }
    const bool allow_absolute = args.value("allow_absolute_path", false);
    const std::string directory =
        resolve_artifact_path(requested_directory, allow_absolute, "args.directory");
    ensure_directory(directory);
    struct CsvKindSpec {
        const char* kind;
        const char* file;
        std::vector<std::string> header;
        std::vector<std::string> identity_fields;
    };
    const std::vector<CsvKindSpec> specs = {
        {"code",
         "code_exclusions.csv",
         {"scope", "metric", "line", "object", "bin", "reason"},
         {"scope", "metric", "line", "object", "bin"}},
        {"functional",
         "functional_exclusions.csv",
         {"scope", "line", "covergroup", "coverpoint", "cross", "bin",
          "reason"},
         {"scope", "line", "covergroup", "coverpoint", "cross", "bin"}},
        {"assertion",
         "assertion_exclusions.csv",
         {"scope", "line", "assertion", "assertion_kind", "reason"},
         {"scope", "line", "assertion", "assertion_kind"}},
        {"container",
         "container_exclusions.csv",
         {"target_kind", "scope", "covergroup", "item", "expansion_root",
          "reason"},
         {"target_kind", "scope", "covergroup", "item", "expansion_root"}},
    };
    auto join_identity = [](const std::vector<std::string>& fields) {
        std::string identity;
        for (const auto& field : fields) {
            identity += field;
            identity.push_back('\x1f');
        }
        return identity;
    };
    auto field_index = [&](const CsvKindSpec& spec, const std::string& name) {
        for (std::size_t index = 0; index < spec.header.size(); ++index) {
            if (spec.header[index] == name) return index;
        }
        return spec.header.size();
    };
    struct OutRow {
        std::string source_file;
        std::vector<std::string> fields;
    };
    std::map<std::string, std::vector<OutRow>> new_rows;
    auto push_row = [&](const std::string& kind, std::string source_file,
                        std::vector<std::string> fields) {
        if (kind != "container" && source_file.empty()) {
            source_file = "unknown";
        }
        new_rows[kind].push_back(OutRow{std::move(source_file),
                                        std::move(fields)});
    };
    for (const auto& item : sess.exclusion_records) {
        const ExclusionRecord& record = item.second;
        if (record.kind == "functional") {
            std::string coverpoint;
            std::string cross;
            if (record.target_kind == "coverpoint") {
                coverpoint = record.item;
            } else if (record.target_kind == "cross") {
                cross = record.item;
            } else if (record.target_kind == "bin") {
                const std::size_t sep = record.item.find('\x1f');
                if (sep != std::string::npos) {
                    const std::string qualifier = record.item.substr(0, sep);
                    const std::string qkind =
                        sess.backend->functional_target_kind(
                            record.scope, record.covergroup, qualifier);
                    if (qkind == "cross") {
                        cross = qualifier;
                    } else {
                        coverpoint = qualifier;
                    }
                }
            }
            push_row("functional", record.source_file,
                     {record.scope, record.line, record.covergroup, coverpoint,
                      cross, record.bin, record.reason});
        } else if (record.kind == "assertion") {
            push_row("assertion", record.source_file,
                     {record.scope, record.line,
                      record.full_name.empty() ? record.name : record.full_name,
                      record.target_kind, record.reason});
        } else if (record.kind == "container") {
            push_row("container", record.source_file,
                     {record.target_kind, record.scope, record.covergroup,
                      record.item,
                      record.target_kind == "instance"
                          ? (record.expansion_root.empty() ? record.scope
                                                           : record.expansion_root)
                          : std::string(),
                      record.reason});

        } else {
            std::string object = record.name;
            std::string bin = record.bin;
            if (record.metric == "toggle" && bin.empty()) {
                const std::string full = record.full_name.empty()
                                             ? record.name
                                             : record.full_name;
                const std::size_t arrow = full.find(" -> ");
                const std::size_t dot =
                    arrow == std::string::npos
                        ? std::string::npos
                        : full.rfind('.', arrow);
                if (dot != std::string::npos) {
                    std::string prefix = full.substr(0, dot);
                    const std::size_t bit = prefix.find('[');
                    if (bit != std::string::npos) prefix.resize(bit);
                    const std::size_t last_dot = prefix.rfind('.');
                    object = last_dot == std::string::npos
                                 ? prefix
                                 : prefix.substr(last_dot + 1);
                    bin = full.substr(dot + 1);
                }
            }
            push_row("code", record.source_file,
                     {record.scope, record.metric, record.line, object,
                      bin, record.reason});
        }
    }
    // ---- loaded native EL rows -------------------------------------------
    // EL v2 has no reason/annotation query API. Everything below comes from
    // the text parser; the backend is consulted only to classify a coveritem
    // as coverpoint vs cross and to resolve an instance path to its
    // covergroup definition.
    struct CovergroupDefinition {
        std::string scope;
        std::string full_name;
    };
    std::vector<CovergroupDefinition> definitions;
    std::set<std::string> definition_full_names;
    for (const auto& entry : sess.loaded_el_entries) {
        if (entry.object_kind != "covergroup" || entry.metric != "functional") {
            continue;
        }
        const std::string full = entry.covergroup;
        if (!definition_full_names.insert(full).second) continue;
        const std::size_t split = full.rfind("::");
        CovergroupDefinition def;
        def.full_name = full;
        def.scope = split == std::string::npos ? std::string()
                                               : full.substr(0, split);
        definitions.push_back(std::move(def));
    }
    auto covergroup_scope = [](const std::string& full, std::string* scope,
                               std::string* name) {
        const std::size_t split = full.rfind("::");
        if (split == std::string::npos) {
            *scope = std::string();
            *name = full;
        } else {
            *scope = full.substr(0, split);
            *name = full.substr(split + 2);
        }
    };
    auto resolve_covergroup = [&](const ElEntry& entry,
                                  std::string* scope_out,
                                  std::string* covergroup_out) {
        std::string scope = entry.scope;
        std::string name;
        if (entry.definition_level) {
            covergroup_scope(entry.covergroup, &scope, &name);
            if (scope.empty()) {
                scope = entry.section_name;
            }
            if (scope.empty() && !entry.item.empty()) {
                for (const auto& other : sess.loaded_el_entries) {
                    if (other.definition_level ||
                        (other.object_kind != "covergroup_instance" &&
                         other.object_kind != "coveritem") ||
                        other.item != entry.item) {
                        continue;
                    }
                    std::string other_scope;
                    std::string other_name;
                    covergroup_scope(other.covergroup, &other_scope,
                                     &other_name);
                    if (!other_scope.empty()) {
                        scope = other_scope;
                        break;
                    }
                }
            }
            *scope_out = scope;
            *covergroup_out = entry.covergroup;
            return;
        }
        std::string instance_name;
        covergroup_scope(entry.covergroup, &scope, &instance_name);
        if (scope.empty()) scope = entry.section_name;
        std::vector<std::string> candidates;
        for (const auto& def : definitions) {
            if (def.scope == scope || def.scope.empty()) {
                candidates.push_back(def.full_name);
            }
        }
        if (candidates.empty()) {
            for (const auto& group : sess.backend->functional_groups()) {
                std::string g_scope;
                std::string g_name;
                covergroup_scope(group.full_name, &g_scope, &g_name);
                if (!scope.empty() && g_scope != scope) continue;
                if (!entry.item.empty() &&
                    !sess.backend->functional_target_exists(
                        scope, group.full_name, "coverpoint", entry.item)) {
                    continue;
                }
                candidates.push_back(group.full_name);
            }
        }
        *scope_out = scope;
        *covergroup_out =
            candidates.size() == 1 ? candidates.front() : instance_name;
    };
    std::map<std::string, std::string> functional_kind_cache;
    std::set<std::string> functional_seen;
    auto functional_kind = [&](const std::string& scope,
                               const std::string& covergroup,
                               const std::string& item) {
        const std::string key =
            scope + "\x1f" + covergroup + "\x1f" + item;
        auto cached = functional_kind_cache.find(key);
        if (cached != functional_kind_cache.end()) return cached->second;
        std::string kind = sess.backend->functional_target_kind(
            scope, covergroup, item);
        if (kind.empty()) {
            std::string ignored_scope;
            std::string short_name;
            covergroup_scope(covergroup, &ignored_scope, &short_name);
            if (short_name != covergroup) {
                kind = sess.backend->functional_target_kind(
                    scope, short_name, item);
            }
        }
        if (kind.empty()) kind = "coverpoint";
        functional_kind_cache.emplace(key, kind);
        return kind;
    };
    std::size_t loaded_missing_reason = 0;
    for (const auto& entry : sess.loaded_el_entries) {
        if (entry.reason_required && entry.annotation.empty()) {
            ++loaded_missing_reason;
        }
        if (entry.structural_header || entry.annotation.empty()) continue;
        if (entry.metric == "container") {
            std::string scope = entry.scope;
            std::string covergroup;
            if (entry.target_kind != "instance") {
                std::string ignored;
                resolve_covergroup(entry, &scope, &covergroup);
            }
            const std::string expansion =
                entry.target_kind == "instance"
                    ? (entry.expansion_root.empty() ? scope
                                                    : entry.expansion_root)
                    : std::string();
            push_row("container", "",
                     {entry.target_kind, scope, covergroup, entry.item,
                      expansion, entry.annotation});
            continue;
        }
        if (entry.metric == "assert") {
            std::string full_name = entry.assertion_name;
            if (full_name.find('.') == std::string::npos &&
                !entry.section_name.empty()) {
                full_name = entry.section_name + "." + full_name;
            }
            std::string kind = lower_copy(entry.assertion_kind);
            if (kind == "cover property") kind = "cover_property";
            else if (kind == "cover sequence") kind = "cover_sequence";
            else if (kind != "assertion" && kind != "cover_property" &&
                     kind != "cover_sequence") {
                kind = "assertion";
            }
            push_row("assertion", "",
                     {entry.section_name, "", full_name, kind,
                      entry.annotation});
            continue;
        }
        if (entry.metric == "functional") {
            std::string scope;
            std::string covergroup;
            resolve_covergroup(entry, &scope, &covergroup);
            const std::string item = entry.item;
            const std::string kind = functional_kind(scope, covergroup, item);
            const std::string key = scope + "\x1f" + covergroup + "\x1f" +
                                    (kind == "cross" ? std::string() : item) +
                                    "\x1f" +
                                    (kind == "cross" ? item : std::string()) +
                                    "\x1f" + entry.bin;
            if (!functional_seen.insert(key).second) continue;
            push_row("functional", "",
                     {scope, "", covergroup,
                      kind == "coverpoint" ? item : std::string(),
                      kind == "cross" ? item : std::string(), entry.bin,
                      entry.annotation});
            continue;
        }
        if (entry.metric.empty()) continue;
        push_row("code", entry.source_path,
                 {entry.section_name, entry.metric, "", entry.object,
                  entry.bin, entry.annotation});
    }

    std::size_t added_rows = 0;
    std::size_t unexportable = 0;
    for (const auto& item : sess.exclusion_records) {
        const ExclusionRecord& record = item.second;
        const bool empty_target =
            (record.kind == "code" && record.name.empty() && record.line.empty()) ||
            (record.kind == "container" && record.target_kind.empty()) ||
            (record.kind == "functional" && record.covergroup.empty() &&
             record.item.empty()) ||
            (record.kind == "assertion" && record.full_name.empty());
        if (empty_target) ++unexportable;
    }

    // Build every output in memory first so a reason conflict leaves all four
    // files untouched (Python contract).
    auto render_fields = [](const std::vector<std::string>& fields) {
        std::string line;
        for (std::size_t index = 0; index < fields.size(); ++index) {
            if (index > 0) line.push_back(',');
            line += csv_escape(fields[index]);
        }
        line.push_back('\n');
        return line;
    };
    std::vector<std::pair<std::string, std::string>> outputs;
    std::vector<nlohmann::json> items;
    for (const auto& spec : specs) {
        const std::string target = directory + "/" + spec.file;
        std::map<std::string, std::string> identity_reason;
        std::vector<OutRow> existing_rows;
        if (file_exists(target)) {
            try {
                const CsvDocument existing = parse_csv(target);
                if (existing.header != spec.header) {
                    throw Error("EXCLUSION_CSV_INVALID",
                                "existing exclusion CSV header does not match "
                                "the current contract",
                                {{"path", target}});
                }
                for (const auto& row : existing.rows) {
                    if (row.fields.size() != spec.header.size()) {
                        throw Error("EXCLUSION_CSV_INVALID",
                                    "existing exclusion CSV row has the wrong "
                                    "field count",
                                    {{"path", target},
                                     {"line", row.line_number}});
                    }
                    std::vector<std::string> identity_values;
                    identity_values.push_back(row.source_file);
                    for (const auto& column : spec.identity_fields) {
                        identity_values.push_back(row.value(column));
                    }
                    const std::string identity = join_identity(identity_values);
                    const std::string reason =
                        row.value("reason");
                    auto seen = identity_reason.find(identity);
                    if (seen != identity_reason.end()) {
                        if (seen->second != reason) {
                            throw Error(
                                "EXCLUSION_REASON_CONFLICT",
                                "CSV already holds a different reason for the "
                                "same exclusion identity",
                                {{"existing_reason", seen->second},
                                 {"requested_reason", reason}});
                        }
                        continue;
                    }
                    identity_reason.emplace(identity, reason);
                    existing_rows.push_back(
                        OutRow{row.source_file, row.fields});
                }
            } catch (const Error& exc) {
                if (exc.code() != "CSV_INVALID") throw;
            }
        }
        std::vector<OutRow> added;
        for (const auto& row : new_rows[spec.kind]) {
            std::vector<std::string> identity_values;
            identity_values.push_back(row.source_file);
            for (const auto& column : spec.identity_fields) {
                identity_values.push_back(
                    row.fields[field_index(spec, column)]);
            }
            const std::string identity = join_identity(identity_values);
            const std::string reason =
                row.fields[field_index(spec, "reason")];
            auto seen = identity_reason.find(identity);
            if (seen != identity_reason.end()) {
                if (seen->second != reason) {
                    throw Error(
                        "EXCLUSION_REASON_CONFLICT",
                        "export would write two different reasons for the same "
                        "exclusion identity",
                        {{"existing_reason", seen->second},
                         {"requested_reason", reason}});
                }
                continue;
            }
            identity_reason.emplace(identity, reason);
            added.push_back(row);
        }

        std::string content;
        content += "# schema_version=xcov-" + std::string(spec.kind) +
                   "-exclusions.v1\n";
        content += "# coverage_kind=" + std::string(spec.kind) + "\n";
        for (std::size_t index = 0; index < spec.header.size(); ++index) {
            if (index > 0) content.push_back(',');
            content += spec.header[index];
        }
        content.push_back('\n');

        std::map<std::string, std::vector<const OutRow*>> groups;
        for (const auto& row : existing_rows) {
            groups[row.source_file].push_back(&row);
        }
        for (const auto& row : added) {
            groups[row.source_file].push_back(&row);
        }
        if (std::string(spec.kind) != "container") {
            auto ungrouped = groups.find(std::string());
            if (ungrouped != groups.end()) {
                auto& merged = groups["unknown"];
                merged.insert(merged.end(), ungrouped->second.begin(),
                              ungrouped->second.end());
                groups.erase(ungrouped);
            }
        }
        auto group_rows = groups.find(std::string());
        if (group_rows != groups.end()) {
            for (const OutRow* row : group_rows->second) {
                content += render_fields(row->fields);
            }
        }
        std::size_t group_count = groups.empty() ? 0 : groups.size();
        for (const auto& group : groups) {
            if (group.first.empty()) continue;
            content.push_back('\n');
            content += "# source_file=" + group.first + "\n";
            for (const OutRow* row : group.second) {
                content += render_fields(row->fields);
            }
        }
        outputs.emplace_back(target, std::move(content));
        added_rows += added.size();
        items.push_back({{"coverage_kind", spec.kind},
                         {"path", target},
                         {"status", "published"},
                         {"group_count", group_count},
                         {"record_count", existing_rows.size() +
                                              added.size()}});
    }
    for (const auto& output : outputs) write_file(output.first, output.second);
    sess.mark_reasons_persisted();
    nlohmann::json summary_json =
        completeness_summary(items.size(), items.size());
    summary_json["exported_session_record_count"] = sess.exclusion_records.size();
    summary_json["added_record_count"] = added_rows;
    summary_json["unexportable_session_record_count"] = unexportable;
    summary_json["el_reason_unknown"] = loaded_missing_reason > 0;
    return ok_response(req, summary_json, {{"items", items}});
}

namespace {

struct CsvInputSpec {
    const char* kind;
    const char* file;
    std::vector<std::string> header;
};

const std::vector<CsvInputSpec>& csv_input_specs() {
    static const std::vector<CsvInputSpec> specs = {
        {"code",
         "code_exclusions.csv",
         {"scope", "metric", "line", "object", "bin", "reason"}},
        {"functional",
         "functional_exclusions.csv",
         {"scope", "line", "covergroup", "coverpoint", "cross", "bin",
          "reason"}},
        {"assertion",
         "assertion_exclusions.csv",
         {"scope", "line", "assertion", "assertion_kind", "reason"}},
        {"container",
         "container_exclusions.csv",
         {"target_kind", "scope", "covergroup", "item", "expansion_root",
          "reason"}},
    };
    return specs;
}

bool is_directory_path(const std::string& path) {
    struct stat info;
    return ::stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

/// Parse and validate the four exclusion CSVs before any state mutation.
/// Missing code/functional/assertion files fail closed (container optional,
/// matching the Python reference); headers, schema versions and field counts
/// must match the closed contract.
std::map<std::string, CsvDocument> load_validated_csv_directory(
    const std::string& directory, bool require_all = true) {
    if (!is_directory_path(directory)) {
        throw Error("EXCLUSION_CSV_NOT_FOUND",
                    "exclusion CSV directory does not exist",
                    {{"path", directory}});
    }
    std::map<std::string, CsvDocument> documents;
    for (const auto& spec : csv_input_specs()) {
        const std::string path = directory + "/" + spec.file;
        if (!file_exists(path)) {
            if (!require_all || std::string(spec.kind) == "container") continue;
            throw Error("EXCLUSION_CSV_NOT_FOUND",
                        "required exclusion CSV does not exist",
                        {{"path", path}, {"coverage_kind", spec.kind}});
        }
        CsvDocument document = parse_csv(path);
        if (document.header != spec.header) {
            throw Error("EXCLUSION_CSV_INVALID",
                        "exclusion CSV header does not match the contract",
                        {{"path", path}, {"coverage_kind", spec.kind}});
        }
        const std::string expected_schema =
            "xcov-" + std::string(spec.kind) + "-exclusions.v1";
        if (document.schema_version != expected_schema ||
            document.coverage_kind != spec.kind) {
            throw Error("EXCLUSION_CSV_INVALID",
                        "exclusion CSV metadata does not match its file kind",
                        {{"path", path}, {"coverage_kind", spec.kind}});
        }
        auto fail_row = [&](const CsvRow& row, const std::string& message) {
            throw Error("EXCLUSION_CSV_INVALID", message,
                        {{"path", path},
                         {"line", row.line_number},
                         {"coverage_kind", spec.kind}});
        };
        for (const auto& row : document.rows) {
            if (row.fields.size() != spec.header.size()) {
                fail_row(row, "exclusion CSV row has the wrong field count");
            }
            if (trim_copy(row.value("scope")).empty()) {
                fail_row(row, "scope is required");
            }
            if (trim_copy(row.value("reason")).empty()) {
                fail_row(row, "reason is required");
            }
            const std::string kind_name(spec.kind);
            if (kind_name == "container") {
                static const std::set<std::string> kTargetKinds = {
                    "instance", "covergroup", "coverpoint", "cross"};
                const std::string target_kind = row.value("target_kind");
                if (kTargetKinds.find(target_kind) == kTargetKinds.end()) {
                    fail_row(row, "target_kind is not supported");
                }
                const std::string covergroup = trim_copy(row.value("covergroup"));
                const std::string item = trim_copy(row.value("item"));
                const std::string root = trim_copy(row.value("expansion_root"));
                if (target_kind == "instance") {
                    if (!covergroup.empty() || !item.empty()) {
                        fail_row(row, "instance requires empty covergroup and item");
                    }
                    if (root.empty()) {
                        fail_row(row, "instance requires expansion_root");
                    }
                } else {
                    if (covergroup.empty()) {
                        fail_row(row, "container item requires covergroup");
                    }
                    if (!root.empty()) {
                        fail_row(row, "non-instance container requires empty "
                                      "expansion_root");
                    }
                    if (target_kind == "covergroup" && !item.empty()) {
                        fail_row(row, "covergroup requires empty item");
                    }
                    if ((target_kind == "coverpoint" || target_kind == "cross") &&
                        item.empty()) {
                        fail_row(row, "coverpoint/cross requires item");
                    }
                }
            } else if (kind_name == "functional") {
                if (trim_copy(row.value("covergroup")).empty()) {
                    fail_row(row, "functional exclusion requires covergroup");
                }
                const bool coverpoint = !trim_copy(row.value("coverpoint")).empty();
                const bool cross = !trim_copy(row.value("cross")).empty();
                if (coverpoint && cross) {
                    fail_row(row, "functional exclusion cannot be both coverpoint "
                                  "and cross");
                }
            } else if (kind_name == "assertion") {
                if (trim_copy(row.value("assertion")).empty()) {
                    fail_row(row, "assertion is required");
                }
                static const std::set<std::string> kAssertionKinds = {
                    "assertion", "cover_property", "cover_sequence"};
                if (kAssertionKinds.find(
                        trim_copy(row.value("assertion_kind"))) ==
                    kAssertionKinds.end()) {
                    fail_row(row, "assertion_kind is not supported");
                }
            } else if (kind_name == "code") {
                static const std::set<std::string> kCodeMetrics = {
                    "line", "toggle", "branch", "condition", "fsm"};
                const std::string metric = row.value("metric");
                if (kCodeMetrics.find(metric) == kCodeMetrics.end()) {
                    fail_row(row, "code metric is not supported");
                }
                const std::string object = trim_copy(row.value("object"));
                if (metric == "line") {
                    if (object.empty()) {
                        int parsed_line = 0;
                        if (!parse_canonical_line(row.value("line"),
                                                  &parsed_line)) {
                            fail_row(row, "line requires a canonical positive "
                                          "integer");
                        }
                    }
                } else if (object.empty()) {
                    fail_row(row, metric + " requires object");
                }
            }
        }
        documents.emplace(spec.kind, std::move(document));
    }
    return documents;
}

} // namespace

nlohmann::json Dispatcher::action_csv_compile(const nlohmann::json& req) {
    Session& sess = session(req);
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string requested_directory =
        args.value("directory", std::string());
    const std::string requested_output =
        args.value("output_directory", std::string());
    if (requested_directory.empty()) {
        throw Error("SCHEMA_INVALID", "directory is required",
                    {{"path", "$.args.directory"}});
    }
    const bool allow_absolute = args.value("allow_absolute_path", false);
    const std::string directory =
        resolve_artifact_path(requested_directory, allow_absolute, "args.directory");
    const std::string output_directory =
        resolve_artifact_path(
            requested_output.empty() ? requested_directory : requested_output,
            allow_absolute,
            requested_output.empty() ? "args.directory" : "args.output_directory");
    // Validate every input before creating a baseline or touching any EL.
    const std::map<std::string, CsvDocument> validated_documents =
        load_validated_csv_directory(directory);
    ensure_family_baseline(sess);
    ensure_directory(output_directory);
    // Snapshot the current exclusion state so a failed compile can roll back
    // instead of wiping pre-existing exclusions.
    TempBaselineGuard baseline_guard("xcov-compile-");
    const std::string& baseline_el = baseline_guard.path;
    try {
        sess.backend->save_exclusions(baseline_el);
        if (!file_exists(baseline_el)) {
            throw Error("EXCLUSION_BASELINE_FAILED",
                        "compiled exclusion baseline was not created");
        }
    } catch (const Error& exc) {
        throw Error("EXCLUSION_BASELINE_FAILED",
                    "cannot snapshot the current exclusion state before compile",
                    {{"cause_message", exc.message()}});
    }
    nlohmann::json items = nlohmann::json::array();
    struct KindFile {
        const char* kind;
        const char* file;
    };
    const KindFile kinds[] = {
        {"code", "code_exclusions.csv"},
        {"functional", "functional_exclusions.csv"},
        {"assertion", "assertion_exclusions.csv"},
        {"container", "container_exclusions.csv"},
    };
    const std::map<std::string, ExclusionRecord> baseline_records =
        sess.exclusion_records;
    const std::map<std::string, std::size_t> baseline_target_counts =
        sess.instance_target_counts;
    const auto baseline_removed_refs = sess.removed_refs;
    const auto baseline_removed_names = sess.removed_ref_names;
    auto rollback = [&]() {
        sess.backend->unload_exclusions();
        try {
            sess.backend->load_exclusions(baseline_el);
        } catch (const Error& exc) {
            sess.exclusion_records = baseline_records;
            throw Error("EXCLUSION_ROLLBACK_FAILED",
                        "compile failed and the pre-compile baseline could not "
                        "be restored",
                        {{"cause_message", exc.message()}});
        }
        sess.exclusion_records = baseline_records;
        sess.instance_target_counts = baseline_target_counts;
        sess.removed_refs = baseline_removed_refs;
        sess.removed_ref_names = baseline_removed_names;
    };
    bool records_changed = false;
    std::map<std::string, std::size_t> applied_by_kind;
    std::size_t total_failed = 0;
    try {
    for (const auto& kind : kinds) {
        const std::string path = directory + "/" + kind.file;
        auto document_it = validated_documents.find(kind.kind);
        if (document_it == validated_documents.end()) continue;
        const CsvDocument& document = document_it->second;
        std::size_t applied = 0;
        std::size_t failed = 0;
        for (const auto& row : document.rows) {
            const std::string reason = row.value("reason");
            const std::string kind_name(kind.kind);
            const std::string scope = row.value("scope");
            const std::string line_text = row.value("line");
            if (kind_name == "container" || kind_name == "functional") {
                std::string target_kind = row.value("target_kind");
                std::string item;
                if (kind_name == "container") {
                    // Container CSV owns the explicit target_kind/item columns.
                    item = row.value("item");
                    if (target_kind.empty()) target_kind = "covergroup";
                } else if (target_kind.empty()) {
                    if (!row.value("cross").empty()) {
                        target_kind = "cross";
                        item = row.value("cross");
                    } else if (!row.value("coverpoint").empty()) {
                        target_kind = "coverpoint";
                        item = row.value("coverpoint");
                    } else {
                        target_kind = "covergroup";
                    }
                } else if (target_kind == "coverpoint") {
                    item = row.value("coverpoint");
                } else if (target_kind == "cross") {
                    item = row.value("cross");
                }
                if (kind_name == "functional" &&
                    !row.value("bin").empty()) {
                    const std::string qualifier =
                        row.value("cross").empty() ? row.value("coverpoint")
                                                   : row.value("cross");
                    target_kind = "bin";
                    item = qualifier.empty()
                               ? row.value("bin")
                               : qualifier + "\x1f" + row.value("bin");
                }
                const std::string covergroup = row.value("covergroup");
                ExclusionRecord record;
                record.kind = kind_name;
                record.reason = reason;
                record.scope = scope;
                record.target_kind = target_kind;
                if (target_kind == "instance") {
                    record.expansion_root = row.value("expansion_root");
                    if (record.expansion_root.empty()) record.expansion_root = scope;
                }
                record.covergroup = covergroup;
                record.item = item;
                record.bin = row.value("bin");
                record.line = line_text;
                record.source_file = row.source_file;
                if (target_kind == "instance") {
                    record.name = scope;
                    record.full_name = scope;
                } else {
                    record.name = !record.bin.empty()
                                      ? record.bin
                                      : (item.empty() ? covergroup : item);
                    record.full_name = scope + "." + record.name;
                }
                if (target_kind == "instance" &&
                    sess.exclusion_policy == "strict" &&
                    sess.backend->scope_has_covered_objects(scope, false)) {
                    throw Error("EXCLUSION_APPLY_FAILED",
                                "strict instance exclusion refused: the "
                                "target contains already-covered objects",
                                {{"scope", scope}});
                }
                std::size_t changed = 0;
                if (target_kind == "instance") {
                    ensure_family_baseline(sess);
                    changed = sess.backend->exclude_scope(
                        scope, false, reason, nullptr);
                    if (changed > 0) {
                        sess.instance_target_counts[record.expansion_root] +=
                            changed;
                    }
                } else {
                    changed = sess.backend->exclude_functional(
                        scope, covergroup, target_kind, item, reason);
                }
                bool ok = changed > 0;
                if (!ok && sess.exclusion_policy != "strict") {
                    if (target_kind == "instance") {
                        const ScopeInfo* target =
                            sess.backend->find_scope(scope);
                        ok = target != nullptr && target->handle != nullptr;
                    } else {
                        ok = sess.backend->functional_target_exists(
                            scope, covergroup, target_kind, item);
                    }
                }
                if (ok) {
                    if (target_kind == "instance") {
                        check_instance_owner_conflict(
                            sess, scope, record.expansion_root, reason);
                    }
                    ++applied;
                    const bool already_recorded =
                        sess.exclusion_records.find(
                            exclusion_record_key(record)) !=
                        sess.exclusion_records.end();
                    if (target_kind != "instance" || already_recorded ||
                        changed > 0) {
                        records_changed |= put_exclusion_record(sess, record);
                    }
                    if (target_kind != "instance") {
                        clear_removed_ref_tombstone(sess, record);
                    }

                } else {
                    ++failed;
                }
                continue;
            }
            if (kind_name == "assertion") {
                std::string full_name = row.value("assertion");
                if (full_name.find('.') == std::string::npos && !scope.empty()) {
                    full_name = scope + "." + full_name;
                }
                if (sess.backend->exclude_assertion(full_name, true, reason)) {
                    ++applied;
                    ExclusionRecord record;
                    record.kind = "assertion";
                    record.reason = reason;
                    record.scope = scope;
                    record.metric = "assert";
                    record.line = line_text;
                    record.source_file = row.source_file;
                    record.target_kind = row.value("assertion_kind");
                    record.name = row.value("assertion");
                    record.full_name = full_name;
                    records_changed |= put_exclusion_record(sess, record);
                    clear_removed_ref_tombstone(sess, record);
                } else {
                    ++failed;
                }
                continue;
            }
            const std::string metric = row.value("metric");
            const std::string name = row.has("object")
                                         ? row.value("object")
                                         : row.value("bin");
            bool ok = false;
            if (metric == "toggle" && !row.value("bin").empty()) {
                ok = sess.backend->set_toggle_edge(
                    scope, name, row.value("bin"), true, reason);
            } else if (metric == "line" && name.empty() &&
                       !line_text.empty()) {
                // CSV line selector: exclude the line-metric leaves on the
                // requested source line inside this scope.
                int line_no = 0;
                ok = parse_canonical_line(line_text, &line_no) &&
                     sess.backend->exclude_line(scope, line_no, reason,
                                                row.source_file) > 0;
            } else {
                ok = sess.backend->exclude_leaf(scope, metric, name, reason);
            }
            if (ok) {
                ++applied;
                ExclusionRecord record;
                record.kind = kind_name;
                record.reason = reason;
                record.scope = scope;
                record.metric = metric;
                record.line = line_text;
                record.source_file = row.source_file;
                record.name = name;
                record.bin = row.value("bin");
                const std::string prefix = scope + ".";
                record.full_name =
                    name.compare(0, prefix.size(), prefix) == 0
                        ? name
                        : scope + "." + name;
                records_changed |= put_exclusion_record(sess, record);
                std::vector<std::string> affected_names;
                if (metric == "line" && name.empty() && !line_text.empty()) {
                    int line_no = 0;
                    if (parse_canonical_line(line_text, &line_no)) {
                        affected_names = sess.backend->line_leaf_full_names(
                            scope, line_no, row.source_file);
                    }
                }
                clear_removed_ref_tombstone(sess, record, affected_names);
            } else {
                ++failed;
            }
        }
        applied_by_kind[kind.kind] += applied;
        total_failed += failed;
        items.push_back({{"status", failed == 0 ? "compiled" : "partial"},
                         {"path", path},
                         {"record_count", applied}});
    }
    } catch (...) {
        rollback();
        throw;
    }
    if (total_failed > 0) {
        // Contract: a partial compile must not publish artifacts; restore the
        // pre-compile snapshot instead of clearing everything.
        rollback();
        throw Error("EXCLUSION_RESOLVE_FAILED",
                    "every CSV record must resolve exactly once before compile; "
                    "no artifacts were published",
                    {{"failed_count", total_failed}});
    }
    // Publish transactionally: write temp files, then rename with backups; a
    // failure restores both the DB state and any previous artifacts.
    const std::string suffix = ".tmp." + std::to_string(::getpid());
    const std::string code_el = output_directory + "/code.el";
    const std::string code_tmp = code_el + suffix;
    std::vector<std::pair<std::string, std::string>> staged;
    std::vector<std::pair<std::string, std::string>> backups;
    std::vector<std::string> published_destinations;
    try {
        sess.backend->save_exclusions(code_tmp);
        const std::string native_text = read_file(code_tmp);
        // Native UCAPI writes every kind into one EL. Keep code objects in
        // code.el and reuse the single native snapshot for functional/assertion
        // extraction without calling save_exclusions twice.
        {
            std::istringstream input(native_text);
            std::vector<std::string> output;
            std::vector<std::string> pending_annotations;
            std::vector<std::string> block;
            bool in_block = false;
            bool has_code = false;
            bool in_functional = false;
            auto is_code_line = [](const std::string& line) {
                static const char* prefixes[] = {
                    "Block ", "Toggle ", "Branch ", "Condition ",
                    "FSM ", "Fsm ", "State ", "Transition ",
                    "Assert ", "Cover ", "Sequence "};
                for (const char* prefix : prefixes) {
                    if (line.rfind(prefix, 0) == 0) return true;
                }
                return false;
            };
            auto flush = [&]() {
                if (in_block && has_code) {
                    output.insert(output.end(), block.begin(), block.end());
                }
                block.clear();
                in_block = false;
                has_code = false;
            };
            std::string line;
            while (std::getline(input, line)) {
                if (line.rfind("INSTANCE:", 0) == 0) {
                    flush();
                    in_block = true;
                    in_functional = false;
                    block.insert(block.end(), pending_annotations.begin(),
                                 pending_annotations.end());
                    pending_annotations.clear();
                    block.push_back(line);
                } else if (line.rfind("covergroup", 0) == 0) {
                    flush();
                    pending_annotations.clear();
                    in_functional = true;
                } else if (in_functional) {
                    continue;
                } else if (in_block) {
                    block.push_back(line);
                    if (is_code_line(line)) has_code = true;
                } else if (line.rfind("ANNOTATION:", 0) == 0) {
                    pending_annotations.push_back(line);
                } else {
                    if (!pending_annotations.empty()) {
                        output.insert(output.end(), pending_annotations.begin(),
                                      pending_annotations.end());
                        pending_annotations.clear();
                    }
                    output.push_back(line);
                }
            }
            flush();
            std::string filtered;
            for (const auto& item : output) {
                filtered += item;
                filtered.push_back('\n');
            }
            write_file(code_tmp, filtered);
        }
        staged.emplace_back(code_tmp, code_el);
        std::string manual_functional =
            "//==================================================\n"
            "// This file contains the Excluded objects\n"
            "// Format Version: 2\n"
            "//==================================================\n";
        std::string container_el = manual_functional;
        std::string manual_assertion = manual_functional;
        for (const auto& entry : sess.exclusion_records) {
            const ExclusionRecord& record = entry.second;
            if (record.kind == "assertion") {
                std::string kind = record.target_kind;
                if (kind == "cover_property") kind = "cover property";
                else if (kind == "cover_sequence") kind = "cover sequence";
                if (kind.empty()) kind = "assert";
                manual_assertion += "ANNOTATION: \"" + escape_el_text(record.reason) + "\"\n";
                manual_assertion += "INSTANCE:" + record.scope + "\n";
                manual_assertion += "Assert " + record.name + " \"" + kind + "\"\n";
                continue;
            }
            if (record.target_kind == "instance") {
                container_el += "ANNOTATION: \"" + escape_el_text(record.reason) + "\"\n";
                container_el += "INSTANCE:" + record.scope + "\n";
                continue;
            }
            if (record.target_kind.empty() || record.covergroup.empty()) {
                continue;
            }
            manual_functional += "ANNOTATION: \"" + escape_el_text(record.reason) + "\"\n";
            manual_functional += "covergroup " + record.covergroup + "\n";
            if (!record.item.empty()) {
                manual_functional += "\tcoveritem \"" + escape_el_text(record.item) + "\"\n";
            }
        }
        std::string functional_el = manual_functional;
        std::string assertion_el = manual_assertion;
        {
            std::vector<std::string> chunks;
            std::string header;
            std::string current;
            bool started = false;
            std::istringstream lines(native_text);
            std::string line;
            while (std::getline(lines, line)) {
                if (line.rfind("CHECKSUM:", 0) == 0) {
                    if (started) chunks.push_back(current);
                    current = line + "\n";
                    started = true;
                } else if (!started) {
                    header += line + "\n";
                } else {
                    current += line + "\n";
                }
            }
            if (started) chunks.push_back(current);
            auto extract = [&](const std::string& needle) {
                std::string out = header;
                for (const auto& chunk : chunks) {
                    if (chunk.find(needle) != std::string::npos) out += chunk;
                }
                return out;
            };
            const std::string native_functional = extract("covergroup");
            const std::string native_assertion = extract("Assert ");
            if (native_functional.find("covergroup") != std::string::npos) {
                functional_el = native_functional;
            }
            if (native_assertion.find("Assert ") != std::string::npos) {
                assertion_el = native_assertion;
            }
        }
        for (const auto& [name, content] :
             std::vector<std::pair<std::string, std::string>>{
                 {"functional.el", functional_el},
                 {"container.el", container_el},
                 {"assertion.el", assertion_el}}) {
            const std::string destination = output_directory + "/" + name;
            const std::string temporary = destination + suffix;
            write_file(temporary, content);
            staged.emplace_back(temporary, destination);
        }
        for (const auto& pair : staged) {
            struct stat st {};
            const bool exists = ::lstat(pair.second.c_str(), &st) == 0;
            if (exists) {
                if (!S_ISREG(st.st_mode)) {
                    throw Error("EXCLUSION_SAVE_FAILED",
                                "compiled artifact path is not a regular file",
                                {{"path", pair.second}});
                }
                const std::string backup = pair.second + ".bak" + suffix;
                if (std::rename(pair.second.c_str(), backup.c_str()) != 0) {
                    throw Error("EXCLUSION_SAVE_FAILED",
                                "cannot back up compiled exclusion artifact",
                                {{"path", pair.second}});
                }
                backups.emplace_back(backup, pair.second);
            }
            if (std::rename(pair.first.c_str(), pair.second.c_str()) != 0) {
                throw Error("EXCLUSION_SAVE_FAILED",
                            "cannot publish compiled exclusion artifact",
                            {{"path", pair.second}});
            }
            published_destinations.push_back(pair.second);
        }
    } catch (...) {
        for (const auto& pair : staged) ::unlink(pair.first.c_str());
        for (const auto& path : published_destinations) ::unlink(path.c_str());
        for (const auto& pair : backups) {
            std::rename(pair.first.c_str(), pair.second.c_str());
        }
        rollback();
        throw;
    }
    for (const auto& pair : backups) ::unlink(pair.first.c_str());
    if (records_changed) sess.mark_reason_mutation();
    sess.mark_reasons_persisted();
    for (const auto& [el_name, kind_key] :
         std::vector<std::pair<const char*, const char*>>{
             {"functional.el", "functional"},
             {"assertion.el", "assertion"},
             {"container.el", "container"},
             {"code.el", "code"}}) {
        items.push_back({{"status", "published"},
                         {"path", output_directory + "/" + el_name},
                         {"record_count", applied_by_kind[kind_key]}});
    }
    return ok_response(req, completeness_summary(items.size(), items.size()),
                       {{"items", items}});
}

nlohmann::json Dispatcher::action_exclude_container(const nlohmann::json& req) {
    Session& sess = session(req);
    const std::string action = req.value("action", std::string());
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const bool adding = action.size() > 4 &&
                        action.compare(action.size() - 4, 4, ".add") == 0;
    const bool instance_action = action.find(".instance.") != std::string::npos;
    if (!args.contains("items") || !args.at("items").is_array()) {
        throw Error("SCHEMA_INVALID", "items is required",
                    {{"path", "$.args.items"}});
    }
    if (!instance_action) {
        std::size_t item_index = 0;
        for (const auto& item : args.at("items")) {
            const std::string target_kind = item.value("target_kind", std::string());
            const std::string selected = item.value("item", std::string());
            const std::string scope = item.value("scope", std::string());
            if (target_kind == "covergroup" && !selected.empty()) {
                throw Error(
                    "SCHEMA_INVALID", "covergroup item must be empty",
                    {{"path", "$.args.items[" + std::to_string(item_index) + "].item"}});
            }
            if ((target_kind == "coverpoint" || target_kind == "cross") &&
                selected.empty()) {
                throw Error(
                    "SCHEMA_INVALID",
                    target_kind + " item is required",
                    {{"path", "$.args.items[" + std::to_string(item_index) + "].item"}});
            }
            if (adding && sess.backend->find_scope(scope) == nullptr) {
                throw Error(
                    "SCOPE_NOT_FOUND", "functional scope was not found",
                    {{"scope", scope},
                     {"path", "$.args.items[" + std::to_string(item_index) + "].scope"}});
            }
            ++item_index;
        }
    }
    // Container writes are transactional: a later item/ownership failure
    // must not leave earlier items applied.
    TempBaselineGuard baseline_guard("xcov-container-");
    try {
        sess.backend->save_exclusions(baseline_guard.path);
    } catch (const Error& exc) {
        throw Error("EXCLUSION_BASELINE_FAILED",
                    "cannot snapshot the current exclusion state",
                    {{"cause_message", exc.message()}});
    }
    const std::map<std::string, ExclusionRecord> baseline_records =
        sess.exclusion_records;
    const std::map<std::string, std::size_t> baseline_target_counts =
        sess.instance_target_counts;
    nlohmann::json items = nlohmann::json::array();
    bool records_changed = false;
    std::size_t remove_matches = 0;
    bool need_family_replay = false;
    try {
    for (const auto& item : args.at("items")) {
        const std::string scope = item.value("scope", std::string());
        const std::string reason = item.value("reason", std::string());
        nlohmann::json row = nlohmann::json::object();
        ExclusionRecord record;
        record.kind = "container";
        record.scope = scope;
        record.reason = reason;
        if (instance_action) {
            row["coverage_ref"] =
                container_coverage_ref("instance", scope, std::string(),
                                       std::string());
            record.target_kind = "instance";
            record.expansion_root = scope;
            const bool recursive = item.value("recursive", false);
            if (adding) {
                const auto expanded_ptrs = sess.backend->subtree_scopes(
                    scope, recursive, /*real_only=*/true);
                if (expanded_ptrs.empty()) {
                    throw Error("SCOPE_NOT_FOUND",
                                "instance scope was not found",
                                {{"scope", scope}});
                }
                if (sess.exclusion_policy == "strict" &&
                    sess.backend->scope_has_covered_objects(scope,
                                                            recursive)) {
                    throw Error("EXCLUSION_APPLY_FAILED",
                                "strict instance exclusion refused: the subtree "
                                "contains already-covered objects",
                                {{"scope", scope}});
                }
                // Python rejects a second owner (different expansion root or
                // reason) for the same exact instance target. Index existing
                // instance owners once in O(R) instead of O(E * R).
                std::unordered_map<std::string, const ExclusionRecord*>
                    existing_owners;
                existing_owners.reserve(sess.exclusion_records.size());
                for (const auto& existing : sess.exclusion_records) {
                    const ExclusionRecord& previous = existing.second;
                    if (previous.target_kind == "instance") {
                        existing_owners[previous.scope] = &previous;
                    }
                }
                for (const ScopeInfo* target_ptr : expanded_ptrs) {
                    auto it = existing_owners.find(target_ptr->full_name);
                    if (it != existing_owners.end() &&
                        (it->second->expansion_root != scope ||
                         it->second->reason != reason)) {
                        throw Error("TARGET_OWNERSHIP_CONFLICT",
                                    "instance target is already owned by a "
                                    "different expansion root or reason",
                                    {{"scope", target_ptr->full_name},
                                     {"existing_reason", it->second->reason},
                                     {"requested_reason", reason}});
                    }
                }
                ensure_family_baseline(sess);
                std::vector<std::string> changed_scopes;
                const std::size_t changed = sess.backend->exclude_scope(
                    scope, recursive, reason, &changed_scopes);
                if (changed > 0) {
                    sess.instance_target_counts[scope] += changed;
                }
                for (const auto& target_scope : changed_scopes) {
                    ExclusionRecord expanded_record = record;
                    expanded_record.scope = target_scope;
                    expanded_record.name = target_scope;
                    expanded_record.full_name = target_scope;
                    records_changed |=
                        put_exclusion_record(sess, expanded_record);
                }
                row["status"] =
                    changed > 0 ? "changed" : "already_in_state";
                row["target_count"] = changed;
            } else {
                std::vector<std::string> owned_keys;
                for (const auto& existing : sess.exclusion_records) {
                    const ExclusionRecord& previous = existing.second;
                    if (previous.target_kind == "instance" &&
                        previous.expansion_root == scope) {
                        owned_keys.push_back(existing.first);
                    }
                }
                if (owned_keys.empty()) {
                    row["status"] = "already_in_state";
                    row["target_count"] = 0;
                    items.push_back(row);
                    continue;
                }
                ++remove_matches;
                std::size_t changed = 0;
                auto count_it = sess.instance_target_counts.find(scope);
                if (!sess.family_baseline.empty()) {
                    changed = count_it == sess.instance_target_counts.end()
                                  ? 0
                                  : count_it->second;
                    need_family_replay = true;
                } else {
                    for (const auto& key : owned_keys) {
                        const ExclusionRecord previous =
                            sess.exclusion_records.at(key);
                        changed += sess.backend->restore_scope(previous.scope,
                                                               false);
                    }
                    need_family_replay = true;
                }
                for (const auto& key : owned_keys) {
                    sess.exclusion_records.erase(key);
                }
                if (count_it != sess.instance_target_counts.end()) {
                    sess.instance_target_counts.erase(count_it);
                }
                records_changed = true;
                row["status"] = changed > 0 ? "changed" : "already_in_state";
                row["target_count"] = changed;
            }
        } else {
            record.target_kind = item.value("target_kind", std::string());
            record.covergroup = item.value("covergroup", std::string());
            record.item = item.value("item", std::string());
            row["coverage_ref"] = container_coverage_ref(
                record.target_kind, scope, record.covergroup, record.item);
            record.name = record.item.empty() ? record.covergroup : record.item;
            record.full_name = scope + "." + record.name;
            const std::size_t changed = sess.backend->exclude_functional(
                scope, record.covergroup, record.target_kind, record.item,
                reason, adding);
            if (!adding && (record.target_kind == "coverpoint" ||
                            record.target_kind == "cross")) {
                // Removing a coverpoint/cross also drops its bin-child records;
                // otherwise a compiled bin row survives as an orphan in CSV.
                const std::string prefix = record.item + "\x1f";
                for (auto it = sess.exclusion_records.begin();
                     it != sess.exclusion_records.end();) {
                    const ExclusionRecord& existing = it->second;
                    if (existing.kind == "functional" &&
                        existing.scope == scope &&
                        existing.covergroup == record.covergroup &&
                        existing.target_kind == "bin" &&
                        existing.item.compare(0, prefix.size(), prefix) == 0) {
                        it = sess.exclusion_records.erase(it);
                    } else {
                        ++it;
                    }
                }
            }
            row["status"] = changed > 0 ? "changed" : "already_in_state";
            row["target_count"] = changed;
        }
        if (!instance_action && row["status"] == "changed") {
            if (adding) {
                records_changed |= put_exclusion_record(sess, record);
            } else {
                const std::string key = exclusion_record_key(record);
                if (sess.exclusion_records.erase(key) > 0) records_changed = true;
            }
        }
        items.push_back(row);
    }
    if (!adding && instance_action && remove_matches == 0) {
        throw Error("EXCLUSION_NOT_OWNED",
                    "no recorded instance exclusions own the requested roots",
                    {{"path", "$.args.items"},
                     {"owned_count", 0},
                     {"next_actions", nlohmann::json::array({
                         "Call metrics.list or scope summary to verify existing scopes.",
                         "Only remove instance exclusions recorded by this session."})}});
    }
    if (need_family_replay) {
        if (!sess.family_baseline.empty()) {
            sess.backend->unload_exclusions();
            sess.backend->load_exclusions(sess.family_baseline);
        }
        // Re-add external EL state (skipping files deleted after load),
        // replay surviving families/leaves, and only then reapply explicit
        // removals so a pending remove cannot be undone.
        for (const auto& path : sess.loaded_el_paths) {
            try {
                sess.backend->load_exclusions(path);
            } catch (const Error&) {
                // The baseline may already contain this state.
            }
        }
        for (const auto& existing : sess.exclusion_records) {
            if (!reapply_exclusion_record(sess, existing.second)) {
                throw Error("EXCLUSION_REAPPLY_FAILED",
                            "could not reapply an independently-owned "
                            "exclusion after instance restore",
                            {{"scope", existing.second.scope},
                             {"metric", existing.second.metric}});
            }
        }
        for (const auto& ref : sess.removed_refs) {
            sess.backend->set_exclusion(ref, false, std::string());
        }
    }
    if (records_changed) sess.mark_reason_mutation();
    } catch (...) {
        sess.backend->unload_exclusions();
        try {
            sess.backend->load_exclusions(baseline_guard.path);
        } catch (const Error& exc) {
            sess.exclusion_records = baseline_records;
            throw Error("EXCLUSION_ROLLBACK_FAILED",
                        "container write failed and the baseline could not be "
                        "restored",
                        {{"cause_message", exc.message()}});
        }
        sess.exclusion_records = baseline_records;
        sess.instance_target_counts = baseline_target_counts;
        throw;
    }
    return ok_response(req, completeness_summary(items.size(), items.size()),
                       {{"items", items}});
}

namespace {

struct CsvKindFile {
    const char* kind;
    const char* file;
};

const CsvKindFile kCsvKindFiles[] = {
    {"code", "code_exclusions.csv"},
    {"functional", "functional_exclusions.csv"},
    {"assertion", "assertion_exclusions.csv"},
    {"container", "container_exclusions.csv"},
};

} // namespace

nlohmann::json Dispatcher::action_csv_validate(const nlohmann::json& req) {
    Session& sess = session(req);
    (void)sess;
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string directory = args.value("directory", std::string());
    if (directory.empty()) {
        throw Error("SCHEMA_INVALID", "directory is required",
                    {{"path", "$.args.directory"}});
    }
    if (!file_exists(directory)) {
        throw Error("EXCLUSION_CSV_NOT_FOUND",
                    "exclusion CSV directory not found",
                    {{"path", "$.args.directory"}});
    }
    nlohmann::json items = nlohmann::json::array();
    std::size_t total_rows = 0;
    std::size_t total_errors = 0;
    for (const auto& kind : kCsvKindFiles) {
        const std::string path = directory + "/" + kind.file;
        if (!file_exists(path)) continue;
        const CsvDocument document = parse_csv(path);
        total_rows += document.rows.size();
        const std::string kind_name(kind.kind);
        const std::vector<std::string> required_columns =
            kind_name == "code"
                ? std::vector<std::string>{"scope", "metric", "object"}
                : kind_name == "functional"
                      ? std::vector<std::string>{"scope", "covergroup"}
                      : kind_name == "assertion"
                            ? std::vector<std::string>{"scope", "assertion"}
                            : std::vector<std::string>{"target_kind", "scope"};
        for (const auto& column : required_columns) {
            bool present = false;
            for (const auto& header : document.header) {
                if (header == column) present = true;
            }
            if (!present) {
                ++total_errors;
                items.push_back(
                    {{"status", "error"},
                     {"message", "missing required column '" + column +
                                     "' in " + std::string(kind.file)}});
            }
        }
        for (const auto& row : document.rows) {
            bool row_ok = true;
            for (const auto& column : required_columns) {
                if (!row.value(column).empty()) continue;
                // object may be empty when the selector uses a source line;
                // the line value is validated below.
                if (column == "object" && !row.value("line").empty()) continue;
                row_ok = false;
            }
            if (row_ok && kind_name == "code") {
                const std::string metric = row.value("metric");
                static const std::set<std::string> kCodeMetrics = {
                    "line", "toggle", "branch", "condition", "fsm"};
                if (kCodeMetrics.find(metric) == kCodeMetrics.end()) {
                    row_ok = false;
                } else if (metric == "line" && row.value("object").empty()) {
                    int parsed_line = 0;
                    if (!parse_canonical_line(row.value("line"), &parsed_line)) {
                        row_ok = false;
                    }
                }
            }
            if (row_ok && (kind_name == "container" ||
                           kind_name == "functional")) {
                const std::string target_kind = row.value("target_kind");
                if (!target_kind.empty()) {
                    static const std::set<std::string> kContainerKinds = {
                        "instance", "covergroup", "coverpoint", "cross"};
                    if (kContainerKinds.find(target_kind) ==
                        kContainerKinds.end()) {
                        row_ok = false;
                    }
                }
            }
            if (!row_ok) {
                ++total_errors;
                items.push_back(
                    {{"status", "error"},
                     {"message", std::string("required column is empty or invalid at line ") +
                                     std::to_string(row.line_number)}});
            }
        }
    }
    nlohmann::json summary_json =
        completeness_summary(items.size(), items.size());
    return ok_response(req, summary_json, {{"items", items}});
}

nlohmann::json Dispatcher::action_csv_apply(const nlohmann::json& req) {
    Session& sess = session(req);
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string directory = args.value("directory", std::string());
    if (directory.empty()) {
        throw Error("SCHEMA_INVALID", "directory is required",
                    {{"path", "$.args.directory"}});
    }
    const std::map<std::string, CsvDocument> validated_documents =
        load_validated_csv_directory(directory);
    ensure_family_baseline(sess);
    TempBaselineGuard baseline_guard("xcov-apply-");
    const std::string& baseline_el = baseline_guard.path;
    try {
        sess.backend->save_exclusions(baseline_el);
        if (!file_exists(baseline_el)) {
            throw Error("EXCLUSION_BASELINE_FAILED",
                        "apply exclusion baseline was not created");
        }
    } catch (const Error& exc) {
        throw Error("EXCLUSION_BASELINE_FAILED",
                    "cannot snapshot the current exclusion state before apply",
                    {{"cause_message", exc.message()}});
    }
    const std::map<std::string, ExclusionRecord> baseline_records =
        sess.exclusion_records;
    const std::map<std::string, std::size_t> baseline_target_counts =
        sess.instance_target_counts;
    const auto baseline_removed_refs = sess.removed_refs;
    const auto baseline_removed_names = sess.removed_ref_names;
    auto rollback = [&]() {
        sess.backend->unload_exclusions();
        try {
            sess.backend->load_exclusions(baseline_el);
        } catch (const Error& exc) {
            sess.exclusion_records = baseline_records;
            throw Error("EXCLUSION_ROLLBACK_FAILED",
                        "apply failed and the pre-apply baseline could not be "
                        "restored",
                        {{"cause_message", exc.message()}});
        }
        sess.exclusion_records = baseline_records;
        sess.instance_target_counts = baseline_target_counts;
        sess.removed_refs = baseline_removed_refs;
        sess.removed_ref_names = baseline_removed_names;
    };
    nlohmann::json items = nlohmann::json::array();
    bool records_changed = false;
    std::size_t total_failed = 0;
    try {
    for (const auto& kind : kCsvKindFiles) {
        auto document_it = validated_documents.find(kind.kind);
        if (document_it == validated_documents.end()) continue;
        const CsvDocument& document = document_it->second;
        for (const auto& row : document.rows) {
            const std::string reason = row.value("reason");
            const std::string scope = row.value("scope");
            const std::string kind_name(kind.kind);
            const std::string line_text = row.value("line");
            bool row_ok = false;
            bool row_changed = false;
            std::string row_ref;
            std::size_t instance_changed = 0;
            ExclusionRecord record;
            record.kind = kind_name;
            record.reason = reason;
            record.scope = scope;
            record.line = line_text;
            record.source_file = row.source_file;
            if (kind_name == "container" || kind_name == "functional") {
                std::string target_kind = row.value("target_kind");
                std::string item;
                if (kind_name == "container") {
                    item = row.value("item");
                    if (target_kind.empty()) target_kind = "covergroup";
                } else if (target_kind.empty()) {
                    if (!row.value("cross").empty()) {
                        target_kind = "cross";
                        item = row.value("cross");
                    } else if (!row.value("coverpoint").empty()) {
                        target_kind = "coverpoint";
                        item = row.value("coverpoint");
                    } else {
                        target_kind = "covergroup";
                    }
                } else if (target_kind == "coverpoint") {
                    item = row.value("coverpoint");
                } else if (target_kind == "cross") {
                    item = row.value("cross");
                }
                if (kind_name == "functional" &&
                    !row.value("bin").empty()) {
                    const std::string qualifier =
                        row.value("cross").empty() ? row.value("coverpoint")
                                                   : row.value("cross");
                    target_kind = "bin";
                    item = qualifier.empty()
                               ? row.value("bin")
                               : qualifier + "\x1f" + row.value("bin");
                }
                const std::string covergroup = row.value("covergroup");
                record.target_kind = target_kind;
                if (target_kind == "instance") {
                    record.expansion_root = row.value("expansion_root");
                    if (record.expansion_root.empty()) record.expansion_root = scope;
                }
                record.covergroup = covergroup;
                record.item = item;
                record.bin = row.value("bin");
                if (target_kind == "instance") {
                    record.name = scope;
                    record.full_name = scope;
                } else {
                    record.name = !record.bin.empty()
                                      ? record.bin
                                      : (item.empty() ? covergroup : item);
                    record.full_name = scope + "." + record.name;
                }
                row_ref = container_coverage_ref(target_kind, scope, covergroup,
                                                 item);
                if (target_kind == "instance" &&
                    sess.exclusion_policy == "strict" &&
                    sess.backend->scope_has_covered_objects(scope, false)) {
                    throw Error("EXCLUSION_APPLY_FAILED",
                                "strict instance exclusion refused: the "
                                "target contains already-covered objects",
                                {{"scope", scope}});
                }
                std::size_t changed = 0;
                if (target_kind == "instance") {
                    ensure_family_baseline(sess);
                    changed = sess.backend->exclude_scope(
                        scope, false, reason, nullptr);
                    instance_changed = changed;
                    if (changed > 0) {
                        sess.instance_target_counts[record.expansion_root] +=
                            changed;
                    }
                } else {
                    changed = sess.backend->exclude_functional(
                        scope, covergroup, target_kind, item, reason);
                }
                row_changed = changed > 0;
                row_ok = row_changed;
                if (!row_ok && sess.exclusion_policy != "strict") {
                    if (target_kind == "instance") {
                        const ScopeInfo* target =
                            sess.backend->find_scope(scope);
                        row_ok = target != nullptr && target->handle != nullptr;
                    } else {
                        row_ok = sess.backend->functional_target_exists(
                            scope, covergroup, target_kind, item);
                    }
                }
            } else if (kind_name == "assertion") {
                std::string full_name = row.value("assertion");
                if (full_name.find('.') == std::string::npos && !scope.empty()) {
                    full_name = scope + "." + full_name;
                }
                record.metric = "assert";
                record.target_kind = row.value("assertion_kind");
                record.name = row.value("assertion");
                record.full_name = full_name;
                UcapiBackend::ResolvedLeafInfo resolved;
                row_ok = sess.backend->exclude_assertion(
                    full_name, true, reason, &row_changed, &resolved);
                if (row_ok) {
                    const std::string resolved_full =
                        resolved.full_name.empty() ? full_name
                                                   : resolved.full_name;
                    const std::size_t dot = resolved_full.rfind('.');
                    const std::string assert_scope =
                        dot == std::string::npos
                            ? scope
                            : resolved_full.substr(0, dot);
                    const std::string short_name =
                        !resolved.name.empty()
                            ? resolved.name
                            : (dot == std::string::npos
                                   ? resolved_full
                                   : resolved_full.substr(dot + 1));
                    row_ref = coverage_ref({
                        {"metric", "assert"},
                        {"scope", assert_scope},
                        {"name", short_name},
                        {"full_name", resolved_full},
                        {"type", "assert"},
                    });
                    record.coverage_ref = row_ref;
                    sess.backend->register_ref(row_ref, assert_scope, "assert",
                                               resolved_full);
                }
            } else {
                const std::string metric = row.value("metric");
                const std::string name = row.has("object")
                                             ? row.value("object")
                                             : row.value("bin");
                const std::string source_file = row.source_file;
                if (!source_file.empty() &&
                    source_file.size() > 3 &&
                    source_file.compare(source_file.size() - 3, 3, ".el") ==
                        0 &&
                    !name.empty() &&
                    (name.rfind("Block ", 0) == 0 ||
                     name.rfind("Branch ", 0) == 0 ||
                     name.rfind("Condition ", 0) == 0)) {
                    try {
                        sess.backend->load_exclusions(source_file);
                        row_ok = true;
                        row_changed = true;
                    } catch (const Error&) {
                        row_ok = false;
                    }
                    if (row_ok) {
                        record.metric = metric;
                        record.name = name;
                        record.full_name = name;
                        record.bin = row.value("bin");
                        record.source_file = source_file;
                        row_ref = coverage_ref({
                            {"metric", metric},
                            {"scope", scope},
                            {"type", coverage_type_for_metric(metric)},
                            {"full_name", name},
                            {"name", name},
                        });
                        items.push_back(
                            {{"coverage_ref", row_ref},
                             {"status", "changed"}});
                        continue;
                    }
                }
                record.metric = metric;
                record.name = name;
                record.bin = row.value("bin");
                const std::string prefix = scope + ".";
                record.full_name =
                    name.compare(0, prefix.size(), prefix) == 0
                        ? name
                        : scope + "." + name;
                UcapiBackend::ResolvedLeafInfo resolved;
                std::size_t line_matched_count = 0;
                if (metric == "toggle" && !row.value("bin").empty()) {
                    row_ok = sess.backend->set_toggle_edge(
                        scope, name, row.value("bin"), true, reason,
                        &row_changed, &resolved);
                } else if (metric == "line" && name.empty() &&
                           !line_text.empty()) {
                    int line_no = 0;
                    if (parse_canonical_line(line_text, &line_no)) {
                        line_matched_count = sess.backend->exclude_line(
                            scope, line_no, reason, row.source_file,
                            &row_changed, &resolved);
                        row_ok = line_matched_count > 0;
                    }
                } else {
                    row_ok = sess.backend->exclude_leaf(
                        scope, metric, name, reason, &row_changed, &resolved);
                }
                if (row_ok) {
                    const std::string ref_full =
                        resolved.full_name.empty() ? record.full_name
                                                   : resolved.full_name;
                    const std::string ref_name =
                        resolved.name.empty() ? name : resolved.name;
                    const std::string ref_type =
                        resolved.type.empty()
                            ? coverage_type_for_metric(metric)
                            : resolved.type;
                    nlohmann::json ref_row = {
                        {"metric", metric},
                        {"scope", scope},
                        {"type", ref_type},
                        {"full_name", ref_full},
                        {"name", ref_name},
                    };
                    if (!resolved.file.empty() || resolved.line_no > 0) {
                        ref_row["evidence"] = {
                            {"file", resolved.file},
                            {"line", resolved.line_no},
                        };
                    }
                    row_ref = coverage_ref(ref_row);
                    if (!resolved.full_name.empty()) {
                        record.full_name = resolved.full_name;
                    }
                    sess.backend->register_ref(row_ref, scope, metric,
                                               ref_full);
                    if (metric == "toggle" && !row.value("bin").empty()) {
                        std::string normalized_edge = row.value("bin");
                        const std::size_t arrow =
                            normalized_edge.find(" -> ");
                        if (arrow != std::string::npos) {
                            normalized_edge.replace(arrow, 4, "->");
                        }
                        sess.backend->register_toggle_ref(
                            row_ref, scope,
                            resolved.object_name.empty() ? name
                                                         : resolved.object_name,
                            {normalized_edge});
                        record.coverage_ref = row_ref;
                    } else if (!(metric == "line" && name.empty() &&
                                 line_matched_count > 1)) {
                        record.coverage_ref = row_ref;
                    }
                }
            }
            if (row_ok) {
                if (record.target_kind == "instance") {
                    check_instance_owner_conflict(
                        sess, record.scope, record.expansion_root, reason);
                }
                const bool already_recorded =
                    sess.exclusion_records.find(
                        exclusion_record_key(record)) !=
                    sess.exclusion_records.end();
                if (record.target_kind != "instance" || already_recorded ||
                    instance_changed > 0) {
                    records_changed |= put_exclusion_record(sess, record);
                }
                if (record.target_kind != "instance") {
                    std::vector<std::string> affected_names;
                    const std::string metric = row.value("metric");
                    const std::string name = row.value("object");
                    if (metric == "line" && name.empty() && !line_text.empty()) {
                        int line_no = 0;
                        if (parse_canonical_line(line_text, &line_no)) {
                            affected_names = sess.backend->line_leaf_full_names(
                                scope, line_no, row.source_file);
                        }
                    }
                    clear_removed_ref_tombstone(sess, record, affected_names);
                }

            } else {
                ++total_failed;
            }
            items.push_back(
                {{"coverage_ref",
                  row_ref.empty() ? nlohmann::json(nullptr)
                                  : nlohmann::json(row_ref)},
                 {"status",
                  row_ok ? (row_changed ? "changed" : "already_in_state")
                         : "invalid"}});
        }
    }
    } catch (...) {
        rollback();
        throw;
    }
    if (total_failed > 0) {
        rollback();
        throw Error("EXCLUSION_RESOLVE_FAILED",
                    "every CSV record must resolve exactly once before apply; "
                    "the request was rolled back",
                    {{"failed_count", total_failed}});
    }
    if (records_changed) sess.mark_reason_mutation();
    return ok_response(req, completeness_summary(items.size(), items.size()),
                       {{"items", items}});
}

nlohmann::json Dispatcher::action_csv_format(const nlohmann::json& req) {
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string raw_directory = args.value("directory", std::string());
    const bool write = args.value("write", false);
    const bool allow_absolute_path = args.value("allow_absolute_path", false);
    nlohmann::json items = nlohmann::json::array();
    if (raw_directory.empty()) {
        throw Error("SCHEMA_INVALID", "directory is required",
                    {{"path", "$.args.directory"}});
    }
    const std::string directory =
        write ? resolve_artifact_path(raw_directory, allow_absolute_path,
                                      "args.directory")
              : raw_directory;
    if (!file_exists(directory)) {
        throw Error("EXCLUSION_CSV_NOT_FOUND",
                    "exclusion CSV directory not found",
                    {{"path", "$.args.directory"}});
    }
    if (!directory.empty()) {
        const std::map<std::string, CsvDocument> validated =
            load_validated_csv_directory(directory, false);
        for (const auto& kind : kCsvKindFiles) {
            auto document_it = validated.find(kind.kind);
            if (document_it == validated.end()) continue;
            const std::string path = directory + "/" + kind.file;
            const CsvDocument& document = document_it->second;
            std::ostringstream out;
            out << "# schema_version=" << document.schema_version << "\n";
            out << "# coverage_kind=" << document.coverage_kind << "\n";
            for (std::size_t index = 0; index < document.header.size(); ++index) {
                if (index > 0) out << ",";
                out << document.header[index];
            }
            out << "\n";
            auto emit_row = [&](const CsvRow& row) {
                for (std::size_t index = 0; index < row.fields.size(); ++index) {
                    if (index > 0) out << ",";
                    out << csv_escape_field(row.fields[index]);
                }
                out << "\n";
            };
            std::string kind_name(kind.kind);
            std::map<std::string, std::vector<const CsvRow*>> groups;
            for (const auto& row : document.rows) {
                groups[kind_name == "container" ? std::string()
                                                : row.source_file]
                    .push_back(&row);
            }
            auto ungrouped = groups.find(std::string());
            if (ungrouped != groups.end()) {
                for (const CsvRow* row : ungrouped->second) emit_row(*row);
            }
            for (const auto& group : groups) {
                if (group.first.empty()) continue;
                out << "\n# source_file=" << group.first << "\n";
                for (const CsvRow* row : group.second) emit_row(*row);
            }
            const std::string formatted = out.str();
            const std::string current = read_file(path);
            std::string status = "current";
            if (write) {
                if (current != formatted) write_file(path, formatted);
                status = "formatted";
            } else if (current != formatted) {
                status = "needs_format";
            }
            items.push_back({{"status", status},
                             {"path", path},
                             {"record_count", document.rows.size()}});
        }
    }
    return ok_response(req, completeness_summary(items.size(), items.size()),
                       {{"items", items}});
}

nlohmann::json Dispatcher::action_metrics_list(const nlohmann::json& req) {
    Session& sess = session(req);
    const nlohmann::json args = req.value("args", nlohmann::json::object());
    const std::string scope_filter = args.value("scope", std::string());
    // Python aggregates only the roots of its per-scope metric map. In this
    if (!scope_filter.empty() && sess.backend->find_scope(scope_filter) == nullptr) {
        throw Error("SCOPE_NOT_FOUND", "coverage scope not found",
                    {{"scope", scope_filter},
                     {"path", "$.args.scope"},
                     {"received", scope_filter},
                     {"expected", "existing hierarchy scope name in the opened VDB"},
                     {"next_actions",
                      nlohmann::json::array({
                          "Call scope.summary without args.scope to list available top scopes."
                      })}});
    }
    sess.backend->ensure_code_and_assert_metrics();
    sess.backend->ensure_functional_scope_metrics();
    // backend the equivalent source is the deep (subtree) aggregate of a real
    // scope: synthetic generate levels have no metrics of their own, and an
    // unknown name simply contributes nothing.
    std::vector<const ScopeInfo*> roots;
    if (!scope_filter.empty()) {
        const ScopeInfo* scope = sess.backend->find_scope(scope_filter);
        if (scope != nullptr && scope->handle != nullptr) roots.push_back(scope);
    } else {
        for (const auto& root_name : sess.backend->top_scopes()) {
            const ScopeInfo* root = sess.backend->find_scope(root_name);
            if (root != nullptr) roots.push_back(root);
        }
    }
    std::map<std::string, MetricAggregate> totals;
    for (const ScopeInfo* root : roots) {
        for (const auto& item : root->deep_metrics) {
            if (root->deep_present.find(item.first) ==
                root->deep_present.end()) {
                continue;
            }
            MetricAggregate& entry = totals[metric_key(item.first)];
            entry.covered += item.second.covered;
            entry.coverable += item.second.coverable;
        }
    }
    std::vector<nlohmann::json> rows;
    rows.reserve(totals.size());
    for (const auto& item : totals) {
        const long covered = item.second.covered;
        const long coverable = item.second.coverable;
        rows.push_back({
            {"metric", item.first},
            {"covered", covered},
            {"coverable", coverable},
            {"missing", coverable > covered ? coverable - covered : 0},
            {"coverage_pct", coverable > 0
                                 ? nlohmann::json(py_round(
                                       100.0 * static_cast<double>(covered) /
                                           static_cast<double>(coverable), 4))
                                 : nlohmann::json(nullptr)},
        });
    }
    const OutputSlice slice = apply_output("metrics.list", args, rows);
    nlohmann::json summary_json = slice.summary;
    summary_json["session_id"] = sess.session_id;
    summary_json["scope"] = scope_filter.empty() ? nlohmann::json(nullptr)
                                                 : nlohmann::json(scope_filter);
    return ok_response(req, summary_json, {{"items", rows_json(slice.rows)}});
}

} // namespace xcov
