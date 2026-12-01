// #299: a linked git worktree inside the project (<repo>/.wt/work) must share
// the main checkout's .icmg/data.db instead of getting (and locking) its own.
// The git layout is faked on disk -- the resolver reads only files git writes.

#include "../test_main.hpp"
#include "../../src/core/worktree_root.hpp"
#include "../../src/core/config.hpp"

#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace icmg;

namespace {

void writeFile(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << text << "\n";
}

// main/.git/ (dir) + worktree main/.wt/work linked via main/.git/worktrees/work
struct FakeRepo {
    fs::path main, wt, mainDb;
    explicit FakeRepo(const std::string& name, bool withDb = true) {
        main = fs::temp_directory_path() / name;
        std::error_code ec;
        fs::remove_all(main, ec);
        fs::create_directories(main / ".git");
        fs::path admin = main / ".git" / "worktrees" / "work";
        writeFile(admin / "commondir", "../..");
        wt = main / ".wt" / "work";
        writeFile(wt / ".git", "gitdir: " + admin.generic_string());
        writeFile(wt / "src" / "a.cpp", "int a;");
        mainDb = main / ".icmg" / "data.db";
        if (withDb) writeFile(mainDb, "");
    }
    ~FakeRepo() { std::error_code ec; fs::remove_all(main, ec); }
};

bool samePath(const std::string& a, const fs::path& b) {
    std::error_code ec;
    return fs::equivalent(fs::path(a), b, ec);
}

} // namespace

TEST("worktree #299: linked worktree maps to the main checkout root") {
    FakeRepo r("icmg_test_wt_root");
    ASSERT_TRUE(samePath(core::linkedWorktreeMainRoot(r.wt), r.main));
    ASSERT_TRUE(samePath(core::linkedWorktreeMainRoot(r.wt / "src"), r.main));
    ASSERT_TRUE(samePath(core::linkedWorktreeMainRoot(r.wt / "src" / "a.cpp"), r.main));
}

TEST("worktree #299: normal checkout and its subdirs are not worktrees") {
    FakeRepo r("icmg_test_wt_normal");
    ASSERT_EQ(core::linkedWorktreeMainRoot(r.main), std::string());
    fs::create_directories(r.main / "src");
    ASSERT_EQ(core::linkedWorktreeMainRoot(r.main / "src"), std::string());
}

TEST("worktree #299: submodule (.git file, no commondir) is not a worktree") {
    FakeRepo r("icmg_test_wt_submodule");
    fs::path modAdmin = r.main / ".git" / "modules" / "sub";
    fs::create_directories(modAdmin);
    fs::path sub = r.main / "sub";
    writeFile(sub / ".git", "gitdir: ../.git/modules/sub");
    ASSERT_EQ(core::linkedWorktreeMainRoot(sub), std::string());
}

TEST("worktree #299: relative gitdir is resolved from the worktree dir") {
    FakeRepo r("icmg_test_wt_relative");
    writeFile(r.wt / ".git", "gitdir: ../../.git/worktrees/work");
    ASSERT_TRUE(samePath(core::linkedWorktreeMainRoot(r.wt), r.main));
}

TEST("worktree #299: shared DB only when the main checkout already has one") {
    FakeRepo with("icmg_test_wt_db_yes");
    ASSERT_TRUE(samePath(core::sharedWorktreeDbPath(with.wt), with.mainDb));
    FakeRepo without("icmg_test_wt_db_no", /*withDb=*/false);
    ASSERT_EQ(core::sharedWorktreeDbPath(without.wt), std::string());
}

TEST("worktree #299: Config::projectDbPath routes a worktree to the main DB") {
    FakeRepo r("icmg_test_wt_cfg");
    auto& cfg = core::Config::instance();
    std::string saved = cfg.projectDbOverride();
    cfg.clearProjectDbOverride();
    struct Restore { std::string v; ~Restore() {
        core::Config::instance().setProjectDbOverride(v); } } restore{saved};
    ASSERT_TRUE(samePath(cfg.projectDbPath(r.wt.string()), r.mainDb));
    // normal checkout keeps its own path
    fs::path own = fs::path(cfg.projectDbPath(r.main.string()));
    ASSERT_EQ(own.filename().string(), std::string("data.db"));
    ASSERT_TRUE(samePath(own.parent_path().parent_path().string(), r.main));
}

TEST("worktree #299: projectIcmgDir from a worktree cwd is the main .icmg") {
    FakeRepo r("icmg_test_wt_icmgdir");
    auto& cfg = core::Config::instance();
    std::string saved = cfg.projectDbOverride();
    cfg.clearProjectDbOverride();
    fs::path oldCwd = fs::current_path();
    struct Restore { std::string v; fs::path cwd; ~Restore() {
        std::error_code ec; fs::current_path(cwd, ec);
        core::Config::instance().setProjectDbOverride(v); } } restore{saved, oldCwd};
    fs::current_path(r.wt);
    ASSERT_TRUE(samePath(cfg.projectIcmgDir(), r.main / ".icmg"));
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
