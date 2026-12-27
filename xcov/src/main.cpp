#include "actions/dispatch.h"
#include "api/protocol.h"
#include "api/schema.h"
#include "core/errors.h"
#include "core/limits.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <unistd.h>

namespace {

void peek_request_fields(const std::string& text, std::string& request_id,
                         std::string& action) {
    try {
        nlohmann::json parsed = nlohmann::json::parse(text);
        if (!parsed.is_object()) return;
        if (parsed.contains("request_id") && parsed["request_id"].is_string() &&
            !parsed["request_id"].get<std::string>().empty()) {
            request_id = parsed["request_id"].get<std::string>();
        }
        if (parsed.contains("action") && parsed["action"].is_string()) {
            action = parsed["action"].get<std::string>();
        }
    } catch (...) {
    }
}

std::string read_stream(std::istream& in) {
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

std::string trim_line(const std::string& text) {
    std::size_t start = 0;
    std::size_t end = text.size();
    while (start < end && (text[start] == '\n' || text[start] == '\r')) ++start;
    while (end > start && (text[end - 1] == '\n' || text[end - 1] == '\r')) --end;
    return text.substr(start, end - start);
}

bool read_line_bounded(std::istream& in, std::string& line, bool& too_large) {
    line.clear();
    too_large = false;
    bool saw_any = false;
    char ch = '\0';
    while (in.get(ch)) {
        saw_any = true;
        if (ch == '\n') return true;
        if (!too_large) {
            if (line.size() < xcov::kMaxRequestBytes + 2) {
                line.push_back(ch);
            } else {
                too_large = true;
                line.clear();
            }
        }
    }
    return saw_any;
}

xcov::Error enrich_cli_error(const std::string& action, const xcov::Error& exc) {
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
        !action.empty()) {
        try {
            const auto& catalog = xcov::SchemaCatalog::instance();
            if (catalog.has_action(action)) {
                const auto& request_schema = catalog.request_schema(action);
                if (request_schema.is_object() &&
                    request_schema.contains("x-correct-example")) {
                    detail["correct_example"] = request_schema["x-correct-example"];
                }
            }
        } catch (const std::exception&) {
        }
    }
    return xcov::Error(exc.code(), exc.message(), detail);
}

int run_once(xcov::Dispatcher& dispatcher, const std::string& text, bool json_output) {
    std::string request_id = "req-unknown";
    std::string action;
    nlohmann::json rsp;
    try {
        peek_request_fields(text, request_id, action);
        nlohmann::json req = xcov::parse_request(text);
        request_id = req.contains("request_id") && req["request_id"].is_string()
            ? req["request_id"].get<std::string>() : "req-unknown";
        action = req.contains("action") && req["action"].is_string()
            ? req["action"].get<std::string>() : std::string();
        rsp = dispatcher.dispatch(req);
    } catch (const xcov::Error& exc) {
        rsp = xcov::error_response(action, request_id, enrich_cli_error(action, exc));
    } catch (const std::exception& exc) {
        rsp = xcov::error_response(action, request_id,
                                   xcov::Error("INTERNAL_ERROR", exc.what()));
    }
    if (json_output) {
        std::cout << xcov::json_dumps(rsp) << "\n";
    } else {
        std::cout << xcov::render_xout(rsp);
    }
    std::cout.flush();
    return rsp.value("ok", false) ? 0 : 1;
}

int stdio_loop(xcov::Dispatcher& dispatcher) {
    nlohmann::json ready = {
        {"type", "ready"},
        {"protocol", "xcov-stdio-loop"},
        {"version", 1},
        {"pid", static_cast<long long>(::getpid())},
    };
    if (const char* fingerprint = std::getenv("XVERIF_LSF_ENV_VERIFIED_FINGERPRINT")) {
        ready["environment_fingerprint"] = fingerprint;
    }
    std::cout << xcov::json_dumps(ready) << "\n";
    std::cout.flush();

    std::string line;
    bool too_large = false;
    while (read_line_bounded(std::cin, line, too_large)) {
        const std::string text = too_large ? std::string() : trim_line(line);
        if (!too_large && text.empty()) continue;
        if (too_large || text.size() > xcov::kMaxRequestBytes) {
            nlohmann::json rsp = xcov::error_response(
                "", "req-unknown",
                xcov::Error("REQUEST_BUDGET_EXCEEDED",
                            "request exceeds the xcov transport byte budget",
                            {{"max_request_bytes", xcov::kMaxRequestBytes}}));
            nlohmann::json envelope = {
                {"request_id", "req-unknown"},
                {"ok", false},
                {"api_version", rsp.value("api_version", "xcov.v1")},
                {"action", ""},
                {"payload_format", "xout"},
                {"json", rsp},
                {"xout", xcov::render_transport_xout(rsp)},
            };
            std::cout << xcov::json_dumps(envelope) << "\n";
            std::cout.flush();
            continue;
        }
        std::string request_id = "req-unknown";
        std::string action;
        std::string payload_format = "envelope";
        nlohmann::json rsp;
        try {
            peek_request_fields(text, request_id, action);
            nlohmann::json req = xcov::parse_request(text);
            // Recover the caller's correlation id and action before validation:
            // a schema rejection is a normal action result and must still echo
            // the request id, otherwise a transport that matches responses by
            // id waits until its timeout.
            request_id = req.contains("request_id") && req["request_id"].is_string()
                ? req["request_id"].get<std::string>() : "req-unknown";
            action = req.contains("action") && req["action"].is_string()
                ? req["action"].get<std::string>() : std::string();
            // payload_format is a transport-level hint, not an action argument;
            // strip it before schema validation.
            if (req.contains("payload_format")) {
                if (!req["payload_format"].is_string()) {
                    throw xcov::Error("SCHEMA_INVALID",
                                      "payload_format must be xout, json, or envelope",
                                      {{"path", "$.payload_format"}});
                }
                payload_format = req["payload_format"].get<std::string>();
                if (payload_format != "xout" && payload_format != "json" &&
                    payload_format != "envelope") {
                    throw xcov::Error("SCHEMA_INVALID",
                                      "payload_format must be xout, json, or envelope",
                                      {{"path", "$.payload_format"}});
                }
                req.erase("payload_format");
            }
            xcov::SchemaCatalog::instance().validate_stdio_request(req);
            if (action == "stdio.quit") {
                nlohmann::json envelope = {
                    {"request_id", request_id},
                    {"ok", true},
                    {"api_version", "xcov.v1"},
                    {"action", "stdio.quit"},
                    {"payload_format", "json"},
                    {"json",
                     {{"ok", true},
                      {"api_version", "xcov.v1"},
                      {"request_id", request_id},
                      {"action", "stdio.quit"}}},
                };
                std::cout << xcov::json_dumps(envelope) << "\n";
                std::cout.flush();
                return 0;
            }
            rsp = dispatcher.dispatch(req);
        } catch (const xcov::Error& exc) {
            rsp = xcov::error_response(action, request_id, enrich_cli_error(action, exc));
        } catch (const std::exception& exc) {
            rsp = xcov::error_response(action, request_id,
                                       xcov::Error("INTERNAL_ERROR", exc.what()));
        }
        const bool ok = rsp.value("ok", false);
        const bool wants_xout = (payload_format != "json");
        const bool wants_json = (!ok || payload_format != "xout");
        nlohmann::json envelope = {
            {"request_id", request_id},
            {"ok", ok},
            {"api_version", rsp.value("api_version", std::string("xcov.v1"))},
            {"action", rsp.value("action", action)},
            {"payload_format", payload_format == "envelope" ? "xout" : payload_format},
        };
        if (wants_json) {
            envelope["json"] = rsp;
        }
        if (wants_xout) {
            std::string xout;
            try {
                xout = xcov::render_transport_xout(rsp);
            } catch (const std::exception&) {
                xout = "@xcov.error.v1\n";
            }
            envelope["xout"] = std::move(xout);
        }
        std::cout << xcov::json_dumps(envelope) << "\n";
        std::cout.flush();
    }
    return 0;
}

void print_usage() {
    std::fprintf(stderr,
                 "usage: xcov [--stdio-loop] [--once] [--json] [--request FILE] "
                 "[FILE|-]\n");
}

} // namespace

int main(int argc, char** argv) {
    bool loop = false;
    bool json_output = false;
    std::string input_arg;
    for (int index = 1; index < argc; ++index) {
        const std::string arg = argv[index];
        if (arg == "--stdio-loop") {
            loop = true;
        } else if (arg == "--once") {
            // Default mode is one-shot; accepted for CLI symmetry.
        } else if (arg == "--json") {
            json_output = true;
        } else if (arg == "--request") {
            if (index + 1 >= argc) {
                print_usage();
                return 2;
            }
            input_arg = argv[++index];
        } else if (arg == "-h" || arg == "--help") {
            print_usage();
            return 0;
        } else if (input_arg.empty()) {
            input_arg = arg;
        } else {
            print_usage();
            return 2;
        }
    }
    try {
        xcov::Dispatcher dispatcher;
        if (loop) return stdio_loop(dispatcher);
        std::string text;
        if (input_arg.empty() || input_arg == "-") {
            text = read_stream(std::cin);
        } else {
            std::ifstream in(input_arg);
            if (!in) {
                std::fprintf(stderr, "ERROR: cannot open %s\n", input_arg.c_str());
                return 2;
            }
            text = read_stream(in);
        }
        if (text.empty()) {
            print_usage();
            return 2;
        }
        return run_once(dispatcher, trim_line(text), json_output);
    } catch (const xcov::Error& exc) {
        std::fprintf(stderr, "ERROR: %s: %s\n", exc.code().c_str(), exc.what());
        return 1;
    }
}
