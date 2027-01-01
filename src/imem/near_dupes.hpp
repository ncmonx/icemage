// v2.35: near-duplicate search for `icmg memory consolidate`. The old loop
// re-tokenized both texts for every pair, so a 36k-node brain ran for hours.
// Here texts are tokenized once and Jaccard pairs come from a prefix index:
// two sets with similarity >= t must share one of their rarest tokens, so the
// result is exact, not approximate. Pure: no DB, no I/O.
#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace icmg::imem {

struct DupeItem {
    std::string        text;
    int                frequency = 0;
    std::vector<float> vec;  // empty = no embedding, compare by words
};

struct DupeMerge {
    size_t keeper = 0;
    size_t loser  = 0;
    double sim    = 0.0;
};

namespace dupes_detail {

// Lowercased whitespace-separated words longer than 2 bytes.
inline std::set<std::string> words(const std::string& s) {
    std::set<std::string> out;
    std::istringstream ss(s);
    std::string t;
    while (ss >> t) {
        if (t.size() <= 2) continue;
        for (auto& c : t) c = (char)std::tolower((unsigned char)c);
        out.insert(t);
    }
    return out;
}

// Token ids per item, rarest first (id = rank by document frequency).
inline std::vector<std::vector<int>> rankedTokens(const std::vector<DupeItem>& items) {
    std::unordered_map<std::string, int> id;
    std::vector<int> df;
    std::vector<std::vector<int>> toks(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        for (const auto& w : words(items[i].text)) {
            auto it = id.emplace(w, (int)df.size());
            if (it.second) df.push_back(0);
            ++df[it.first->second];
            toks[i].push_back(it.first->second);
        }
    }
    std::vector<int> order(df.size()), rank(df.size());
    for (size_t k = 0; k < order.size(); ++k) order[k] = (int)k;
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return df[a] != df[b] ? df[a] < df[b] : a < b;
    });
    for (size_t k = 0; k < order.size(); ++k) rank[order[k]] = (int)k;
    for (auto& v : toks) {
        for (auto& t : v) t = rank[t];
        std::sort(v.begin(), v.end());
    }
    return toks;
}

inline double jaccardSorted(const std::vector<int>& a, const std::vector<int>& b) {
    size_t i = 0, j = 0, inter = 0;
    while (i < a.size() && j < b.size()) {
        if (a[i] == b[j]) { ++inter; ++i; ++j; }
        else if (a[i] < b[j]) ++i;
        else ++j;
    }
    const size_t uni = a.size() + b.size() - inter;
    return uni ? (double)inter / (double)uni : 0.0;
}

// How many of the rarest tokens must be indexed so no pair >= t is missed.
inline size_t prefixLen(size_t n, double t) {
    if (n == 0) return 0;
    if (t <= 0.0) return n;
    const size_t need = (size_t)std::max(1.0, std::ceil(t * (double)n - 1e-9));
    return need > n ? 0 : n - need + 1;
}

}  // namespace dupes_detail

// Pairs to merge, in item order. Both items embedded -> `cosine`; otherwise
// word-set Jaccard. The more frequent item is kept (ties: the earlier one). A
// loser never takes part in another merge. Requires threshold > 0.
// `stop` is asked before each item; once it says true the search ends, the
// merges found so far are returned and `*stopped` is set.
inline std::vector<DupeMerge> findNearDupes(
        const std::vector<DupeItem>& items, double threshold,
        const std::function<double(const std::vector<float>&,
                                   const std::vector<float>&)>& cosine,
        const std::function<bool()>& stop = {}, bool* stopped = nullptr) {
    using namespace dupes_detail;
    std::vector<DupeMerge> out;
    if (threshold <= 0.0) return out;

    const auto toks = rankedTokens(items);
    std::unordered_map<int, std::vector<size_t>> index;  // token -> items, ascending
    std::vector<size_t> embedded;
    for (size_t i = 0; i < items.size(); ++i) {
        const size_t p = prefixLen(toks[i].size(), threshold);
        for (size_t k = 0; k < p; ++k) index[toks[i][k]].push_back(i);
        if (!items[i].vec.empty()) embedded.push_back(i);
    }

    std::vector<char> gone(items.size(), 0);
    std::vector<size_t> cand;
    for (size_t i = 0; i < items.size(); ++i) {
        if (gone[i]) continue;
        if (stop && stop()) {
            if (stopped) *stopped = true;
            break;
        }
        const bool has_vec = !items[i].vec.empty();
        cand.clear();
        const size_t p = prefixLen(toks[i].size(), threshold);
        for (size_t k = 0; k < p; ++k) {
            const auto& hits = index[toks[i][k]];
            for (auto it = std::upper_bound(hits.begin(), hits.end(), i); it != hits.end(); ++it)
                if (!gone[*it] && !(has_vec && !items[*it].vec.empty())) cand.push_back(*it);
        }
        if (has_vec)
            for (auto it = std::upper_bound(embedded.begin(), embedded.end(), i);
                 it != embedded.end(); ++it)
                if (!gone[*it]) cand.push_back(*it);
        std::sort(cand.begin(), cand.end());
        cand.erase(std::unique(cand.begin(), cand.end()), cand.end());

        for (size_t j : cand) {
            const double sim = (has_vec && !items[j].vec.empty())
                                   ? cosine(items[i].vec, items[j].vec)
                                   : jaccardSorted(toks[i], toks[j]);
            if (sim < threshold) continue;
            const bool keep_i = items[i].frequency >= items[j].frequency;
            out.push_back({keep_i ? i : j, keep_i ? j : i, sim});
            gone[keep_i ? j : i] = 1;
            if (!keep_i) break;  // i is a loser now: it must not absorb others
        }
    }
    return out;
}

}  // namespace icmg::imem
