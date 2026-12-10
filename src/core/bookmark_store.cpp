// Context bookmarks: see bookmark_store.hpp.
#include "bookmark_store.hpp"
#include "config.hpp"
#include "sha256.hpp"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

namespace icmg::core {

namespace fs = std::filesystem;

namespace {

fs::path fileFor(const fs::path& dir, std::string_view id) {
    return dir / (std::string(id) + kBookmarkExt);
}

char lower(char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }

// Calls fn(lineNo, line) for each line; a final unterminated line counts.
template <class Fn>
void eachLine(std::string_view t, Fn fn) {
    std::size_t n = 0, a = 0;
    while (a < t.size()) {
        std::size_t b = t.find('\n', a);
        if (b == std::string_view::npos) b = t.size();
        std::string_view ln = t.substr(a, b - a);
        if (!ln.empty() && ln.back() == '\r') ln.remove_suffix(1);
        if (!fn(++n, ln)) return;
        a = b + 1;
    }
}

} // namespace

std::string bookmarkId(std::string_view content) {
    return kBookmarkPrefix + sha256Hex(content).substr(0, kBookmarkIdHex);
}

bool validBookmarkId(std::string_view id) {
    const std::string_view pre = kBookmarkPrefix;
    if (id.size() != pre.size() + kBookmarkIdHex || id.substr(0, pre.size()) != pre) return false;
    for (char c : id.substr(pre.size()))
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

fs::path defaultBookmarkDir() {
    return fs::path(Config::instance().projectIcmgDir()) / kBookmarkDirName;
}

std::string saveBookmark(const fs::path& dir, std::string_view content) {
    if (content.size() < kMinBookmarkBytes || content.size() > kMaxBookmarkBytes) return {};
    const std::string id = bookmarkId(content);
    const fs::path target = fileFor(dir, id);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (fs::exists(target, ec) && fs::file_size(target, ec) == content.size()) {
        fs::last_write_time(target, fs::file_time_type::clock::now(), ec);  // mark recent
        return id;
    }
    const fs::path tmp = dir / (id + ".tmp");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return {};
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
        if (!f) { f.close(); fs::remove(tmp, ec); return {}; }
    }
    fs::rename(tmp, target, ec);
    if (ec) { fs::remove(tmp, ec); return {}; }
    pruneBookmarks(dir);
    return id;
}

std::optional<std::string> loadBookmark(const fs::path& dir, std::string_view id) {
    if (!validBookmarkId(id)) return std::nullopt;
    std::ifstream f(fileFor(dir, id), std::ios::binary);
    if (!f) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

namespace {
struct Entry { fs::path path; fs::file_time_type mtime; std::uintmax_t bytes; };

std::vector<Entry> entriesNewestFirst(const fs::path& dir) {
    std::vector<Entry> v;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        const fs::path& p = it->path();
        if (p.extension() != kBookmarkExt || !validBookmarkId(p.stem().string())) continue;
        std::error_code e2;
        Entry en{p, it->last_write_time(e2), it->file_size(e2)};
        if (!e2) v.push_back(std::move(en));
    }
    std::sort(v.begin(), v.end(), [](const Entry& a, const Entry& b) {
        return a.mtime != b.mtime ? a.mtime > b.mtime : a.path < b.path;
    });
    return v;
}
} // namespace

void pruneBookmarks(const fs::path& dir, std::size_t keep) {
    auto v = entriesNewestFirst(dir);
    std::error_code ec;
    for (std::size_t i = keep; i < v.size(); ++i) fs::remove(v[i].path, ec);
}

std::vector<BookmarkInfo> listBookmarks(const fs::path& dir) {
    std::vector<BookmarkInfo> out;
    for (const auto& e : entriesNewestFirst(dir)) {
        BookmarkInfo b;
        b.id = e.path.stem().string();
        b.bytes = static_cast<std::size_t>(e.bytes);
        if (auto txt = loadBookmark(dir, b.id)) b.lines = countLines(*txt);
        out.push_back(std::move(b));
    }
    return out;
}

std::size_t countLines(std::string_view text) {
    std::size_t n = 0;
    eachLine(text, [&](std::size_t, std::string_view) { ++n; return true; });
    return n;
}

std::string sliceLines(std::string_view text, std::size_t from, std::size_t to) {
    std::string out;
    if (from == 0) from = 1;
    eachLine(text, [&](std::size_t n, std::string_view ln) {
        if (n > to) return false;
        if (n >= from) { out.append(ln); out += '\n'; }
        return true;
    });
    return out;
}

std::string grepLines(std::string_view text, std::string_view needle) {
    std::string out, nl;
    for (char c : needle) nl += lower(c);
    eachLine(text, [&](std::size_t n, std::string_view ln) {
        std::string l;
        l.reserve(ln.size());
        for (char c : ln) l += lower(c);
        if (l.find(nl) != std::string::npos) {
            out += std::to_string(n) + ": ";
            out.append(ln);
            out += '\n';
        }
        return true;
    });
    return out;
}

std::string bookmarkPointer(const std::string& id, std::size_t shownLines, std::size_t totalLines) {
    std::size_t hidden = totalLines > shownLines ? totalLines - shownLines : 0;
    return "[" + id + ": " + std::to_string(hidden) + " of " + std::to_string(totalLines) +
             " raw lines hidden -> icmg load " + id + " [--lines A-B | --grep TEXT]]\n";
}

std::string bookmarkForLossyOutput(const fs::path& dir, std::string_view raw,
                                   std::size_t shownLines) {
    if (std::getenv(kBookmarkOptOutEnv)) return {};
    std::size_t total = countLines(raw);
    if (total <= shownLines) return {};
    try {
        std::string id = saveBookmark(dir, raw);
        return id.empty() ? std::string() : bookmarkPointer(id, shownLines, total);
    } catch (...) {
        return {};  // best-effort: never break the run
    }
}

} // namespace icmg::core
