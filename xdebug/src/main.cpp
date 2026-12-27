#include "api/dispatcher.h"
#include "api/help_text.h"
#include "api/request_parser.h"
#include "api/response.h"
#include "api/stdio_loop.h"
#include "api/xout_renderer.h"
#include "common/env_config.h"
#include "common/path_utils.h"
#include "core/diagnostic_error.h"
#include "core/session/transport_common.h"
#include "logging/action_log.h"
#include "process/process_runner.h"

#include <csignal>
#include <deque>
#include <dirent.h>
#include <fstream>
#include <cstdlib>
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <vector>

namespace {

bool read_bounded_stream(std::istream& input,
                         std::string& out,
                         std::size_t max_bytes,
                         std::size_t& received_bytes,
                         bool& too_large) {
    out.clear();
    received_bytes = 0;
    too_large = false;
    char buf[8192];
    while (input.read(buf, sizeof(buf)) || input.gcount() > 0) {
        const std::size_t n = static_cast<std::size_t>(input.gcount());
        received_bytes += n;
        if (too_large) continue;
        if (out.size() + n > max_bytes) {
            too_large = true;
            out.clear();
            continue;
        }
        out.append(buf, n);
    }
    return !too_large;
}

std::string redact_plain_text_line(const std::string& line) {
    std::string out;
    out.reserve(line.size());
    size_t i = 0;
    while (i < line.size()) {
        const bool at_path_start =
            line[i] == '/' &&
            (i == 0 ||
             std::isspace(static_cast<unsigned char>(line[i - 1])) ||
             line[i - 1] == '=' || line[i - 1] == ':' ||
             line[i - 1] == '"' || line[i - 1] == '\'' ||
             line[i - 1] == '(' || line[i - 1] == '[' ||
             line[i - 1] == ',');
        if (at_path_start && i + 1 < line.size() &&
            !std::isspace(static_cast<unsigned char>(line[i + 1])) &&
            line[i + 1] != '/') {
            size_t end = i + 1;
            while (end < line.size() &&
                   !std::isspace(static_cast<unsigned char>(line[end])) &&
                   line[end] != '"' && line[end] != '\'' &&
                   line[end] != ')' && line[end] != ']' &&
                   line[end] != ',' && line[end] != ';') {
                ++end;
            }
            const std::string token = line.substr(i, end - i);
            xdebug_core::Json wrapped = {{"path", token}};
            const xdebug_core::Json redacted = xdebug_core::sanitize_for_log(wrapped);
            out += redacted.value("path", std::string("<path:redacted>"));
            i = end;
            continue;
        }
        out.push_back(line[i]);
        ++i;
    }
    return out;
}

enum class OutputFormat { Xout, Json };

struct CliOptions {
    OutputFormat format = OutputFormat::Xout;
    std::string input_arg;
};

bool env_wants_json() {
    return xdebug_core::env_raw_string("XVERIF_OUTPUT") == "json";
}

void print_response(const xdebug::Json& response, OutputFormat format) {
    if (format == OutputFormat::Json) {
        std::cout << response.dump(2) << "\n";
    } else {
        std::cout << xdebug::render_xout_response(response);
    }
}

void print_response(const xdebug::Json& response, OutputFormat format,
                    const std::string& handler_xout) {
    if (format == OutputFormat::Json)
        std::cout << response.dump(2) << "\n";
    else
        std::cout << xdebug::render_xout_response(response, handler_xout);
}

std::string executable_dir() {
    char path[4096] = {};
    ssize_t length = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (length <= 0) return ".";
    std::string full(path, static_cast<size_t>(length));
    size_t slash = full.rfind('/');
    return slash == std::string::npos ? "." : full.substr(0, slash);
}

std::string parent_dir(const std::string& path) {
    size_t slash = path.rfind('/');
    if (slash == std::string::npos) return ".";
    if (slash == 0) return "/";
    return path.substr(0, slash);
}

bool file_exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

bool ensure_dir(const std::string& path) {
    if (path.empty()) return false;
    if (mkdir(path.c_str(), 0700) == 0) return true;
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool ensure_dir_recursive(const std::string& path) {
    if (path.empty()) return false;
    std::string cur;
    size_t i = 0;
    if (path[0] == '/') {
        cur = "/";
        i = 1;
    }
    while (i <= path.size()) {
        size_t slash = path.find('/', i);
        std::string part = path.substr(i, slash == std::string::npos ? std::string::npos : slash - i);
        if (!part.empty()) {
            if (cur.size() > 1) cur += "/";
            cur += part;
            if (!ensure_dir(cur)) return false;
        }
        if (slash == std::string::npos) break;
        i = slash + 1;
    }
    return true;
}

long long file_size(const std::string& path) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return -1;
    return static_cast<long long>(st.st_size);
}

std::string xdebug_home_from_session(const std::string& session_id) {
    std::string public_dir = xdebug_core::public_session_dir(session_id);
    return parent_dir(parent_dir(public_dir));
}

std::string component_session_dir(const std::string& component, const std::string& session_id) {
    std::string path = xdebug_core::component_log_path(component, session_id, "lifecycle");
    for (int i = 0; i < 4; ++i) path = parent_dir(path);
    return path;
}

void collect_log_files(const std::string& root,
                       std::vector<std::string>& files) {
    DIR* dir = opendir(root.c_str());
    if (!dir) return;
    while (dirent* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        const std::string path = root + "/" + name;
        struct stat st;
        if (lstat(path.c_str(), &st) != 0) continue;
        constexpr const char kNdjsonSuffix[] = ".ndjson";
        constexpr size_t kNdjsonSuffixLen = sizeof(kNdjsonSuffix) - 1;
        if (S_ISDIR(st.st_mode)) {
            collect_log_files(path, files);
        } else if (S_ISREG(st.st_mode) &&
                   ((name.size() >= kNdjsonSuffixLen &&
                     name.compare(name.size() - kNdjsonSuffixLen,
                                  kNdjsonSuffixLen, kNdjsonSuffix) == 0) ||
                     name == "npi_startup.log")) {
            files.push_back(path);
        }
    }
    closedir(dir);
}

std::vector<std::string> session_log_files(const xdebug::Json& paths) {
    std::vector<std::string> files;
    collect_log_files(paths["public_session"].get<std::string>(), files);
    collect_log_files(paths["engine_session"].get<std::string>(), files);
    std::sort(files.begin(), files.end());
    files.erase(std::unique(files.begin(), files.end()), files.end());
    return files;
}

xdebug::Json log_paths_for_session(const std::string& session_id) {
    xdebug::Json paths;
    paths["public_session"] = xdebug_core::public_session_dir(session_id);
    paths["public_actions"] = xdebug_core::public_action_log_path(session_id);
    paths["public_stdio"] = xdebug_core::public_stdio_log_path(session_id);
    paths["engine_session"] = component_session_dir("engine", session_id);
    paths["engine_lifecycle"] = xdebug_core::component_log_path("engine", session_id, "lifecycle");
    paths["engine_transport"] = xdebug_core::component_log_path("engine", session_id, "transport");
    paths["engine_crash_marker"] = xdebug_core::component_log_path("engine", session_id, "crash_marker");
    paths["engine_npi_startup"] =
        parent_dir(paths["engine_lifecycle"].get<std::string>()) + "/npi_startup.log";
    paths["engine_log_health"] = parent_dir(paths["engine_lifecycle"].get<std::string>()) + "/log_health.ndjson";
    paths["public_log_health"] = parent_dir(paths["public_actions"].get<std::string>()) + "/log_health.ndjson";
    return paths;
}

xdebug::Json log_doctor_response(const std::string& session_id) {
    xdebug::Json response;
    response["ok"] = true;
    response["action"] = "log.doctor";
    response["summary"] = {{"session_id", session_id}};
    xdebug::Json paths = log_paths_for_session(session_id);
    xdebug::Json rows = xdebug::Json::array();
    for (auto it = paths.begin(); it != paths.end(); ++it) {
        std::string path = it.value().get<std::string>();
        rows.push_back({{"name", it.key()}, {"path", path}, {"exists", file_exists(path)}, {"bytes", file_size(path)}});
    }
    for (const std::string& path : session_log_files(paths)) {
        rows.push_back({{"name", "owner_shard"}, {"path", path},
                        {"exists", true}, {"bytes", file_size(path)}});
    }
    response["data"] = {{"logs", rows}};
    return response;
}

void print_log_tail_file(const std::string& name, const std::string& path, int lines) {
    std::ifstream in(path.c_str());
    if (!in) return;
    std::deque<std::string> tail;
    std::string line;
    while (std::getline(in, line)) {
        tail.push_back(line);
        while (static_cast<int>(tail.size()) > lines) tail.pop_front();
    }
    if (tail.empty()) return;
    std::cout << "== " << name << " " << path << " ==\n";
    for (const auto& item : tail) std::cout << item << "\n";
}

int run_log_tail(const std::string& session_id, int lines) {
    xdebug::Json paths = log_paths_for_session(session_id);
    for (const std::string& path : session_log_files(paths)) {
        print_log_tail_file("owner_shard", path, lines);
    }
    return 0;
}

int run_log_bundle(const std::string& session_id, const std::string& out_path) {
    std::string home = xdebug_home_from_session(session_id);
    xdebug::Json paths = log_paths_for_session(session_id);
    std::vector<std::string> rels;
    for (const char* name : {"public_session", "engine_session"}) {
        std::string path = paths[name].get<std::string>();
        if (file_exists(path) && path.compare(0, home.size() + 1, home + "/") == 0) {
            rels.push_back(path.substr(home.size() + 1));
        }
    }
    if (rels.empty()) {
        std::cerr << "no log directories found for session: " << session_id << "\n";
        return 1;
    }
    xdebug::ProcessRequest req;
    req.executable = "tar";
    req.argv.push_back("-czf");
    req.argv.push_back(out_path);
    req.argv.push_back("-C");
    req.argv.push_back(home);
    for (const auto& rel : rels) req.argv.push_back(rel);
    req.timeout_ms = 30000;
    xdebug::ProcessResult result = xdebug::ProcessRunner().run(req);
    if (result.exit_code != 0) {
        std::cerr << result.stderr_text;
        return result.exit_code == 0 ? 1 : result.exit_code;
    }
    std::cout << out_path << "\n";
    return 0;
}

bool write_redacted_log_copy(const std::string& source, const std::string& dest) {
    std::ifstream in(source.c_str());
    if (!in) return false;
    if (!ensure_dir_recursive(parent_dir(dest))) return false;
    std::ofstream out(dest.c_str(), std::ios::trunc);
    if (!out) return false;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) {
            out << "\n";
            continue;
        }
        try {
            xdebug_core::Json j = xdebug_core::Json::parse(line);
            out << xdebug_core::sanitize_for_log(j).dump() << "\n";
        } catch (...) {
            out << redact_plain_text_line(line) << "\n";
        }
    }
    return true;
}

void remove_dir_recursive(const std::string& root) {
    DIR* dir = opendir(root.c_str());
    if (!dir) {
        unlink(root.c_str());
        return;
    }
    while (dirent* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        const std::string path = root + "/" + name;
        struct stat st;
        if (lstat(path.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            remove_dir_recursive(path);
        } else {
            unlink(path.c_str());
        }
    }
    closedir(dir);
    rmdir(root.c_str());
}

int run_redacted_log_bundle(const std::string& session_id, const std::string& out_path) {
    const char* old_mode_env = std::getenv("XDEBUG_LOG_PATH_MODE");
    const bool had_old_mode = old_mode_env != nullptr;
    const std::string old_mode = had_old_mode ? std::string(old_mode_env) : std::string();
    const char* old_redact_env = std::getenv("XDEBUG_LOG_REDACT");
    const bool had_old_redact = old_redact_env != nullptr;
    const std::string old_redact = had_old_redact ? std::string(old_redact_env) : std::string();
    const char* old_max_bytes_env = std::getenv("XDEBUG_LOG_MAX_BYTES");
    const bool had_old_max_bytes = old_max_bytes_env != nullptr;
    const std::string old_max_bytes = had_old_max_bytes ? std::string(old_max_bytes_env) : std::string();
    const char* old_max_files_env = std::getenv("XDEBUG_LOG_MAX_FILES");
    const bool had_old_max_files = old_max_files_env != nullptr;
    const std::string old_max_files = had_old_max_files ? std::string(old_max_files_env) : std::string();
    setenv("XDEBUG_LOG_PATH_MODE", "hash", 1);
    setenv("XDEBUG_LOG_REDACT", "1", 1);
    unsetenv("XDEBUG_LOG_MAX_BYTES");
    unsetenv("XDEBUG_LOG_MAX_FILES");
    std::string tmp = xdebug_core::temporary_dir() + "/xdebug-log-bundle-" + std::to_string(getpid());
    ensure_dir_recursive(tmp);
    xdebug::Json paths = log_paths_for_session(session_id);
    const std::string home = xdebug_home_from_session(session_id);
    for (const std::string& source : session_log_files(paths)) {
        if (source.compare(0, home.size() + 1, home + "/") != 0) continue;
        write_redacted_log_copy(source, tmp + "/" + source.substr(home.size() + 1));
    }
    if (had_old_mode) setenv("XDEBUG_LOG_PATH_MODE", old_mode.c_str(), 1);
    else unsetenv("XDEBUG_LOG_PATH_MODE");
    if (had_old_redact) setenv("XDEBUG_LOG_REDACT", old_redact.c_str(), 1);
    else unsetenv("XDEBUG_LOG_REDACT");
    if (had_old_max_bytes) setenv("XDEBUG_LOG_MAX_BYTES", old_max_bytes.c_str(), 1);
    else unsetenv("XDEBUG_LOG_MAX_BYTES");
    if (had_old_max_files) setenv("XDEBUG_LOG_MAX_FILES", old_max_files.c_str(), 1);
    else unsetenv("XDEBUG_LOG_MAX_FILES");

    xdebug::ProcessRequest req;
    req.executable = "tar";
    req.argv.push_back("-czf");
    req.argv.push_back(out_path);
    req.argv.push_back("-C");
    req.argv.push_back(tmp);
    req.argv.push_back(".");
    req.timeout_ms = 30000;
    xdebug::ProcessResult result = xdebug::ProcessRunner().run(req);
    remove_dir_recursive(tmp);
    if (result.exit_code != 0) {
        std::cerr << result.stderr_text;
        return result.exit_code == 0 ? 1 : result.exit_code;
    }
    std::cout << out_path << "\n";
    return 0;
}

int run_log_command(int argc, char** argv, OutputFormat format) {
    if (argc < 3) {
        std::cerr << "usage: xdebug log tail|doctor|bundle --session <id> [--lines N] [--out file]\n";
        return 1;
    }
    std::string sub(argv[2]);
    std::string session_id;
    std::string out_path;
    int lines = 40;
    bool redact = false;
    for (int i = 3; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--session" && i + 1 < argc) session_id = argv[++i];
        else if (arg == "--out" && i + 1 < argc) out_path = argv[++i];
        else if (arg == "--lines" && i + 1 < argc) lines = std::atoi(argv[++i]);
        else if (arg == "--redact") redact = true;
        else if (arg == "--json") format = OutputFormat::Json;
        else {
            std::cerr << "unknown log argument: " << arg << "\n";
            return 1;
        }
    }
    if (session_id.empty()) {
        std::cerr << "missing --session\n";
        return 1;
    }
    if (sub == "doctor") {
        print_response(log_doctor_response(session_id), format);
        return 0;
    }
    if (sub == "tail") return run_log_tail(session_id, lines <= 0 ? 40 : lines);
    if (sub == "bundle") {
        if (out_path.empty()) {
            std::cerr << "missing --out\n";
            return 1;
        }
        if (redact) return run_redacted_log_bundle(session_id, out_path);
        return run_log_bundle(session_id, out_path);
    }
    std::cerr << "unknown log subcommand: " << sub << "\n";
    return 1;
}

} // namespace

int main(int argc, char** argv) {
    std::signal(SIGPIPE, SIG_IGN);
    if (argc == 2) {
        std::string arg(argv[1]);
        if (arg == "-h" || arg == "-help" || arg == "--help") {
            std::cout << xdebug::help_text();
            return 0;
        }
    }

    CliOptions options;
    options.format = env_wants_json() ? OutputFormat::Json : OutputFormat::Xout;
    if (argc >= 2 && std::string(argv[1]) == "log") {
        return run_log_command(argc, argv, options.format);
    }
    bool stdio_loop = false;
    for (int i = 1; i < argc; ++i) {
        std::string arg(argv[i]);
        if (arg == "--stdio-loop") {
            stdio_loop = true;
        } else if (arg == "--json") {
            options.format = OutputFormat::Json;
        } else if (arg == "--text" || arg == "--xout") {
            options.format = OutputFormat::Xout;
        } else if (options.input_arg.empty()) {
            options.input_arg = arg;
        } else {
            xdebug::Json request = xdebug::Json::object();
            xdebug::Json response = xdebug::make_error(request, "", "JSON_ONLY",
                                                       "usage: xdebug [--json|--text] [request.json|-]");
            print_response(response, options.format);
            return 1;
        }
    }

    if (stdio_loop) {
        return xdebug::run_stdio_loop(executable_dir(),
                                      options.format == OutputFormat::Json);
    }

    std::string input;
    std::size_t received_bytes = 0;
    bool input_too_large = false;
    if (options.input_arg.empty() || options.input_arg == "-") {
        read_bounded_stream(
            std::cin, input, xdebug_core::kMaxSessionJsonBytes,
            received_bytes, input_too_large);
    } else {
        std::ifstream file(options.input_arg);
        if (!file) {
            xdebug::Json request = xdebug::Json::object();
            xdebug::Json response = xdebug::make_error(request, "", "INVALID_INPUT",
                                                       "failed to open JSON request file");
            print_response(response, options.format);
            return 1;
        }
        read_bounded_stream(
            file, input, xdebug_core::kMaxSessionJsonBytes,
            received_bytes, input_too_large);
    }
    if (input_too_large) {
        const xdebug::Json structured = xdebug_core::make_request_too_large_error(
            received_bytes,
            xdebug_core::kMaxSessionJsonBytes,
            "stdio",
            "CLI request payload exceeds maximum allowed size");
        xdebug::Json response = xdebug::make_error(xdebug::Json::object(), "", structured);
        print_response(response, options.format);
        return 1;
    }

    xdebug_core::LogEnvConfig log_config;
    std::string log_config_error;
    if (!xdebug_core::xdebug_log_env_config(log_config, log_config_error)) {
        const xdebug::Json structured = xdebug_core::make_invalid_config_error(
            xdebug_core::extract_env_config_key(log_config_error, "XDEBUG_LOG_PATH_MODE"),
            log_config_error);
        xdebug::Json response = xdebug::make_error(xdebug::Json::object(), "", structured);
        print_response(response, options.format);
        return 1;
    }

    try {
        xdebug::Json request;
        std::string error;
        if (!xdebug::parse_request_text(input, request, error)) {
            const xdebug::Json structured =
                xdebug_core::DiagnosticErrorBuilder::schema("INVALID_JSON", error)
                    .expected("valid JSON request object")
                    .to_json();
            xdebug::Json response = xdebug::make_error(xdebug::Json::object(), "", structured);
            xdebug_core::log_action_event("public", "xdebug", "adhoc", "", "parse_failed", false, 0,
                                          {{"error", response["error"]}});
            print_response(response, options.format);
            return 1;
        }
        const xdebug::Json envelope_error = xdebug::public_envelope_error(request);
        if (!envelope_error.is_null()) {
            const std::string action = xdebug::request_action_name(request);
            xdebug::Json response = xdebug::make_error(request, action, envelope_error);
            xdebug_core::log_action_event("public", "xdebug", "adhoc", action,
                                          "validate_failed", false, 0,
                                          {{"request", xdebug_core::sanitize_for_log(request)}, {"error", response["error"]}});
            print_response(response, options.format);
            return 1;
        }

        xdebug::Dispatcher dispatcher(executable_dir());
        xdebug::Json response = dispatcher.dispatch(
            request, xdebug::Json::object(), options.format != OutputFormat::Json);
        print_response(response, options.format, dispatcher.last_xout());
        return response.value("ok", false) ? 0 : 1;
    } catch (const nlohmann::json::exception&) {
        const xdebug::Json structured =
            xdebug_core::DiagnosticErrorBuilder::internal(
                "INTERNAL_ERROR", "request could not be processed")
                .to_json();
        xdebug::Json response = xdebug::make_error(xdebug::Json::object(), "", structured);
        print_response(response, options.format);
        return 1;
    } catch (const std::exception&) {
        const xdebug::Json structured =
            xdebug_core::DiagnosticErrorBuilder::internal(
                "INTERNAL_ERROR", "request could not be processed")
                .to_json();
        xdebug::Json response = xdebug::make_error(xdebug::Json::object(), "", structured);
        print_response(response, options.format);
        return 1;
    }
}
