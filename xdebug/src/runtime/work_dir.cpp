#include "runtime/work_dir.h"

#include "common/path_utils.h"

#include <limits.h>
#include <unistd.h>

namespace xdebug {

std::string runtime_work_dir(const std::string& component) {
    return xdebug_core::state_root() + "/work/" + component;
}

bool ensure_runtime_work_dir(const std::string& path) {
    return xdebug_core::ensure_dir_tree(path);
}

ScopedRuntimeWorkDir::ScopedRuntimeWorkDir(const std::string& component)
    : path_(runtime_work_dir(component)), changed_(false) {
    char cwd[PATH_MAX] = {};
    if (!getcwd(cwd, sizeof(cwd)) || !ensure_runtime_work_dir(path_)) return;
    previous_ = cwd;
    changed_ = chdir(path_.c_str()) == 0;
}

ScopedRuntimeWorkDir::~ScopedRuntimeWorkDir() {
    if (changed_) chdir(previous_.c_str());
}

bool ScopedRuntimeWorkDir::ok() const {
    return changed_;
}

const std::string& ScopedRuntimeWorkDir::path() const {
    return path_;
}

} // namespace xdebug
