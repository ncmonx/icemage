#include "hook_refresh.hpp"
#include "init_imports.hpp"
#include "../core/scoped_env.hpp"

#include <filesystem>
#include <memory>
#include <sstream>

namespace fs = std::filesystem;

namespace icmg::cli {

namespace {

// Added for projects other than the current one.
constexpr const char* kOtherProjectFlags =
    "--no-backup --no-maintain --no-mirror --no-sentinel --no-auto-upgrade";

void appendWords(std::vector<std::string>& argv, const char* words) {
    std::istringstream in(words);
    for (std::string w; in >> w;) argv.push_back(w);
}

// Last non-empty line, without trailing CR / spaces.
std::string lastLine(const std::string& text) {
    std::istringstream in(text);
    std::string last;
    for (std::string line; std::getline(in, line);) {
        const size_t end = line.find_last_not_of(" \t\r");
        if (end != std::string::npos) last = line.substr(0, end + 1);
    }
    return last;
}

class ScopedCwd {
public:
    explicit ScopedCwd(const std::string& dir) {
        prev_ = fs::current_path(ec_);
        if (!ec_) fs::current_path(dir, ec_);
        entered_ = !ec_;
    }
    ~ScopedCwd() {
        std::error_code ignored;
        if (entered_) fs::current_path(prev_, ignored);
    }
    ScopedCwd(const ScopedCwd&) = delete;
    ScopedCwd& operator=(const ScopedCwd&) = delete;
    bool entered() const { return entered_; }
    std::string error() const { return ec_.message(); }

private:
    fs::path        prev_;
    std::error_code ec_;
    bool            entered_ = false;
};

}  // namespace

std::vector<std::string> hookRefreshArgv(const std::string& exe, HookRefreshScope scope) {
    std::vector<std::string> argv{exe, "init"};
    appendWords(argv, kUpdateInitRefreshFlags);
    if (scope == HookRefreshScope::OtherProject) appendWords(argv, kOtherProjectFlags);
    return argv;
}

core::ExecResult runInDir(const std::vector<std::string>& argv, const std::string& dir,
                          const EnvList& env, int timeout_ms) {
    ScopedCwd cwd(dir);
    if (!cwd.entered()) {
        core::ExecResult r;
        r.err = "cannot enter " + dir + ": " + cwd.error();
        return r;
    }
    std::vector<std::unique_ptr<core::ScopedEnv>> scopes;
    for (const auto& [name, value] : env)
        scopes.push_back(std::make_unique<core::ScopedEnv>(name, value));
    return core::safeExec(argv, false, timeout_ms);
}

std::string execFailureReason(const core::ExecResult& r) {
    std::string why = lastLine(r.err);
    if (why.empty()) why = lastLine(r.out);
    if (why.empty()) why = "no output";
    return "exit " + std::to_string(r.exit_code) + ": " + why;
}

core::ExecResult refreshProjectHooks(const std::string& exe, const std::string& dir,
                                     HookRefreshScope scope, bool skip_service) {
    // v1.18.1: ICMG_NO_AUTOSPAWN stops a service spawn cascade during the fan-out.
    EnvList env{{"ICMG_NO_AUTOSPAWN", "1"}};
    if (skip_service) env.push_back({"ICMG_SKIP_SERVICE", "1"});
    return runInDir(hookRefreshArgv(exe, scope), dir, env, kHookRefreshTimeoutMs);
}

}  // namespace icmg::cli
