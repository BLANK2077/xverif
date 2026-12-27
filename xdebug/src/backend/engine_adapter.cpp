#include "backend/engine_adapter.h"
#include "api/response.h"
#include "core/common/json_convert.h"
#include "core/diagnostic_error.h"
#include "core/process/process_runner.h"
#include "core/schema/internal_request_contract.h"
#include "engine/session/client.h"
#include "engine/session/session_manager.h"
#include "logging/action_log.h"
#include "runtime/work_dir.h"

#include <fstream>
#include <limits>
#include <string>

namespace xdebug {

namespace {

const int kDirectResourceTerminationGraceMs = 5000;
// The helper enforces the public deadline on its session socket.  Give it a
// diagnostic completion window large enough for a cold or instrumented engine
// to persist the timeout event and serialize the canonical error before the
// parent kills it.  250ms was insufficient for -O0 --coverage builds, where
// process startup alone can take seconds.
const int kSessionDiagnosticCompletionGraceMs = 5000;

std::string request_session_id_for_log(const Json& request) {
    Json target = request.value("target", Json::object());
    auto get_str = [](const Json& obj, const char* key) -> std::string {
        auto it = obj.find(key);
        return it != obj.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    std::string sid = get_str(target, "session_id");
    return sid.empty() ? "adhoc" : sid;
}

bool is_elf_binary(const std::string& path) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (!in) return false;
    char magic[4] = {};
    in.read(magic, 4);
    return in.gcount() == 4 &&
           magic[0] == 0x7f && magic[1] == 'E' &&
           magic[2] == 'L' && magic[3] == 'F';
}

bool eligible_for_direct_session_rpc(const Json& public_request,
                                     const Json& resolved_target,
                                     const std::string& engine_binary_path) {
    if (!resolved_target.is_object() ||
        !resolved_target.contains("session_id") ||
        !resolved_target["session_id"].is_string() ||
        resolved_target["session_id"].get<std::string>().empty()) {
        return false;
    }
    const std::string action = public_request.value("action", std::string());
    if (action.empty() ||
        action == "session.open" ||
        action == "session.close" ||
        action == "session.doctor" ||
        action.compare(0, 7, "server.") == 0) {
        return false;
    }
    if (action == "expr.normalize") {
        const Json args = public_request.value("args", Json::object());
        if (args.is_object() && args.contains("expr") &&
            args["expr"].is_string() && !args["expr"].get<std::string>().empty()) {
            return false;
        }
    }
    return is_elf_binary(engine_binary_path);
}

std::string direct_session_mode(const xdebug_engine::SessionInfo& s) {
    if (!s.dbdir_path.empty() && !s.fsdb_file.empty()) return "combined";
    if (!s.dbdir_path.empty()) return "design";
    if (!s.fsdb_file.empty()) return "waveform";
    return "";
}

Json direct_session_to_json(const xdebug_engine::SessionInfo& s) {
    Json item = {
        {"session_id", s.session_id},
        {"mode", direct_session_mode(s)},
        {"transport", s.transport},
    };
    if (!s.dbdir_path.empty()) item["daidir"] = s.dbdir_path;
    if (!s.fsdb_file.empty()) item["fsdb"] = s.fsdb_file;
    if (s.server_pid > 0) item["server_pid"] = s.server_pid;
    if (!s.socket_path.empty()) item["socket_path"] = s.socket_path;
    if (!s.file_dir.empty()) item["file_dir"] = s.file_dir;
    if (!s.host.empty()) item["host"] = s.host;
    if (!s.bind_host.empty()) item["bind_host"] = s.bind_host;
    if (s.port > 0) item["port"] = s.port;
    if (!s.server_host.empty()) item["server_host"] = s.server_host;
    if (s.created_at > 0) item["created_at"] = static_cast<long long>(s.created_at);
    if (s.last_active > 0) item["last_active"] = static_cast<long long>(s.last_active);
    if (s.dbdir_mtime_ns) item["daidir_mtime_ns"] = s.dbdir_mtime_ns;
    if (s.dbdir_size) item["daidir_size"] = s.dbdir_size;
    if (s.dbdir_dev) item["daidir_dev"] = s.dbdir_dev;
    if (s.dbdir_inode) item["daidir_inode"] = s.dbdir_inode;
    if (s.fsdb_mtime_ns) item["fsdb_mtime_ns"] = s.fsdb_mtime_ns;
    if (s.fsdb_size) item["fsdb_size"] = s.fsdb_size;
    if (s.fsdb_dev) item["fsdb_dev"] = s.fsdb_dev;
    if (s.fsdb_inode) item["fsdb_inode"] = s.fsdb_inode;
    return item;
}

Json direct_scalar_summary(const Json& data) {
    Json summary = Json::object();
    if (!data.is_object()) return summary;
    Json existing = data.value("summary", Json::object());
    if (existing.is_object() && !existing.empty()) return existing;
    return summary;
}

bool invoke_direct_session_rpc(const Json& internal_request,
                               const std::string& sid,
                               Json& response) {
    const std::string action = internal_request.value("action", std::string());
    xdebug_engine::SessionManager manager;
    xdebug_engine::SessionInfo session_info;
    const bool have_session_info = manager.get_session(sid, session_info);

    nlohmann::json transport_request =
        xdebug_core::ordered_to_plain_json(internal_request);
    transport_request["routing"]["session_id"] = sid;

    nlohmann::json data;
    std::string status;
    std::string message;
    nlohmann::json engine_error;
    nlohmann::json timeout_containment;

    const bool sent = xdebug_engine::send_request_capture(
        sid,
        transport_request,
        data,
        status,
        message,
        engine_error,
        timeout_containment);

    auto make_internal_resp = [&](bool ok) {
        Json out;
        out["api_version"] = xdebug_core::kInternalApiVersion;
        std::string request_id;
        if (internal_request.contains("observability") &&
            internal_request["observability"].is_object() &&
            internal_request["observability"].contains("request_id") &&
            internal_request["observability"]["request_id"].is_string()) {
            request_id =
                internal_request["observability"]["request_id"].get<std::string>();
        }
        out["request_id"] = request_id;
        out["ok"] = ok;
        out["action"] = action;
        out["tool"] = xdebug::tool_metadata();
        out["session"] = nullptr;
        out["summary"] = Json::object();
        out["data"] = Json::object();
        out["error"] = nullptr;
        return out;
    };

    if (!sent) {
        Json err_obj;
        if (!engine_error.is_null()) {
            err_obj = xdebug_core::normalize_diagnostic_error(
                xdebug_core::plain_to_ordered_json(engine_error), "handler");
        } else if (status == "transport_timeout") {
            Json evidence = {
                {"code", "ENGINE_TIMEOUT"},
                {"message", "internal engine request exceeded limits.timeout_ms"},
                {"recoverable", true},
                {"error_layer", "transport"},
                {"session_id", sid},
            };
            const Json limits = internal_request.value("limits", Json::object());
            if (limits.is_object() && limits.contains("timeout_ms")) {
                evidence["timeout_ms"] = limits["timeout_ms"];
            }
            if (timeout_containment.is_object()) {
                const Json tc = xdebug_core::plain_to_ordered_json(timeout_containment);
                for (auto it = tc.begin(); it != tc.end(); ++it) {
                    evidence[it.key()] = it.value();
                }
            }
            err_obj = xdebug_core::normalize_diagnostic_error(evidence, "transport");
        } else {
            Json evidence = {
                {"code", "SESSION_UNHEALTHY"},
                {"message", message.empty() ? status : message},
                {"recoverable", true},
                {"error_layer", "transport"},
                {"session_id", sid},
            };
            const std::string mode = direct_session_mode(session_info);
            if (!mode.empty()) evidence["session_mode"] = mode;
            if (!session_info.transport.empty()) {
                evidence["session_transport"] = session_info.transport;
            }
            const std::string health = status.empty() ? "transport_failed" : status;
            evidence["health_status"] = health;
            evidence["cause_code"] = health == "process_exited"
                ? "ENGINE_PROCESS_EXITED"
                : "ENGINE_TRANSPORT_FAILED";
            evidence["next_actions"] = Json::array({
                "Call session.doctor for session " + sid + " to inspect health",
                "Call session.close with mode=force to clean up the session",
                "Reopen the session after the cause is fixed"
            });
            err_obj = xdebug_core::normalize_diagnostic_error(evidence, "transport");
        }
        Json raw = make_internal_resp(false);
        raw["summary"] = {
            {"status", "error"},
            {"error_code", err_obj.value("code", std::string("ACTION_FAILED"))},
        };
        raw["data"] = nullptr;
        raw["error"] = err_obj;
        response = normalize_engine_response(std::move(raw));
        return true;
    }

    Json ordered_data = xdebug_core::plain_to_ordered_json(data);
    Json raw = make_internal_resp(true);
    if (have_session_info) raw["session"] = direct_session_to_json(session_info);
    if (ordered_data.is_object() && ordered_data.contains("__xout") &&
        ordered_data["__xout"].is_string()) {
        raw["__xout"] = ordered_data["__xout"];
        ordered_data.erase("__xout");
    }
    if (ordered_data.is_object() && ordered_data.contains("warnings") &&
        ordered_data["warnings"].is_array()) {
        raw["warnings"] = ordered_data["warnings"];
        ordered_data.erase("warnings");
    }
    raw["summary"] = direct_scalar_summary(ordered_data);
    if (ordered_data.is_object() && ordered_data.contains("summary")) {
        ordered_data.erase("summary");
    }
    raw["data"] = std::move(ordered_data);
    response = normalize_engine_response(std::move(raw));
    return true;
}

} // namespace

EngineAdapter::EngineAdapter(const std::string& executable_dir)
    : executable_dir_(executable_dir) {}

std::string EngineAdapter::engine_path() const {
    return executable_dir_ + "/libexec/xdebug-engine";
}

std::string EngineAdapter::engine_workdir() const {
    return runtime_work_dir("engine");
}

bool EngineAdapter::invoke(const Json& public_request,
                           const Json& resolved_target,
                           const Json& observability,
                           Json& response,
                           Json& error,
                           bool wants_xout) const {
    const std::string component = "engine";
    const std::string log_sid =
        request_session_id_for_log(resolved_target.empty()
            ? public_request
            : Json{{"target", resolved_target}});
    const std::string path = engine_path();

    Json internal_request;
    try {
        const std::string action = public_request.value("action", std::string());
        Json routing = xdebug_core::internal_routing_from_target(resolved_target);
        if (!wants_xout && !routing.empty() && action.compare(0, 8, "session.") != 0) {
            routing["output_format"] = "json";
        }
        internal_request = xdebug_core::make_internal_request(
            public_request,
            routing,
            observability);
    } catch (const std::exception& e) {
        const std::string message =
            "failed to build strict internal request";
        error = xdebug_core::DiagnosticErrorBuilder::internal(
                    "INTERNAL_REQUEST_PROJECTION_FAILED",
                    message)
                    .to_json();
        xdebug_core::log_lifecycle_event(
            component,
            log_sid,
            "engine.request_projection_failed",
            false,
            {{"message", message},
             {"exception", e.what()},
             {"action", public_request.value("action", std::string())},
             {"observability", observability}});
        return false;
    }

    if (eligible_for_direct_session_rpc(public_request, resolved_target, path)) {
        const std::string sid =
            resolved_target["session_id"].get<std::string>();
        return invoke_direct_session_rpc(internal_request, sid, response);
    }

    const std::string workdir = engine_workdir();
    if (!ensure_runtime_work_dir(workdir)) {
        const std::string message =
            std::string("failed to create engine working directory: ") +
            workdir;
        error = xdebug_core::DiagnosticErrorBuilder::transport(
                    "ENGINE_WORKDIR_FAILED",
                    message)
                    .to_json();
        xdebug_core::log_lifecycle_event(component, log_sid, "engine.workdir_failed", false,
                                         {{"workdir", workdir}, {"engine_path", path}});
        return false;
    }

    std::string stdin_text = internal_request.dump();
    stdin_text.push_back('\n');

    ProcessRequest process_req;
    process_req.executable = path;
    process_req.argv = {"ai", "query", "-"};
    process_req.stdin_text = stdin_text;
    process_req.working_dir = workdir;
    const int public_timeout_ms =
        public_request.value("limits", Json::object())
            .value("timeout_ms", 0);
    process_req.timeout_ms = public_timeout_ms;
    const bool direct_resource =
        !resolved_target.contains("session_id") &&
        (resolved_target.contains("daidir") ||
         resolved_target.contains("fsdb"));
    if (direct_resource) {
        process_req.termination_grace_ms =
            kDirectResourceTerminationGraceMs;
    } else if (resolved_target.contains("session_id") &&
               public_timeout_ms > 0 &&
               public_timeout_ms <=
                   std::numeric_limits<int>::max() -
                       kSessionDiagnosticCompletionGraceMs) {
        // The helper enforces the public deadline on its session socket.  Give
        // it a small, non-operational completion window to persist the timeout
        // event and serialize the canonical error before the parent kills it.
        process_req.timeout_ms =
            public_timeout_ms + kSessionDiagnosticCompletionGraceMs;
    }

    xdebug_core::log_lifecycle_event(
        component,
        log_sid,
        "engine.spawning",
        true,
        {{"engine_path", path},
         {"workdir", workdir},
         {"action", public_request.value("action", std::string())},
         {"termination_grace_ms", process_req.termination_grace_ms},
         {"observability", observability}});

    ProcessRunner runner;
    ProcessResult result = runner.run(process_req);

    if (result.timed_out) {
        const std::string message =
            "internal engine request exceeded limits.timeout_ms";
        error = xdebug_core::DiagnosticErrorBuilder::transport(
                    "ENGINE_TIMEOUT",
                    message)
                    .to_json();
        error["timeout_ms"] = public_timeout_ms;
        xdebug_core::log_lifecycle_event(component, log_sid, "engine.process_timeout", false,
                                         {{"timeout_ms", public_timeout_ms},
                                          {"process_timeout_ms", process_req.timeout_ms},
                                          {"message", message}, {"engine_path", path},
                                          {"stderr_bytes", result.stderr_text.size()}});
        return false;
    }

    if (!result.stdout_text.empty()) {
        try {
            Json parsed = Json::parse(result.stdout_text);
            if (parsed.is_object()) {
                response = normalize_engine_response(std::move(parsed));
                Json ctx = {{"action", public_request.value("action", std::string())},
                            {"ok", response.value("ok", false)},
                            {"exit_status", result.exit_code}};
                if (!observability.empty()) ctx["observability"] = observability;
                xdebug_core::log_lifecycle_event(component, log_sid, "engine.completed",
                                                 response.value("ok", true), ctx);
                return true;
            }
        } catch (const std::exception&) {
            // Fall through to stderr / invalid-response diagnostics below.
        }
    }

    if (result.exit_code != 0 && !result.stderr_text.empty()) {
        const std::string message =
            "internal engine process failed before returning a response";
        error = xdebug_core::DiagnosticErrorBuilder::internal(
                    "INTERNAL_ENGINE_FAILED",
                    message)
                    .to_json();
        error["exit_status"] = result.exit_code;
        xdebug_core::log_lifecycle_event(component, log_sid, "engine.process_failed", false,
                                         {{"exit_code", result.exit_code}, {"message", message},
                                          {"stderr_bytes", result.stderr_text.size()},
                                          {"engine_path", path}});
        return false;
    }

    try {
        response = normalize_engine_response(Json::parse(result.stdout_text));
    } catch (const std::exception& e) {
        const std::string message =
            "internal engine returned an invalid response (exit=" +
            std::to_string(result.exit_code) + ")";
        error = xdebug_core::DiagnosticErrorBuilder::internal(
                    "INTERNAL_ENGINE_RESPONSE_INVALID",
                    message)
                    .to_json();
        Json ctx = {{"message", message},
                    {"exception", e.what()},
                    {"raw_response", result.stdout_text},
                    {"action", public_request.value("action", std::string())},
                    {"exit_status", result.exit_code}};
        xdebug_core::log_lifecycle_event(component, log_sid, "engine.response_parse_failed", false, ctx);
        return false;
    }

    Json ctx = {{"action", public_request.value("action", std::string())},
                {"ok", response.value("ok", false)},
                {"exit_status", result.exit_code}};
    if (!observability.empty()) ctx["observability"] = observability;
    xdebug_core::log_lifecycle_event(component, log_sid, "engine.completed",
                                     response.value("ok", true), ctx);
    return true;
}

} // namespace xdebug
