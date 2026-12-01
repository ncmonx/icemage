#include "worktree_root.hpp"

#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace icmg::core {

namespace {

constexpr const char* kGitEntry      = ".git";
constexpr const char* kGitdirPrefix  = "gitdir:";
constexpr const char* kCommondirFile = "commondir";
constexpr const char* kIcmgDir       = ".icmg";
constexpr const char* kProjectDb     = "data.db";

std::string trim(std::string s) {
    const char* ws = " \t\r\n";
    s.erase(0, s.find_first_not_of(ws));
    auto e = s.find_last_not_of(ws);
    s.erase(e == std::string::npos ? 0 : e + 1);
    return s;
}

std::string firstLine(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::string line;
    if (!f || !std::getline(f, line)) return "";
    return trim(line);
}

// Relative paths in git's link files are relative to the file's directory.
fs::path resolveFrom(const fs::path& base, const std::string& value) {
    fs::path p = fs::u8path(value);
    if (p.is_relative()) p = base / p;
    std::error_code ec;
    fs::path c = fs::weakly_canonical(p, ec);
    return ec ? p.lexically_normal() : c;
}

} // namespace

std::string linkedWorktreeMainRoot(const fs::path& start) {
    std::error_code ec;
    fs::path cur = fs::weakly_canonical(start, ec);
    if (ec) cur = start;
    if (fs::is_regular_file(cur, ec)) cur = cur.parent_path();

    while (!cur.empty()) {
        fs::path git = cur / kGitEntry;
        if (fs::is_directory(git, ec)) return "";          // normal checkout
        if (fs::is_regular_file(git, ec)) {
            std::string line = firstLine(git);
            if (line.rfind(kGitdirPrefix, 0) != 0) return "";
            fs::path gitdir = resolveFrom(cur, trim(line.substr(std::string(kGitdirPrefix).size())));
            std::string common = firstLine(gitdir / kCommondirFile);
            if (common.empty()) return "";                  // submodule, not a worktree
            fs::path commonDir = resolveFrom(gitdir, common);
            if (commonDir.filename() != kGitEntry) return ""; // bare repo: no main checkout
            return commonDir.parent_path().string();
        }
        fs::path parent = cur.parent_path();
        if (parent == cur) break;
        cur = parent;
    }
    return "";
}

std::string sharedWorktreeDbPath(const fs::path& start) {
    std::string main = linkedWorktreeMainRoot(start);
    if (main.empty()) return "";
    fs::path db = fs::path(main) / kIcmgDir / kProjectDb;
    std::error_code ec;
    return fs::exists(db, ec) ? db.string() : "";
}

} // namespace icmg::core
