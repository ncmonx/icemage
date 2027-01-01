// v2.35: the graph is no longer copied into memory. These tests cover the
// cleanup of copies written by older versions and the graph-backed file search
// that replaces them in `recall`.
#include "../test_main.hpp"
#include "../../src/core/db.hpp"
#include "../../src/core/migrator.hpp"
#include "../../src/graph/graph_memory_copies.hpp"
#include "../../src/graph/graph_store.hpp"

#include <filesystem>
#include <fstream>
#include <string>

using namespace icmg;
namespace fs = std::filesystem;

namespace {

void addMemory(core::Db& db, const std::string& topic, const std::string& content,
               const std::string& keywords, int pinned = 0, int importance = 1) {
    db.run("INSERT INTO memory_nodes(topic,content,keywords,pinned,importance,created_at,last_used)"
           " VALUES(?,?,?,?,?,1,1)",
           {topic, content, keywords, std::to_string(pinned), std::to_string(importance)});
}

int countMemory(core::Db& db) {
    int n = -1;
    db.query("SELECT COUNT(*) FROM memory_nodes", {},
             [&](const core::Row& r) { n = std::stoi(r[0]); });
    return n;
}

void addNode(core::Db& db, const std::string& path, const std::string& kind,
             const std::string& context, const std::string& symbol = "") {
    db.run("INSERT INTO graph_nodes(path,lang,context,symbols,kind,symbol_name,updated_at)"
           " VALUES(?,'cpp',?,'{}',?,?,1)", {path, context, kind, symbol});
}

fs::path scratchDir(const std::string& name) {
    fs::path d = fs::temp_directory_path() / ("icmg_graph_copies_" + name);
    fs::remove_all(d);
    fs::create_directories(d);
    return d;
}

}  // namespace

TEST("graph_copies: recognises rows written by the old sync") {
    ASSERT_TRUE(graph::isGraphCopy("graph db.cpp src/core/db.cpp", "db.cpp SQLite wrapper", "db cpp graph db.cpp"));
    ASSERT_TRUE(graph::isGraphCopy("graph db.cpp D:\\x y\\db.cpp", "db.cpp D:\\x y\\db.cpp", "db cpp graph db.cpp"));
    ASSERT_TRUE(graph::isGraphCopy("graph my file.md docs/my file.md", "my file.md notes", "my file markdown graph my file.md"));
}

TEST("graph_copies: real notes about the graph are not copies") {
    ASSERT_TRUE(!graph::isGraphCopy("graph design", "graph design notes", "graph design"));
    ASSERT_TRUE(!graph::isGraphCopy("graph db.cpp src/core/other.cpp", "db.cpp x", "db cpp graph db.cpp"));
    ASSERT_TRUE(!graph::isGraphCopy("graph db.cpp src/core/db.cpp", "we chose WAL here", "db cpp graph db.cpp"));
    ASSERT_TRUE(!graph::isGraphCopy("graph db.cpp src/core/db.cpp", "db.cpp uses WAL", "decision"));
}

TEST("graph_copies: cleanup removes only copies and backs up first") {
    fs::path dir = scratchDir("clean");
    std::string backup = (dir / "backups" / "b.db").string();
    core::Db db(":memory:");
    core::Migrator("").runAll(db);
    addMemory(db, "graph a.cpp src/a.cpp", "a.cpp one", "a cpp graph a.cpp");
    addMemory(db, "graph b.cpp src/b.cpp", "b.cpp two", "b cpp graph b.cpp", 0, 0);
    addMemory(db, "graph c.cpp src/c.cpp", "c.cpp pinned", "c cpp graph c.cpp", 1);
    addMemory(db, "graph d.cpp src/d.cpp", "d.cpp raised", "d cpp graph d.cpp", 0, 3);
    addMemory(db, "graph design", "keep this decision", "graph design");

    auto r = graph::removeGraphCopies(db, backup);
    ASSERT_EQ(r.error, std::string());
    ASSERT_EQ(r.removed, 2);
    ASSERT_EQ(countMemory(db), 3);
    {
        core::Db saved(backup);
        ASSERT_EQ(countMemory(saved), 5);
    }

    auto again = graph::removeGraphCopies(db, (dir / "backups" / "c.db").string());
    ASSERT_EQ(again.removed, 0);
    ASSERT_TRUE(!fs::exists(dir / "backups" / "c.db"));
}

TEST("graph_copies: nothing is deleted when the backup fails") {
    fs::path dir = scratchDir("nobackup");
    std::ofstream(dir / "taken") << "a file, not a folder";
    core::Db db(":memory:");
    core::Migrator("").runAll(db);
    addMemory(db, "graph a.cpp src/a.cpp", "a.cpp one", "a cpp graph a.cpp");

    auto r = graph::removeGraphCopies(db, (dir / "taken" / "b.db").string());
    ASSERT_TRUE(!r.error.empty());
    ASSERT_EQ(r.removed, 0);
    ASSERT_EQ(countMemory(db), 1);
}

TEST("graph_copies: searchFiles finds files from the graph, never symbols") {
    core::Db db(":memory:");
    core::Migrator("").runAll(db);
    addNode(db, "src/graph/scanner.cpp", "file", "walks the filesystem");
    addNode(db, "src/graph/scanner.cpp#scan", "function", "", "scanner");
    addNode(db, "src/core/db.cpp", "file", "SQLite wrapper");
    graph::GraphStore store(db);

    auto hits = store.searchFiles("scanner", 5);
    ASSERT_EQ((int)hits.size(), 1);
    ASSERT_EQ(hits[0].path, std::string("src/graph/scanner.cpp"));
    // A sentence still finds the file it names.
    auto named = store.searchFiles("how does the scanner handle edges", 5);
    ASSERT_EQ((int)named.size(), 1);
    ASSERT_EQ((int)store.searchFiles("nothing matches zzz", 5).size(), 0);
}

TEST("graph_copies: searchFiles puts own and named files first") {
    core::Db db(":memory:");
    core::Migrator("").runAll(db);
    addNode(db, "/other/src/scanner.cpp", "file", "scanner scanner");
    addNode(db, "/repo/third_party/x/scanner.c", "file", "scanner scanner");
    addNode(db, "/repo/tools/patch.py", "file", "scanner scanner scanner");
    addNode(db, "/repo/src/graph/scanner.cpp", "file", "walks the filesystem");
    graph::GraphStore store(db);

    auto hits = store.searchFiles("scanner", 4, "/repo");
    ASSERT_EQ((int)hits.size(), 4);
    ASSERT_EQ(hits[0].path, std::string("/repo/src/graph/scanner.cpp"));
    ASSERT_EQ(hits[1].path, std::string("/repo/tools/patch.py"));
    ASSERT_EQ((int)store.searchFiles("scanner", 1, "/repo").size(), 1);
    // Only one word matches: foreign files are left out.
    auto weak = store.searchFiles("scanner zzzz", 5, "/repo");
    ASSERT_EQ((int)weak.size(), 1);
    ASSERT_EQ(weak[0].path, std::string("/repo/src/graph/scanner.cpp"));
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
