// Context bookmarks (arXiv 2612.12493): output that icmg compresses away
// stays recoverable through a deterministic pointer + `icmg load`.
#include "../test_main.hpp"
#include "../../src/core/bookmark_store.hpp"
#include <filesystem>
#include <fstream>
#include <string>

using namespace icmg;
namespace fs = std::filesystem;

namespace {
fs::path tmpDir(const std::string& tag) {
    fs::path d = fs::temp_directory_path() / ("icmg_bm_" + tag);
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d, ec);
    return d;
}
std::string bigText(int lines) {
    std::string s;
    for (int i = 1; i <= lines; ++i) s += "line " + std::to_string(i) + "\n";
    return s;
}
} // namespace

TEST("bookmark: id is deterministic, content-addressed, bm- prefixed") {
    std::string a = core::bookmarkId("hello"), b = core::bookmarkId("hello");
    ASSERT_EQ(a, b);
    ASSERT_TRUE(a != core::bookmarkId("hello!"));
    ASSERT_EQ(a.rfind("bm-", 0), (size_t)0);
    ASSERT_EQ(a.size(), (size_t)(3 + core::kBookmarkIdHex));
    ASSERT_TRUE(core::validBookmarkId(a));
    ASSERT_FALSE(core::validBookmarkId("bm-../../x"));
    ASSERT_FALSE(core::validBookmarkId("bm-ABCDEF012345"));
    ASSERT_FALSE(core::validBookmarkId("xx-0123456789ab"));
}

TEST("bookmark: save then load returns the exact bytes; save is idempotent") {
    fs::path d = tmpDir("roundtrip");
    std::string text = bigText(200) + std::string("\x01\xff tail", 7);
    std::string id = core::saveBookmark(d, text);
    ASSERT_EQ(id, core::bookmarkId(text));
    ASSERT_EQ(core::saveBookmark(d, text), id);
    auto got = core::loadBookmark(d, id);
    ASSERT_TRUE(got.has_value());
    ASSERT_EQ(*got, text);
    ASSERT_FALSE(core::loadBookmark(d, "bm-000000000000").has_value());
    ASSERT_FALSE(core::loadBookmark(d, "bm-../secret").has_value());
}

TEST("bookmark: small output is not worth a bookmark") {
    fs::path d = tmpDir("small");
    ASSERT_EQ(core::saveBookmark(d, "tiny"), std::string());
}

TEST("bookmark: sliceLines is 1-based inclusive and clamps") {
    std::string t = "a\nb\nc\nd\n";
    ASSERT_EQ(core::sliceLines(t, 2, 3), std::string("b\nc\n"));
    ASSERT_EQ(core::sliceLines(t, 3, 99), std::string("c\nd\n"));
    ASSERT_EQ(core::sliceLines(t, 9, 12), std::string());
    ASSERT_EQ(core::sliceLines("x\ny", 2, 2), std::string("y\n"));
}

TEST("bookmark: grepLines numbers matches, literal and case-insensitive") {
    std::string t = "ok\nERROR: a.cpp(3)\nfine\nerror again\n";
    ASSERT_EQ(core::grepLines(t, "error"), std::string("2: ERROR: a.cpp(3)\n4: error again\n"));
    ASSERT_EQ(core::grepLines(t, "a.cpp("), std::string("2: ERROR: a.cpp(3)\n"));
    ASSERT_EQ(core::grepLines(t, "zzz"), std::string());
}

namespace {
void setOptOut(bool on) {
#ifdef _WIN32
    _putenv_s(core::kBookmarkOptOutEnv, on ? "1" : "");
#else
    if (on) setenv(core::kBookmarkOptOutEnv, "1", 1); else unsetenv(core::kBookmarkOptOutEnv);
#endif
}
} // namespace

// The tkil wiring (run output -> pointer line) goes through this helper.
TEST("bookmark: lossy output saves the raw text and returns a recoverable pointer") {
    setOptOut(false);
    fs::path d = tmpDir("lossy");
    std::string raw = bigText(300);
    std::string p = core::bookmarkForLossyOutput(d, raw, 20);
    std::string id = core::bookmarkId(raw);
    ASSERT_EQ(p, core::bookmarkPointer(id, 20, 300));
    auto got = core::loadBookmark(d, id);
    ASSERT_TRUE(got.has_value());
    ASSERT_EQ(*got, raw);
}

TEST("bookmark: nothing hidden -> no pointer and no file") {
    setOptOut(false);
    fs::path d = tmpDir("full");
    std::string raw = bigText(300);
    ASSERT_EQ(core::bookmarkForLossyOutput(d, raw, 300), std::string());
    ASSERT_EQ(core::bookmarkForLossyOutput(d, raw, 999), std::string());
    ASSERT_TRUE(core::listBookmarks(d).empty());
}

TEST("bookmark: ICMG_NO_BOOKMARK opts out of the pointer and the file") {
    fs::path d = tmpDir("optout");
    setOptOut(true);
    std::string p = core::bookmarkForLossyOutput(d, bigText(300), 20);
    setOptOut(false);
    ASSERT_EQ(p, std::string());
    ASSERT_TRUE(core::listBookmarks(d).empty());
}

TEST("bookmark: pointer line names id, hidden lines and the load command") {
    std::string p = core::bookmarkPointer("bm-0123456789ab", 120, 1500);
    ASSERT_TRUE(p.find("bm-0123456789ab") != std::string::npos);
    ASSERT_TRUE(p.find("1380") != std::string::npos);
    ASSERT_TRUE(p.find("icmg load bm-0123456789ab") != std::string::npos);
    ASSERT_EQ(p.back(), '\n');
}

TEST("bookmark: prune keeps the newest kMaxBookmarks files") {
    fs::path d = tmpDir("prune");
    std::vector<std::string> ids;
    for (size_t i = 0; i < core::kMaxBookmarks + 5; ++i) {
        ids.push_back(core::saveBookmark(d, bigText(60) + std::to_string(i)));
        auto p = d / (ids.back() + core::kBookmarkExt);
        std::error_code ec;  // spread mtimes so "newest" is well defined
        fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(1000 - (int)i), ec);
    }
    core::pruneBookmarks(d);
    size_t n = 0;
    for (auto& e : fs::directory_iterator(d)) n += e.path().extension() == core::kBookmarkExt;
    ASSERT_EQ(n, core::kMaxBookmarks);
    ASSERT_FALSE(core::loadBookmark(d, ids.front()).has_value());
    ASSERT_TRUE(core::loadBookmark(d, ids.back()).has_value());
}

TEST("bookmark: list is newest first with line counts") {
    fs::path d = tmpDir("list");
    std::string a = core::saveBookmark(d, bigText(70));
    std::string b = core::saveBookmark(d, bigText(90));
    std::error_code ec;
    fs::last_write_time(d / (a + core::kBookmarkExt), fs::file_time_type::clock::now() - std::chrono::hours(2), ec);
    auto all = core::listBookmarks(d);
    ASSERT_EQ(all.size(), (size_t)2);
    ASSERT_EQ(all[0].id, b);
    ASSERT_EQ(all[0].lines, (size_t)90);
    ASSERT_EQ(all[1].id, a);
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
