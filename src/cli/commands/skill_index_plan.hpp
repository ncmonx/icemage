#pragma once
// Pure planning helpers for `icmg skill index` (no I/O, unit-tested in
// tests/cli/test_skill_index_plan.cpp).
//
// Why: a full index walked ~/.claude AND ~/.claude/plugins (the second is
// inside the first), so every plugin skill was processed twice, and every
// run re-chunked + re-embedded every skill even when nothing changed. With
// ~1300 skill files that took minutes of CPU after each `icmg init`.

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace icmg::cli {

// Comparison key for a path: '/' separators, no doubled '/', and on Windows
// ASCII-lowercased (NTFS is case-insensitive).
inline std::string skillPathKey(const std::string& p) {
    std::string k;
    k.reserve(p.size());
    for (char c : p) {
        char d = (c == '\\') ? '/' : c;
        if (d == '/' && !k.empty() && k.back() == '/') continue;
#ifdef _WIN32
        d = (char)std::tolower((unsigned char)d);
#endif
        k.push_back(d);
    }
    return k;
}

// Drop repeated files (same path reached from two search roots). Keeps the
// first spelling and the original order.
inline std::vector<std::string> dedupeSkillFiles(const std::vector<std::string>& files) {
    std::vector<std::string> out;
    std::unordered_set<std::string> seen;
    for (const auto& f : files)
        if (seen.insert(skillPathKey(f)).second) out.push_back(f);
    return out;
}

// Several files can map to one node key (same skill name). The index always
// stored the LAST one; return just those indices, ascending. Empty keys
// (unparseable files) are dropped.
inline std::vector<size_t> lastIndexPerKey(const std::vector<std::string>& keys) {
    std::unordered_map<std::string, size_t> last;
    for (size_t i = 0; i < keys.size(); ++i)
        if (!keys[i].empty()) last[keys[i]] = i;
    std::vector<size_t> out;
    out.reserve(last.size());
    for (const auto& kv : last) out.push_back(kv.second);
    std::sort(out.begin(), out.end());
    return out;
}

// What the DB already holds for a node key.
struct SkillIndexState {
    bool        exists = false;
    std::string content;
    std::string source;
    bool        hasChunks = false;
};

// Re-chunk + re-embed only when something changed (or --force). A skill that
// wants chunks (non-empty file body) must already have them, so an
// interrupted run heals itself on the next one.
inline bool skillNeedsReindex(const SkillIndexState& old,
                              const std::string& content,
                              const std::string& source,
                              bool wantsChunks, bool force) {
    if (force || !old.exists) return true;
    if (old.content != content || old.source != source) return true;
    return wantsChunks && !old.hasChunks;
}

}  // namespace icmg::cli
