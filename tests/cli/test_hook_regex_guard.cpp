// Hook command strings that icmg init writes into .claude/settings*.json.
//
// 1. Claude Code (Dec 2026) runs Windows hook/Bash commands with Git Bash
//    backslash rules. The anti-dup Write hook used grep -qE '\\.(cpp|hpp|h)$'
//    (C++ source "\\\\."), which reaches grep as \\. = "literal backslash then
//    any char" and never matched a .cpp path, so the hook silently did
//    nothing. Hook regexes must use [.] instead of an escaped dot.
// 2. The recall-gate "mark" step only looked at commands that START with
//    icmg, so `cd <dir> && icmg pack ...` never cleared the gate and every
//    Edit stayed blocked for the whole turn.

#include "../test_main.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path srcRoot() {
    // tests/cli/<this file> -> <repo>/src
    return fs::path(__FILE__).parent_path().parent_path().parent_path() / "src";
}

std::string readFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream os;
    os << f.rdbuf();
    return os.str();
}

// The C++ source spelling of a shell regex escaped dot inside a hook string:
// four backslashes then a dot (two after C++ unescape, which Git Bash rules
// keep as two -> grep sees "\\." = literal backslash).
const std::string kEscapedDotInHook = std::string("'") + "\\\\\\\\" + ".";

std::vector<std::string> escapedDotHookSites() {
    std::vector<std::string> hits;
    for (auto& e : fs::recursive_directory_iterator(srcRoot() / "cli")) {
        if (!e.is_regular_file()) continue;
        auto ext = e.path().extension().string();
        if (ext != ".cpp" && ext != ".hpp") continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::string line;
        int n = 0;
        while (std::getline(f, line)) {
            ++n;
            if (line.find("grep") == std::string::npos) continue;
            if (line.find(kEscapedDotInHook) == std::string::npos) continue;
            hits.push_back(e.path().filename().string() + ":" + std::to_string(n));
        }
    }
    return hits;
}

} // namespace

TEST("hook regex guard: init_cmd.cpp is visible to the guard") {
    ASSERT_TRUE(fs::exists(srcRoot() / "cli" / "commands" / "init_cmd.cpp"));
}

TEST("hook regex guard: no grep hook string uses an escaped dot (use [.])") {
    auto hits = escapedDotHookSites();
    for (auto& h : hits) std::cerr << "  escaped-dot grep in hook: " << h << "\n";
    ASSERT_EQ((int)hits.size(), 0);
}

TEST("hook regex guard: recall-gate mark skips a leading cd <dir> &&") {
    // #314: the hook bodies live in hook_templates_*.hpp; the settings
    // command strings stay in init_cmd.cpp. Check the union.
    std::string src = readFile(srcRoot() / "cli" / "commands" / "init_cmd.cpp");
    for (auto& e : fs::directory_iterator(srcRoot() / "cli"))
        if (e.path().filename().string().rfind("hook_templates_", 0) == 0)
            src += readFile(e.path());
    ASSERT_CONTAINS(src, "_cdre='^cd[[:space:]][^&;]*(&&|;)[[:space:]]*'");
    ASSERT_CONTAINS(src, "icmg recall-gate mark");
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
