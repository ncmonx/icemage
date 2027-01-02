#include "hook_refresh.hpp"
#include "init_imports.hpp"
#include "../core/scoped_env.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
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

// Comparable form: forward slashes, no `.`/`..`, no trailing slash, lower case
// (top-level temp names and Windows paths are case-insensitive).
std::string comparablePath(const std::string& path) {
    std::string s = path;
    std::replace(s.begin(), s.end(), '\\', '/');
    s = fs::path(s).lexically_normal().generic_string();
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

bool isInside(const std::string& path, const std::string& root) {
    if (root.empty() || path.compare(0, root.size(), root) != 0) return false;
    return path.size() == root.size() || path[root.size()] == '/';
}

bool insideAny(const std::string& path, const std::vector<std::string>& roots) {
    return std::any_of(roots.begin(), roots.end(), [&](const std::string& r) {
        return isInside(path, comparablePath(r));
    });
}

// First folder below the drive or root: "c:/temp/x" -> "temp".
std::string topFolder(const std::string& path) {
    const size_t slash = path.find('/');
    if (slash == std::string::npos) return "";
    return path.substr(slash + 1, path.find('/', slash + 1) - slash - 1);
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

SkipRoots machineSkipRoots() {
    SkipRoots roots;
    std::error_code ec;
    const fs::path tmp = fs::temp_directory_path(ec);
    if (!ec && !tmp.empty()) {
        roots.temp.push_back(tmp.string());
        // %TEMP% may be a short (8.3) name or a symlink; projects are registered
        // by their real path.
        const fs::path real = fs::canonical(tmp, ec);
        if (!ec) roots.temp.push_back(real.string());
    }
#ifdef _WIN32
    if (const char* win = std::getenv("SystemRoot")) roots.system.push_back(win);
#endif
    return roots;
}

std::string refreshSkipReason(const std::string& path, const SkipRoots& roots) {
    const std::string p = comparablePath(path);
    if (insideAny(p, roots.system)) return "system folder";
    const std::string top = topFolder(p);
    if (top == "temp" || top == "tmp" || insideAny(p, roots.temp)) return "temporary folder";
    return "";
}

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
