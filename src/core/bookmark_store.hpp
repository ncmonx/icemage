#pragma once
// core::bookmark_store -- context bookmarks (arXiv 2612.12493, "recoverable
// compression"). When icmg compresses output away (filters, tiers, nano,
// gist, delta), the raw bytes are kept content-addressed under
// <project>/.icmg/bookmarks/<id>.txt and the visible output gets a one-line
// pointer; `icmg load <id>` restores it whole, as a line range or a grep.
// Same bytes -> same id, so repeat runs never duplicate a file.
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace icmg::core {

inline constexpr const char*  kBookmarkPrefix   = "bm-";
inline constexpr const char*  kBookmarkExt      = ".txt";
inline constexpr const char*  kBookmarkDirName  = "bookmarks";
inline constexpr const char*  kBookmarkOptOutEnv = "ICMG_NO_BOOKMARK";
inline constexpr std::size_t  kBookmarkIdHex    = 12;            // 48-bit sha256 prefix
inline constexpr std::size_t  kMinBookmarkBytes = 256;           // below: not worth a pointer
inline constexpr std::size_t  kMaxBookmarkBytes = 16u << 20;     // one bookmark
inline constexpr std::size_t  kMaxBookmarks     = 200;           // kept per project

struct BookmarkInfo {
    std::string id;
    std::size_t bytes = 0;
    std::size_t lines = 0;
};

std::string bookmarkId(std::string_view content);
bool validBookmarkId(std::string_view id);

// <project .icmg dir>/bookmarks
std::filesystem::path defaultBookmarkDir();

// Stores `content` (idempotent) and prunes; returns the id, or "" when the
// content is too small/too big or cannot be written.
std::string saveBookmark(const std::filesystem::path& dir, std::string_view content);
std::optional<std::string> loadBookmark(const std::filesystem::path& dir, std::string_view id);
void pruneBookmarks(const std::filesystem::path& dir, std::size_t keep = kMaxBookmarks);
std::vector<BookmarkInfo> listBookmarks(const std::filesystem::path& dir);  // newest first

std::size_t countLines(std::string_view text);
// Lines [from, to], 1-based inclusive, each '\n'-terminated; clamps to the end.
std::string sliceLines(std::string_view text, std::size_t from, std::size_t to);
// "N: line\n" for each line containing `needle` (literal, ASCII case-insensitive).
std::string grepLines(std::string_view text, std::string_view needle);

std::string bookmarkPointer(const std::string& id, std::size_t shownLines, std::size_t totalLines);

// Wiring used by `icmg run` (tkil): when only `shownLines` of `raw` were
// printed, save `raw` under `dir` and return the pointer line. Returns ""
// when nothing was hidden, kBookmarkOptOutEnv is set, or the save failed.
// Never throws.
std::string bookmarkForLossyOutput(const std::filesystem::path& dir, std::string_view raw,
                                   std::size_t shownLines);

} // namespace icmg::core
