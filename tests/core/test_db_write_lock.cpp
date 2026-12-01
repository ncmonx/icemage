// #301 / #303: two icmg processes writing one data.db crashed with
// "database is locked" instead of waiting. Root cause: write transactions
// opened with a deferred BEGIN. Such a transaction starts as a reader; if
// another connection commits before its first write, SQLite returns
// SQLITE_BUSY for the write at once (stale snapshot) -- busy_timeout is not
// consulted and retrying inside the same transaction can never succeed.
// Fix: core::kBeginWrite (BEGIN IMMEDIATE) takes the write lock up front.

#include "../test_main.hpp"
#include "../../src/core/db.hpp"
#include "../../src/core/migrator.hpp"
#include "../../src/graph/graph_store.hpp"
#include "../../src/graph/scanner.hpp"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace icmg;

namespace {

fs::path freshDir(const std::string& name) {
    fs::path d = fs::temp_directory_path() / name;
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d);
    return d;
}

int countRows(core::Db& db, const std::string& table) {
    int n = 0;
    db.query("SELECT COUNT(*) FROM " + table, {},
             [&](const core::Row& r) { if (!r.empty()) n = std::stoi(r[0]); });
    return n;
}

} // namespace

TEST("db lock #301: kBeginWrite takes the write lock up front") {
    ASSERT_EQ(std::string(core::kBeginWrite), std::string("BEGIN IMMEDIATE"));
}

TEST("db lock #301: deferred BEGIN + foreign commit = BUSY that retries cannot fix") {
    // Pins the root cause, so a revert to a deferred BEGIN is understood.
    fs::path dir = freshDir("icmg_test_lock_deferred");
    std::string path = (dir / "t.db").string();
    {
        core::Db a(path);
        core::Db b(path);
        a.run("CREATE TABLE t(x INTEGER)");
        a.run("BEGIN");                                   // deferred
        countRows(a, "t");                                // snapshot taken
        b.run("INSERT INTO t VALUES(1)");                 // foreign commit
        bool threw = false;
        try { a.run("INSERT INTO t VALUES(2)", {}); }
        catch (const core::DbError&) { threw = true; }
        ASSERT_TRUE(threw);
        a.run("ROLLBACK");
    }
    fs::remove_all(dir);
}

TEST("db lock #301: kBeginWrite makes the second writer wait, both land") {
    fs::path dir = freshDir("icmg_test_lock_immediate");
    std::string path = (dir / "t.db").string();
    {
        core::Db a(path);
        a.run("CREATE TABLE t(x INTEGER)");
        a.run(core::kBeginWrite);
        countRows(a, "t");

        std::atomic<bool> b_ok{false};
        std::thread tb([&] {
            core::Db b(path);
            try { b.run("INSERT INTO t VALUES(1)", {}); b_ok = true; }
            catch (...) {}
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        a.run("INSERT INTO t VALUES(2)", {});             // no stale-snapshot BUSY
        a.run("COMMIT");
        tb.join();
        ASSERT_TRUE(b_ok.load());
        ASSERT_EQ(countRows(a, "t"), 2);
    }
    fs::remove_all(dir);
}

TEST("db lock #301: two concurrent graph scans on one db both persist") {
    fs::path proj = freshDir("icmg_test_lock_scan");
    for (int i = 0; i < 120; ++i) {
        std::ofstream f(proj / ("f" + std::to_string(i) + ".cpp"));
        f << "class C" << i << " { int run" << i << "(); };\n";
    }
    std::string dbPath = (proj / "data.db").string();
    {
        core::Db init(dbPath);
        core::Migrator m("__nonexistent_migrations_dir__");
        m.runAll(init);
    }

    std::atomic<int> failures{0};
    auto worker = [&] {
        try {
            core::Db db(dbPath);
            graph::GraphStore store(db);
            graph::Scanner scanner(store);
            graph::Scanner::Options opts;
            opts.skip_stale = false;
            scanner.scan(proj.string(), opts);
        } catch (const std::exception& e) {
            std::cerr << "scan threw: " << e.what() << "\n";
            ++failures;
        }
    };
    std::thread t1(worker), t2(worker);
    t1.join();
    t2.join();
    ASSERT_EQ(failures.load(), 0);

    core::Db check(dbPath);
    ASSERT_EQ(countRows(check, "scan_runs"), 2);
    int files = 0;
    check.query("SELECT COUNT(*) FROM graph_nodes WHERE kind='file' AND path LIKE '%.cpp'", {},
                [&](const core::Row& r) { if (!r.empty()) files = std::stoi(r[0]); });
    ASSERT_EQ(files, 120);

    std::error_code ec;
    fs::remove_all(proj, ec);
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
