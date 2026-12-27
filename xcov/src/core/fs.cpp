#include "core/fs.h"

#include "core/errors.h"

#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace xcov {

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in) {
        const int err = errno;
        throw Error("IO_ERROR", "cannot open file for reading",
                    {{"path", path},
                     {"kind", "file"},
                     {"cause", std::strerror(err)}});
    }
    std::ostringstream buf;
    buf << in.rdbuf();
    if (in.bad()) {
        const int err = errno;
        throw Error("IO_ERROR", "cannot read file",
                    {{"path", path},
                     {"kind", "file"},
                     {"cause", std::strerror(err)}});
    }
    return buf.str();
}

bool file_exists(const std::string& path) {
    std::ifstream in(path);
    return in.good();
}

std::string executable_dir(const char* argv0) {
    char buffer[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (n > 0) {
        buffer[n] = '\0';
        std::string exe(buffer);
        const std::size_t slash = exe.rfind('/');
        return slash == std::string::npos ? std::string(".") : exe.substr(0, slash);
    }
    std::string arg = argv0 ? argv0 : "";
    const std::size_t slash = arg.rfind('/');
    return slash == std::string::npos ? std::string(".") : arg.substr(0, slash);
}

std::string schema_root() {
    if (const char* override_dir = std::getenv("XVERIF_XCOV_SCHEMA_DIR")) {
        if (override_dir[0] != '\0') {
            return std::string(override_dir);
        }
    }
    if (const char* home = std::getenv("XVERIF_HOME")) {
        if (home[0] != '\0') {
            return std::string(home) + "/xcov/xcov/schemas_data/v1";
        }
    }
    return "xcov/xcov/schemas_data/v1";
}

std::string schema_path(const std::string& relative) {
    return schema_root() + "/" + relative;
}

namespace {

bool path_is_within(const std::filesystem::path& candidate,
                    const std::filesystem::path& root) {
    auto relative = candidate.lexically_relative(root);
    if (relative.empty()) return candidate == root;
    for (const auto& part : relative) {
        if (part == "..") return false;
    }
    return true;
}

bool path_has_symlink(const std::filesystem::path& candidate,
                      const std::filesystem::path& root) {
    std::error_code ignored;
    auto probe = root;
    const auto relative = candidate.lexically_relative(root);
    for (const auto& part : relative) {
        if (part.empty() || part == ".") continue;
        probe /= part;
        struct stat info {};
        if (::lstat(probe.c_str(), &info) == 0 && S_ISLNK(info.st_mode)) {
            return true;
        }
    }
    return false;
}

std::filesystem::path default_export_root() {
    std::error_code ignored;
    const auto cwd = std::filesystem::current_path(ignored);
    if (ignored) {
        throw Error("OUTPUT_PATH_CONFIG_INVALID",
                    "cannot resolve current workspace");
    }
    return cwd / ".xverif" / "xcov_exports";
}

} // namespace

std::string resolve_artifact_path(const std::string& path,
                                  bool allow_absolute_path,
                                  const std::string& invalid_arg) {
    auto unsafe_detail = [&](const std::string& expected_hint) {
        nlohmann::json detail = {
            {"invalid_arg", invalid_arg},
            {"received", path},
            {"expected", expected_hint},
            {"next_actions",
             nlohmann::json::array({
                 "Use a relative path under the default .xverif/xcov_exports root, "
                 "or pass allow_absolute_path=true under XVERIF_XCOV_EXPORT_ROOTS."
             })},
        };
        if (!path.empty()) detail["path"] = path;
        return detail;
    };
    if (path.empty() || path.find('\0') != std::string::npos) {
        throw Error("OUTPUT_PATH_UNSAFE",
                    "output path must be a non-empty string",
                    unsafe_detail("non-empty relative or allowed export path"));
    }
    const std::filesystem::path raw(path);
    if (raw.is_absolute() && !allow_absolute_path) {
        throw Error("OUTPUT_PATH_UNSAFE",
                    "absolute output path requires allow_absolute_path=true",
                    unsafe_detail("relative path or absolute path with allow_absolute_path=true"));
    }
    const auto default_root = default_export_root();
    std::vector<std::filesystem::path> roots{default_root};
    if (const char* configured = std::getenv("XVERIF_XCOV_EXPORT_ROOTS")) {
        std::string raw_roots(configured);
        std::size_t begin = 0;
        while (begin <= raw_roots.size()) {
            const std::size_t end = raw_roots.find(':', begin);
            const std::string item = raw_roots.substr(
                begin, end == std::string::npos ? std::string::npos
                                                : end - begin);
            if (item.empty() || item != item.c_str() ||
                !std::filesystem::path(item).is_absolute()) {
                throw Error("OUTPUT_PATH_CONFIG_INVALID",
                            "XVERIF_XCOV_EXPORT_ROOTS must contain absolute "
                            "non-empty paths");
            }
            std::error_code ec;
            const auto root = std::filesystem::canonical(item, ec);
            if (ec || !std::filesystem::is_directory(root, ec)) {
                throw Error("OUTPUT_PATH_CONFIG_INVALID",
                            "configured xcov export root cannot be resolved",
                            {{"root", item}});
            }
            roots.push_back(root);
            if (end == std::string::npos) break;
            begin = end + 1;
        }
    }
    std::filesystem::path lexical;
    if (raw.is_absolute()) {
        lexical = std::filesystem::absolute(raw).lexically_normal();
    } else {
        for (const auto& part : raw) {
            if (part == "..") {
                throw Error("OUTPUT_PATH_UNSAFE",
                            "output path must not contain '..'",
                            unsafe_detail("path without '..' traversal segments"));
            }
        }
        lexical = (default_root / raw).lexically_normal();
    }
    for (const auto& part : raw) {
        if (part == "..") {
            throw Error("OUTPUT_PATH_UNSAFE",
                        "output path must not contain '..'",
                        unsafe_detail("path without '..' traversal segments"));
        }
    }
    std::error_code ec;
    for (const auto& root : roots) {
        if (!path_is_within(lexical, root)) continue;
        const auto canonical_root = std::filesystem::weakly_canonical(root, ec);
        if (ec) continue;
        const auto canonical = std::filesystem::weakly_canonical(lexical, ec);
        if (ec || !path_is_within(canonical, canonical_root)) continue;
        if (path_has_symlink(lexical, root)) {
            throw Error("OUTPUT_PATH_UNSAFE",
                        "output path must not traverse a symlink",
                        unsafe_detail("path without symlink components"));
        }
        return raw.is_absolute() ? canonical.string() : lexical.string();
    }
    throw Error("OUTPUT_PATH_UNSAFE",
                "absolute output path is outside configured xcov export roots",
                unsafe_detail("path within .xverif/xcov_exports or XVERIF_XCOV_EXPORT_ROOTS"));
}

void ensure_directory(const std::string& path) {
    std::string current;
    for (std::size_t index = 0; index < path.size(); ++index) {
        current.push_back(path[index]);
        if (path[index] == '/' && current.size() > 1) {
            ::mkdir(current.c_str(), 0755);
        }
    }
    if (!path.empty()) {
        if (::mkdir(path.c_str(), 0755) != 0) {
            struct stat info;
            if (::stat(path.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) {
                throw Error("IO_ERROR", "cannot create directory",
                            {{"path", path}});
            }
        }
    }
}

void write_file(const std::string& path, const std::string& text) {
    const std::size_t slash = path.rfind('/');
    if (slash != std::string::npos && slash > 0) {
        ensure_directory(path.substr(0, slash));
    }
    std::ofstream out(path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!out) {
        const int err = errno;
        throw Error("IO_ERROR", "cannot write file",
                    {{"path", path},
                     {"kind", "file"},
                     {"cause", std::strerror(err)}});
    }
    out << text;
    if (!out) {
        const int err = errno;
        throw Error("IO_ERROR", "failed while writing file",
                    {{"path", path},
                     {"kind", "file"},
                     {"cause", std::strerror(err)}});
    }
}

} // namespace xcov
