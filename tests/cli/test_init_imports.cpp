// Issue #279: `icmg update --apply` (-> `init --install-hooks --force`)
// silently ran `claudemd import --slim`, rewriting a team-shared CLAUDE.md.
// The background import chain must never slim unless explicitly asked, and
// update's hook refresh must skip the imports entirely.
#include "../test_main.hpp"
#include "../../src/cli/init_imports.hpp"
#include "../../src/cli/hook_refresh.hpp"
#include "../../src/core/scoped_env.hpp"
#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

using namespace icmg::cli;

TEST("init_imports: default chain imports CLAUDE.md WITHOUT --slim") {
    auto c = initImportChain(false, " & ");
    ASSERT_CONTAINS(c, "icmg claudemd import");
    ASSERT_TRUE(c.find("--slim") == std::string::npos);
    ASSERT_CONTAINS(c, "icmg plan import");
    ASSERT_CONTAINS(c, "icmg skill index");
}

TEST("init_imports: explicit opt-in adds --slim to claudemd only") {
    auto c = initImportChain(true, "; ");
    ASSERT_CONTAINS(c, "icmg claudemd import --slim; ");
    ASSERT_CONTAINS(c, "icmg plan import; ");
    ASSERT_TRUE(c.find("plan import --slim") == std::string::npos);
}

TEST("init_imports: --no-import skips, --slim opts in") {
    ASSERT_TRUE(initImportsEnabled({"--force"}));
    ASSERT_FALSE(initImportsEnabled({"--install-hooks", "--no-import"}));
    ASSERT_FALSE(initSlimRequested({"--force"}));
    ASSERT_TRUE(initSlimRequested({"--slim"}));
}

TEST("init_imports: update hook-refresh flags never import") {
    // The exact flag string update_cmd appends to `init` must disable imports.
    std::string f = kUpdateInitRefreshFlags;
    ASSERT_CONTAINS(f, "--install-hooks");
    ASSERT_CONTAINS(f, "--no-import");
    ASSERT_TRUE(f.find("--slim") == std::string::npos);
}

// ---- v2.35.2: the refresh reaches other projects, without a shell ------------
namespace {

namespace fs = std::filesystem;

// Prints the working directory and $ICMG_TEST_RID.
std::vector<std::string> showDirAndEnv() {
#ifdef _WIN32
    const char* root = std::getenv("SystemRoot");
    return {std::string(root ? root : "C:\\Windows") + "\\System32\\cmd.exe", "/c",
            "cd & set ICMG_TEST_RID"};
#else
    return {"/bin/sh", "-c", "pwd; echo \"ICMG_TEST_RID=$ICMG_TEST_RID\""};
#endif
}

struct SpacedDir {
    fs::path path = fs::temp_directory_path() / "icmg refresh & test";
    SpacedDir() { fs::create_directories(path); }
    ~SpacedDir() { std::error_code ec; fs::remove_all(path, ec); }
};

bool has(const std::vector<std::string>& v, const std::string& s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

}  // namespace

TEST("hook_refresh: runs in a directory with spaces and passes env, also under bash") {
    // MSYSTEM is what made safeExecShell pick bash and `cd /d` fail.
    icmg::core::ScopedEnv msys("MSYSTEM", "MINGW64");
    SpacedDir dir;
    const fs::path before = fs::current_path();
    auto r = runInDir(showDirAndEnv(), dir.path.string(), {{"ICMG_TEST_RID", "yes"}}, 10000);
    ASSERT_EQ(r.exit_code, 0);
    ASSERT_CONTAINS(r.out, "icmg refresh & test");
    ASSERT_CONTAINS(r.out, "ICMG_TEST_RID=yes");
    ASSERT_TRUE(fs::current_path() == before);
    ASSERT_TRUE(std::getenv("ICMG_TEST_RID") == nullptr);
}

TEST("hook_refresh: an unusable directory fails with the reason, command not run") {
    auto r = runInDir(showDirAndEnv(), "/icmg-no-such-dir/x", {}, 10000);
    ASSERT_TRUE(r.exit_code != 0);
    ASSERT_TRUE(r.out.empty());
    ASSERT_CONTAINS(execFailureReason(r), "cannot enter /icmg-no-such-dir/x");
}

TEST("hook_refresh: argv keeps the exe whole and never imports") {
    auto cur = hookRefreshArgv("C:/a b/icmg.exe", HookRefreshScope::CurrentProject);
    ASSERT_EQ(cur[0], std::string("C:/a b/icmg.exe"));
    ASSERT_EQ(cur[1], std::string("init"));
    ASSERT_TRUE(has(cur, "--install-hooks"));
    ASSERT_TRUE(has(cur, "--no-import"));
    ASSERT_FALSE(has(cur, "--no-backup"));
    auto other = hookRefreshArgv("icmg", HookRefreshScope::OtherProject);
    ASSERT_TRUE(has(other, "--no-import"));
    ASSERT_TRUE(has(other, "--no-backup"));
    ASSERT_TRUE(has(other, "--no-auto-upgrade"));
}

TEST("hook_refresh: temp and system folders are skipped, real projects are not") {
    const SkipRoots roots{{"C:\\Users\\me\\AppData\\Local\\Temp\\"}, {"C:\\Windows"}};
    const std::string temp = "temporary folder", sys = "system folder", none;
    ASSERT_EQ(refreshSkipReason("C:/Users/me/AppData/Local/Temp/proj", roots), temp);
    ASSERT_EQ(refreshSkipReason("c:/users/ME/appdata/local/temp", roots), temp);
    ASSERT_EQ(refreshSkipReason("C:/Temp", roots), temp);
    ASSERT_EQ(refreshSkipReason("D:\\tmp\\n4-live", roots), temp);
    ASSERT_EQ(refreshSkipReason("/tmp/x", roots), temp);
    ASSERT_EQ(refreshSkipReason("C:/Windows/System32", roots), sys);
    // Similar names and deeper temp folders are ordinary projects.
    ASSERT_EQ(refreshSkipReason("C:/WindowsApp", roots), none);
    ASSERT_EQ(refreshSkipReason("C:/Temperature/app", roots), none);
    ASSERT_EQ(refreshSkipReason("D:/work/temp/app", roots), none);
    ASSERT_EQ(refreshSkipReason("C:/Users/me/AppData/Local/Temp2/app", roots), none);
    ASSERT_EQ(refreshSkipReason("D:/Data Kerja/ES/Emas Tidar", roots), none);
}

TEST("hook_refresh: this machine's temp folder is recognised") {
    SpacedDir dir;
    ASSERT_EQ(refreshSkipReason(fs::canonical(dir.path).string(), machineSkipRoots()),
              std::string("temporary folder"));
}

TEST("hook_refresh: failure reason prefers the last stderr line") {
    icmg::core::ExecResult r;
    r.exit_code = 2;
    r.out = "working\r\n";
    ASSERT_EQ(execFailureReason(r), std::string("exit 2: working"));
    r.err = "warn\r\ndisk full \r\n\r\n";
    ASSERT_EQ(execFailureReason(r), std::string("exit 2: disk full"));
    r.out.clear(); r.err.clear();
    ASSERT_EQ(execFailureReason(r), std::string("exit 2: no output"));
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
