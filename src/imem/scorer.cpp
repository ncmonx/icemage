#include "scorer.hpp"
#include "actr_activation.hpp"   // 2026-11-11: ICMG_RECENCY=actr
#include "bm25_tokenize.hpp"
#include "memory_tier.hpp"   // A1: tier tie-breaker for recall ranking
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <iterator>

namespace icmg::imem {

Scorer& Scorer::instance() {
    static Scorer inst;
    return inst;
}

std::vector<std::string> Scorer::tokenize(const std::string& text) const {
    // 2026-11-03: word tokenizer is the default; ICMG_BM25_TOKENIZER=legacy keeps
    // the whitespace path below. See bm25_tokenize.hpp.
    if (bm25WordTokenizerFromEnv()) return wordTokenize(text);
    std::vector<std::string> tokens;
    std::istringstream ss(text);
    std::string t;
    while (ss >> t) {
        // lowercase
        std::transform(t.begin(), t.end(), t.begin(), ::tolower);
        // strip leading/trailing punctuation
        while (!t.empty() && !std::isalnum((unsigned char)t.front())) t.erase(t.begin());
        while (!t.empty() && !std::isalnum((unsigned char)t.back()))  t.pop_back();
        if (t.size() >= 2) tokens.push_back(t); // skip single-char tokens
    }
    return tokens;
}

std::string Scorer::document(const MemoryNode& node) const {
    // Concatenate searchable fields; topic gets extra weight via repetition
    return node.topic + " " + node.topic + " " + node.content + " " + node.keywords;
}

void Scorer::fit(const std::vector<MemoryNode>& corpus) {
    if (!dirty_) return;

    df_.clear();
    N_     = (int)corpus.size();
    avgdl_ = 0.0;

    for (auto& node : corpus) {
        auto tokens = tokenize(document(node));
        avgdl_ += tokens.size();

        // Unique terms per doc
        std::vector<std::string> sorted_tokens = tokens;
        std::sort(sorted_tokens.begin(), sorted_tokens.end());
        sorted_tokens.erase(std::unique(sorted_tokens.begin(), sorted_tokens.end()),
                            sorted_tokens.end());
        for (auto& t : sorted_tokens) df_[t]++;
    }

    if (N_ > 0) avgdl_ /= N_;
    dirty_ = false;
}

double Scorer::idf(const std::string& term) const {
    auto it = df_.find(term);
    int df = (it == df_.end()) ? 0 : it->second;
    return idfOf(N_, df);
}

// Smoothed IDF: log((N+1)/(df+1) + 1)
double Scorer::idfOf(int n_docs, int df) {
    return std::log(static_cast<double>(n_docs + 1) / (df + 1) + 1.0);
}

double Scorer::termScore(double tf, double idf, double dl, double avgdl) {
    const double len_norm = k1_ * (1.0 - b_ + b_ * (avgdl > 0 ? dl / avgdl : 1.0));
    return idf * (tf * (k1_ + 1.0)) / (tf + len_norm);
}

double Scorer::bm25(const std::string& query, const MemoryNode& node) const {
    auto q_tokens = tokenize(query);
    auto d_tokens = tokenize(document(node));
    double dl = static_cast<double>(d_tokens.size());

    // Build term-frequency map for document
    std::unordered_map<std::string, int> tf_map;
    for (auto& t : d_tokens) tf_map[t]++;

    double score = 0.0;
    for (auto& qt : q_tokens) {
        auto it = tf_map.find(qt);
        if (it == tf_map.end()) continue;
        score += termScore(it->second, idf(qt), dl, avgdl_);
    }
    return score;
}

double Scorer::recencyDecay(int64_t last_used) const {
    if (last_used <= 0) return 0.5; // never used → moderate decay
    int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    double hours = static_cast<double>(now - last_used) / 3600.0;
    return std::exp(-0.01 * hours);
}

// v1.20.0 (Task M1): access-aware decay. Hot memories (frequently recalled)
// decay slower than cold ones. Formula: decay_factor = 1 / (1 + freq*0.1).
// freq=0 → factor=1.0 (no boost); freq=10 → 0.5 (decay rate halved);
// freq=100 → 0.09 (decay nearly suppressed). Multiplied INTO recencyDecay
// (effectively flattens the exponential curve for hot memos).
double Scorer::accessAwareDecay(int64_t last_used, int freq) const {
    double base = recencyDecay(last_used);
    if (freq <= 0) return base;
    // Approach 1.0 asymptotically as freq grows. Bounded so very-hot memos
    // don't escape decay entirely.
    double boost = 1.0 / (1.0 + freq * 0.1);
    return base + (1.0 - base) * (1.0 - boost);
}

// Phase 67 T15: age-based exponential decay envelope (created_at, days).
// Complements recencyDecay (which resets on use): even frequently-used
// memories get demoted if their underlying knowledge is months old, since
// codebase reality drifts. Half-life ≈ 90 days at λ=0.0077.
//
// v1.21.9 (M2): tier-aware decay rate. Critical memories never decay
// (λ=0); high decays at half the medium rate (~180d half-life); low at
// double (~45d). See importanceDecayMultiplier in memory_node.hpp.
double Scorer::ageDecay(int64_t created_at, int importance) const {
    if (created_at <= 0) return 1.0;  // unknown age → no penalty
    double tier_mult = imem::importanceDecayMultiplier(importance);
    if (tier_mult <= 0.0) return 1.0;  // critical — frozen
    int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    double days = static_cast<double>(now - created_at) / 86400.0;
    return std::exp(-0.0077 * tier_mult * days);
}

std::vector<double> Scorer::normalizeMinMax(const std::vector<double>& raw) {
    if (raw.empty()) return {};
    double lo = raw[0], hi = raw[0];
    for (double v : raw) { if (v < lo) lo = v; if (v > hi) hi = v; }
    double range = hi - lo;
    std::vector<double> out(raw.size());
    if (range <= 0.0) {
        // Single value or all-equal -- no meaningful spread; treat every
        // candidate as maximally relevant rather than dividing by zero.
        std::fill(out.begin(), out.end(), 1.0);
        return out;
    }
    for (size_t i = 0; i < raw.size(); ++i) out[i] = (raw[i] - lo) / range;
    return out;
}

double Scorer::entityOverlapScore(const std::vector<std::string>& query_entities,
                                   const std::string& candidate_keywords) {
    if (query_entities.empty()) return 0.0;
    size_t hits = 0;
    for (const auto& ent : query_entities) {
        if (!ent.empty() && candidate_keywords.find(ent) != std::string::npos) ++hits;
    }
    return static_cast<double>(hits) / static_cast<double>(query_entities.size());
}

int Scorer::levenshteinCapped(const std::string& a, const std::string& b, int cap) {
    int la = (int)a.size(), lb = (int)b.size();
    if (std::abs(la - lb) > cap) return cap + 1;  // length gap alone exceeds cap
    // Two-row DP, capped: any cell that could never come in under `cap`
    // isn't tracked precisely -- we still fill the row but early-exit the
    // whole call if the running row minimum already exceeds cap.
    std::vector<int> prev(lb + 1), cur(lb + 1);
    for (int j = 0; j <= lb; ++j) prev[j] = j;
    for (int i = 1; i <= la; ++i) {
        cur[0] = i;
        int row_min = cur[0];
        for (int j = 1; j <= lb; ++j) {
            int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[j] = std::min({ prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost });
            row_min = std::min(row_min, cur[j]);
        }
        if (row_min > cap) return cap + 1;  // early exit -- can't recover
        std::swap(prev, cur);
    }
    int d = prev[lb];
    return d > cap ? cap + 1 : d;
}

double Scorer::fuzzyTokenOverlap(const std::vector<std::string>& query_tokens,
                                  const std::vector<std::string>& corpus_tokens,
                                  int max_edit_distance) {
    if (query_tokens.empty()) return 0.0;
    size_t hits = 0;
    for (const auto& q : query_tokens) {
        for (const auto& c : corpus_tokens) {
            if (levenshteinCapped(q, c, max_edit_distance) <= max_edit_distance) {
                ++hits;
                break;
            }
        }
    }
    return static_cast<double>(hits) / static_cast<double>(query_tokens.size());
}

double Scorer::score(const std::string& query, const MemoryNode& node) const {
    auto d = scoreDetailed(query, node);
    return d.total;
}

Scorer::ScoreDetail Scorer::scoreDetailed(const std::string& query,
                                           const MemoryNode& node) const {
    ScoreDetail d = withBm25(bm25(query, node), node);

    // Matched tokens
    auto q_tokens = tokenize(query);
    auto d_tokens = tokenize(document(node));
    std::sort(d_tokens.begin(), d_tokens.end());
    for (auto& qt : q_tokens) {
        if (std::binary_search(d_tokens.begin(), d_tokens.end(), qt))
            d.matched_tokens.push_back(qt);
    }
    return d;
}

Scorer::ScoreDetail Scorer::withBm25(double bm25, const MemoryNode& node) const {
    ScoreDetail d;
    d.bm25           = bm25;
    if (actrRecencyFromEnv()) {
        // 2026-11-11 opt-in: ACT-R base-level activation folds recency AND
        // use count into one power-law multiplier (actr_activation.hpp).
        d.recency = actrRecencyMultAt(node.frequency, node.last_used, node.created_at,
                                      actrNowSec());
        d.freq    = 1.0;
    } else {
        // v1.20.0 (M1): access-aware decay — hot memos decay slower.
        d.recency = accessAwareDecay(node.last_used, node.frequency);
        // log(2 + freq): floor at log(2)≈0.69 so unvisited nodes (freq=0) are still rankable.
        d.freq    = std::log(2.0 + node.frequency);
    }

    static const double mult[4] = {0.5, 1.0, 1.5, 2.0};
    int imp = std::max(0, std::min(3, node.importance));
    d.importance_mult = mult[imp];

    // Phase 67 T15: age envelope multiplied in.
    // v1.21.9 (M2): tier-aware — critical never decays, high half rate, low double.
    double age_mult = ageDecay(node.created_at, node.importance);

    // Phase 75: pinned (decision-anchor) boost. Pinned memory always wins over
    // recency-only ranking — anti-cognition-drift defense.
    double pin_mult = node.pinned ? 10.0 : 1.0;

    d.total = d.bm25 * d.recency * d.freq * d.importance_mult
            * node.feedback_bias * age_mult * pin_mult;
    return d;
}

std::vector<MemoryNode> Scorer::rankFresh(const std::string& query,
                                          const std::vector<MemoryNode>& corpus,
                                          int limit) const {
    const auto q_tokens = tokenize(query);
    if (q_tokens.empty() || corpus.empty() || limit <= 0) return {};

    // Distinct query words; q_slot keeps the repeats, which count twice in rank().
    std::vector<std::string> terms;
    std::vector<size_t> q_slot;
    for (const auto& t : q_tokens) {
        size_t k = std::find(terms.begin(), terms.end(), t) - terms.begin();
        if (k == terms.size()) terms.push_back(t);
        q_slot.push_back(k);
    }

    const size_t T = terms.size();
    std::vector<int> tf(corpus.size() * T, 0), df(T, 0);
    std::vector<double> dl(corpus.size(), 0.0);
    const bool word_mode = bm25WordTokenizerFromEnv();
    double avgdl = 0.0;
    for (size_t i = 0; i < corpus.size(); ++i) {
        int* row = &tf[i * T];
        size_t len = 0;
        auto count = [&](const std::string& w) {
            ++len;
            for (size_t k = 0; k < T; ++k)
                if (w == terms[k]) { ++row[k]; break; }
        };
        if (word_mode) forEachWord(document(corpus[i]), count);
        else for (const auto& w : tokenize(document(corpus[i]))) count(w);
        dl[i] = static_cast<double>(len);
        avgdl += dl[i];
        for (size_t k = 0; k < T; ++k) df[k] += row[k] > 0;
    }
    avgdl /= static_cast<int>(corpus.size());

    std::vector<double> idf(T);
    for (size_t k = 0; k < T; ++k) idf[k] = idfOf(static_cast<int>(corpus.size()), df[k]);

    // Scored copies of matching notes only; a note without a query word scores 0.
    std::vector<std::pair<size_t, ScoreDetail>> hits;
    for (size_t i = 0; i < corpus.size(); ++i) {
        double s = 0.0;
        for (size_t k : q_slot)
            if (int n = tf[i * T + k]) s += termScore(n, idf[k], dl[i], avgdl);
        if (s <= 0.0) continue;
        auto d = withBm25(s, corpus[i]);
        if (d.total > 0.0) hits.emplace_back(i, std::move(d));
    }

    // Only ids, times and scores matter for the order, so sort light stand-ins.
    std::vector<MemoryNode> order(hits.size());
    for (size_t h = 0; h < hits.size(); ++h) {
        const auto& src = corpus[hits[h].first];
        order[h].id         = static_cast<int64_t>(h);
        order[h].score      = hits[h].second.total;
        order[h].last_used  = src.last_used;
        order[h].frequency  = src.frequency;
        order[h].importance = src.importance;
    }
    sortByScore(order);

    std::vector<MemoryNode> out;
    for (const auto& o : order) {
        if ((int)out.size() >= limit) break;
        const auto& [i, d] = hits[static_cast<size_t>(o.id)];
        out.push_back(corpus[i]);
        setScores(out.back(), d);
    }
    return out;
}

std::vector<MemoryNode> Scorer::rank(const std::string& query,
                                      std::vector<MemoryNode> nodes,
                                      int limit) const {
    for (auto& n : nodes) {
        setScores(n, scoreDetailed(query, n));
    }
    sortByScore(nodes);

    // Remove zero-score nodes (no query match)
    nodes.erase(std::remove_if(nodes.begin(), nodes.end(),
        [](const MemoryNode& n) { return n.score <= 0.0; }), nodes.end());

    if ((int)nodes.size() > limit) nodes.resize(limit);
    return nodes;
}

void Scorer::setScores(MemoryNode& n, const ScoreDetail& d) {
    n.score           = d.total;
    n.bm25_score      = d.bm25;
    n.recency         = d.recency;
    n.freq_score      = d.freq;
    n.importance_mult = d.importance_mult;
}

void Scorer::sortByScore(std::vector<MemoryNode>& nodes) {
    // Stable sort by score descending. A1 (opt-in via ICMG_RECALL_TIER_BOOST):
    // when two scores are ~equal (relative epsilon), break the tie by memory
    // tier (hot > warm > cold). This ONLY reorders near-equal scores -- where
    // stable_sort order was arbitrary anyway -- so it can never move a
    // well-separated pair (provably no regression). Default OFF => byte-identical
    // to the plain score-desc ordering.
    bool tier_boost = [] {
        const char* e = std::getenv("ICMG_RECALL_TIER_BOOST");
        return e && *e && *e != '0';
    }();
    if (tier_boost) {
        int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        std::stable_sort(nodes.begin(), nodes.end(),
            [now](const MemoryNode& a, const MemoryNode& b) {
                if (!scoresTied(a.score, b.score)) return a.score > b.score;
                int ra = tierRankOrder(memoryTier(a.last_used, a.frequency, a.importance, now));
                int rb = tierRankOrder(memoryTier(b.last_used, b.frequency, b.importance, now));
                if (ra != rb) return ra > rb;
                return a.score > b.score;  // stable within same tier
            });
    } else {
        std::stable_sort(nodes.begin(), nodes.end(),
            [](const MemoryNode& a, const MemoryNode& b) { return a.score > b.score; });
    }
}

} // namespace icmg::imem
