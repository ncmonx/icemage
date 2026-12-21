#include "user_identity.hpp"
#include "exec_utils.hpp"
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace icmg::core {

namespace {

namespace fs = std::filesystem;

std::string trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return "";
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::string lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// git value: strip an unquoted trailing # / ; comment, then the quotes.
std::string gitValue(const std::string& raw) {
    std::string out;
    bool quoted = false;
    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c == '\\' && i + 1 < raw.size()) { out += raw[++i]; continue; }
        if (c == '"') { quoted = !quoted; continue; }
        if (!quoted && (c == '#' || c == ';')) break;
        out += c;
    }
    return trim(out);
}

std::optional<std::string> readFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return std::nullopt;
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

fs::path envPath(const char* name) {
    const char* v = std::getenv(name);
    return (v && *v) ? fs::path(v) : fs::path();
}

// git's $HOME: HOME if set (Git for Windows honors it too), else USERPROFILE.
fs::path gitHome() {
    fs::path h = envPath("HOME");
#ifdef _WIN32
    if (h.empty()) h = envPath("USERPROFILE");
#endif
    return h;
}

// Repo-local config for the cwd. *opaque = a layout we do not parse here
// (GIT_DIR set, or .git is a file: worktree / submodule).
fs::path localConfig(bool* opaque) {
    if (!envPath("GIT_DIR").empty()) { *opaque = true; return {}; }
    std::error_code ec;
    fs::path dir = fs::current_path(ec);
    if (ec) return {};
    for (int depth = 0; depth < 64 && !dir.empty(); ++depth) {
        fs::path git = dir / ".git";
        if (fs::is_directory(git, ec)) return git / "config";
        if (fs::exists(git, ec)) { *opaque = true; return {}; }
        fs::path parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return {};
}

std::string spawnGitEmail() {
    try {
        auto res = safeExecShell("git config user.email", false, 3000);
        if (res.exit_code == 0) {
            std::string s = trim(res.out);
            if (!s.empty()) return s;
        }
    } catch (...) {}
    return "";
}

// Env vars that change which config git reads: only git can resolve them.
bool gitEnvOverride() {
    for (const char* v : {"GIT_CONFIG_GLOBAL", "GIT_CONFIG_SYSTEM", "GIT_CONFIG_COUNT",
                          "GIT_CONFIG_PARAMETERS", "GIT_CONFIG"})
        if (!envPath(v).empty()) return true;
    return false;
}

std::string resolveGitEmail() {
    bool needs_git = gitEnvOverride();
    if (needs_git) return spawnGitEmail();
    std::vector<fs::path> files;               // highest precedence first
    files.push_back(localConfig(&needs_git));
    fs::path home = gitHome();
    if (!home.empty()) files.push_back(home / ".gitconfig");
    fs::path xdg = envPath("XDG_CONFIG_HOME");
    if (!xdg.empty()) files.push_back(xdg / "git" / "config");
    else if (!home.empty()) files.push_back(home / ".config" / "git" / "config");

    for (const auto& p : files) {
        if (p.empty()) continue;
        auto text = readFile(p);
        if (!text) continue;
        bool inc = false;
        auto email = gitConfigUserEmail(*text, &inc);
        // An include can override what this file says, so let git decide.
        if (inc) { needs_git = true; break; }
        if (email && !email->empty()) {
            if (!needs_git) return *email;
            break;   // a higher-precedence layout we could not read: ask git
        }
    }
    // Not in local/global/xdg: it may still live in the system config,
    // whose path depends on the git install -- let git answer (rare path).
    return spawnGitEmail();
}

}  // namespace

std::optional<std::string> gitConfigUserEmail(const std::string& text, bool* has_include) {
    if (has_include) *has_include = false;
    std::optional<std::string> email;
    std::string section;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == ';') continue;
        if (t[0] == '[') {
            size_t close = t.find(']');
            std::string hdr = trim(t.substr(1, close == std::string::npos ? std::string::npos : close - 1));
            size_t sp = hdr.find_first_of(" \t\"");
            std::string base = lower(sp == std::string::npos ? hdr : hdr.substr(0, sp));
            if ((base == "include" || base == "includeif") && has_include) *has_include = true;
            // `[user "x"]` is user.x.email, not user.email.
            section = (sp == std::string::npos) ? base : base + ".sub";
            // `[user] email = x` on the header line is legal git syntax.
            if (close == std::string::npos) continue;
            t = trim(t.substr(close + 1));
            if (t.empty()) continue;
        }
        if (section != "user") continue;
        size_t eq = t.find('=');
        std::string key = lower(trim(t.substr(0, eq)));
        if (key != "email" || eq == std::string::npos) continue;
        email = gitValue(t.substr(eq + 1));
    }
    return email;
}

const std::string& currentUser() {
    static std::string cached = []() {
        const char* env = std::getenv("ICMG_USER");
        if (env && *env) return std::string(env);
        std::string email = resolveGitEmail();
        return email.empty() ? std::string("anonymous") : email;
    }();
    return cached;
}

} // namespace icmg::core
