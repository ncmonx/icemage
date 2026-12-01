// #300 / #302: `icmg context` aborted with json type_error.316 on a file that
// held one invalid UTF-8 byte (cp1252 em dash 0x97). Root cause: the scanner
// serialized a markdown heading containing that byte with a raw
// nlohmann::json::dump(), which throws on invalid UTF-8. Same class as #175
// (sync push) and #176 (recall --json): each was patched at one call site.
//
// This file pins two things:
//   1. scanning such a file no longer throws (behaviour)
//   2. no raw `.dump(` is left anywhere in src/ outside core/json_safe.hpp
//      (structure) -- so a fourth crash of this class cannot be added quietly.

#include "../test_main.hpp"
#include "../../src/core/db.hpp"
#include "../../src/core/migrator.hpp"
#include "../../src/graph/graph_store.hpp"
#include "../../src/graph/scanner.hpp"

#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace icmg;

namespace {

// The one file allowed to call nlohmann's dump() directly.
constexpr const char* kSafeDumpHeader = "json_safe.hpp";

fs::path srcRoot() {
    // tests/core/<this file> -> <repo>/src
    return fs::path(__FILE__).parent_path().parent_path().parent_path() / "src";
}

std::vector<std::string> rawDumpSites() {
    // `.dump(` NOT followed by the replace error handler on the same call.
    static const std::regex kDump(R"(\.dump\s*\()");
    std::vector<std::string> hits;
    for (auto& e : fs::recursive_directory_iterator(srcRoot())) {
        if (!e.is_regular_file()) continue;
        auto ext = e.path().extension().string();
        if (ext != ".cpp" && ext != ".hpp" && ext != ".h") continue;
        if (e.path().filename() == kSafeDumpHeader) continue;
        std::ifstream f(e.path(), std::ios::binary);
        std::string line;
        int n = 0;
        while (std::getline(f, line)) {
            ++n;
            if (!std::regex_search(line, kDump)) continue;
            if (line.find("error_handler_t::replace") != std::string::npos) continue;
            hits.push_back(e.path().filename().string() + ":" + std::to_string(n));
        }
    }
    return hits;
}

} // namespace

TEST("json guard #300: src/ tree is visible to the guard") {
    ASSERT_TRUE(fs::exists(srcRoot() / "core" / kSafeDumpHeader));
}

TEST("json guard #300: no raw nlohmann dump() outside core/json_safe.hpp") {
    auto hits = rawDumpSites();
    std::ostringstream os;
    for (auto& h : hits) os << "  " << h << "\n";
    if (!hits.empty())
        std::cerr << "raw .dump( sites (use icmg::core::safeDump):\n" << os.str();
    ASSERT_EQ((int)hits.size(), 0);
}

TEST("json guard #300: scanning a markdown file with a lone 0x97 byte does not throw") {
    core::Db db(":memory:");
    core::Migrator m("__nonexistent_migrations_dir__");
    m.runAll(db);

    fs::path tmp = fs::temp_directory_path() / "icmg_test_bad_utf8";
    fs::remove_all(tmp);
    fs::create_directories(tmp);
    {
        std::ofstream f(tmp / "bad.md", std::ios::binary);
        f << "line one\n### sync (WAJIB \x97 every change)\n";
    }

    graph::GraphStore store(db);
    graph::Scanner scanner(store);
    graph::Scanner::Options opts;
    opts.skip_stale = false;

    bool threw = false;
    std::string what;
    try {
        scanner.scan(tmp.string(), opts);
    } catch (const std::exception& e) {
        threw = true;
        what = e.what();
    }
    if (threw) std::cerr << "scan threw: " << what << "\n";
    ASSERT_FALSE(threw);

    // The node exists and its symbols JSON carries U+FFFD for the bad byte.
    std::string symbols;
    db.query("SELECT symbols FROM graph_nodes WHERE path LIKE '%bad.md'", {},
             [&](const core::Row& r) { if (!r.empty()) symbols = r[0]; });
    ASSERT_FALSE(symbols.empty());
    ASSERT_CONTAINS(symbols, "\xEF\xBF\xBD");

    fs::remove_all(tmp);
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
