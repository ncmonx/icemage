// 2026-11-03 TDD: BM25 word tokenizer, default (ICMG_BM25_TOKENIZER=legacy reverts).
#include "../test_main.hpp"
#include "../../src/core/db.hpp"
#include "../../src/core/migrator.hpp"
#include "../../src/imem/bm25_tokenize.hpp"
#include "../../src/imem/memory_store.hpp"
#include "../../src/imem/scorer.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace icmg::imem;

namespace {
void setEnv(const char* k, const char* v) {
#ifdef _WIN32
    _putenv_s(k, v ? v : "");
#else
    if (v) setenv(k, v, 1); else unsetenv(k);
#endif
}
bool has(const std::vector<std::string>& v, const std::string& t) {
    return std::find(v.begin(), v.end(), t) != v.end();
}
}  // namespace

TEST("bm25-tokenize: splits on punctuation inside tokens and lowercases") {
    auto t = wordTokenize("I'd love the Corgi's new trick: roll-dance, 2x!");
    ASSERT_TRUE(has(t, "corgi"));
    ASSERT_TRUE(has(t, "roll"));
    ASSERT_TRUE(has(t, "dance"));
    ASSERT_TRUE(has(t, "trick"));
    ASSERT_TRUE(has(t, "2x"));
    ASSERT_FALSE(has(t, "corgi's"));
    ASSERT_FALSE(has(t, "roll-dance"));
}

TEST("bm25-tokenize: drops stopwords and single-char tokens") {
    auto t = wordTokenize("What is the name of my dog");
    ASSERT_FALSE(has(t, "what"));
    ASSERT_FALSE(has(t, "the"));
    ASSERT_FALSE(has(t, "my"));
    ASSERT_TRUE(has(t, "name"));
    ASSERT_TRUE(has(t, "dog"));
    ASSERT_TRUE(isBm25Stopword("the"));
    ASSERT_FALSE(isBm25Stopword("corgi"));
}

TEST("bm25-tokenize: keeps UTF-8 words whole") {
    auto t = wordTokenize("kucing café");
    ASSERT_TRUE(has(t, "kucing"));
    ASSERT_TRUE(has(t, "caf\xC3\xA9"));
}

TEST("bm25-tokenize: word tokenizer is the default, legacy only via env") {
    setEnv(kBm25TokenizerEnv, nullptr);
    ASSERT_TRUE(bm25WordTokenizerFromEnv());
    icmg::core::Db db(":memory:");
    icmg::core::Migrator mig("__nonexistent_migrations_dir__");  // embedded path
    mig.runAll(db);
    MemoryStore store(db);
    MemoryNode a; a.topic = "pets"; a.content = "Biscuit's favourite trick is roll-dance";
    store.store(a, /*force=*/true);
    Scorer::instance().invalidate();
    // default (word): "roll" matches inside "roll-dance"
    auto r = store.recallAsOf("roll", 4000000000LL, 5);
    ASSERT_FALSE(r.empty());
    ASSERT_CONTAINS(r[0].content, "roll-dance");

    setEnv(kBm25TokenizerEnv, kBm25TokenizerLegacy);
    ASSERT_FALSE(bm25WordTokenizerFromEnv());
    Scorer::instance().invalidate();
    // legacy: "roll-dance" is one token, so "roll" does not match
    bool legacyEmpty = store.recallAsOf("roll", 4000000000LL, 5).empty();
    setEnv(kBm25TokenizerEnv, nullptr);
    Scorer::instance().invalidate();
    ASSERT_TRUE(legacyEmpty);
}

// "" when equal up to rounding, else both values. Compilers may round the same
// formula differently in two functions (e.g. FMA), which moves the last digit.
static std::string scoreDiff(double got, double want) {
    constexpr double kMaxRelDiff = 1e-12;
    if (std::fabs(got - want) <= kMaxRelDiff * std::fabs(want)) return "";
    char buf[96];
    std::snprintf(buf, sizeof buf, "got %.17g want %.17g", got, want);
    return buf;
}

// v2.35: rankFresh tokenizes each note once. It must return the same notes in
// the same order as fit() + rank(), in both tokenizer modes.
static void checkRankFreshParity() {
    static const char* words[] = {"graph", "recall", "timeout", "Scanner", "the", "memory",
                                  "build", "x", "should", "kucing", "caf\xC3\xA9", "node-id"};
    constexpr unsigned kWords = sizeof(words) / sizeof(words[0]);
    unsigned seed = 12345;
    auto rnd = [&](unsigned n) { seed = seed * 1103515245u + 12345u; return (seed >> 16) % n; };
    std::vector<MemoryNode> corpus;
    for (int i = 0; i < 200; ++i) {
        MemoryNode n;
        n.id         = i + 1;
        n.topic      = words[rnd(kWords)];
        for (unsigned k = rnd(40); k > 0; --k) n.content += std::string(words[rnd(kWords)]) + " ";
        n.keywords   = words[rnd(kWords)];
        n.importance = (int)rnd(4);
        n.frequency  = (int)rnd(9);
        n.pinned     = rnd(20) == 0;   // times stay 0: scores must not depend on the clock
        corpus.push_back(n);
    }
    auto& s = Scorer::instance();
    for (const char* q : {"graph recall", "timeout timeout scanner", "the", "absent", "",
                          "memory absent caf\xC3\xA9", "node-id should"}) {
        for (int limit : {1, 10, 500}) {
            s.reset();
            s.fit(corpus);
            auto want = s.rank(q, corpus, limit);
            s.reset();   // rankFresh must not lean on fitted state
            auto got = s.rankFresh(q, corpus, limit);
            ASSERT_EQ(got.size(), want.size());
            for (size_t i = 0; i < got.size(); ++i) {
                ASSERT_EQ(got[i].id, want[i].id);
                ASSERT_EQ(scoreDiff(got[i].score, want[i].score), std::string());
                ASSERT_EQ(scoreDiff(got[i].bm25_score, want[i].bm25_score), std::string());
                ASSERT_TRUE(got[i].content == want[i].content);
            }
        }
    }
    ASSERT_FALSE(s.rankFresh("graph recall", corpus, 10).empty());
    s.reset();
}

TEST("bm25-tokenize: rankFresh equals fit + rank") {
    setEnv(kBm25TokenizerEnv, nullptr);
    checkRankFreshParity();
}

TEST("bm25-tokenize: rankFresh equals fit + rank with the legacy tokenizer") {
    setEnv(kBm25TokenizerEnv, kBm25TokenizerLegacy);
    checkRankFreshParity();
    setEnv(kBm25TokenizerEnv, nullptr);
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
