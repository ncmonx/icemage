// 2026-06-06: auto-consolidate decision helpers (feature #6). Pure threshold+cooldown math.
#include "../test_main.hpp"
#include "../../src/imem/auto_consolidate.hpp"
#include "../../src/imem/near_dupes.hpp"
#include "../../src/embed/embedder.hpp"
#include "../../src/cli/base_command.hpp"
#include "../../src/core/config.hpp"
#include "../../src/core/db.hpp"
#include "../../src/core/registry.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>

using namespace icmg::imem;

TEST("auto_consolidate: below threshold -> no act") {
    ASSERT_FALSE(shouldAutoConsolidate(999, 1000, /*last*/0, /*now*/1000000, /*cd*/86400));
    ASSERT_FALSE(shouldShowHint(999, 1000, 0, 1000000, 86400));
}

TEST("auto_consolidate: at threshold + cooldown elapsed -> act") {
    ASSERT_TRUE(shouldAutoConsolidate(1000, 1000, 0, 1000000, 86400));
    ASSERT_TRUE(shouldShowHint(1000, 1000, 0, 1000000, 86400));
}

TEST("auto_consolidate: above threshold but within cooldown -> no act") {
    long long now = 1000000, last = now - 100; // 100s ago, cd 86400
    ASSERT_FALSE(shouldAutoConsolidate(5000, 1000, last, now, 86400));
    ASSERT_FALSE(shouldShowHint(5000, 1000, last, now, 86400));
}

TEST("auto_consolidate: threshold <= 0 disables") {
    ASSERT_FALSE(shouldAutoConsolidate(99999, 0, 0, 1000000, 86400));
    ASSERT_FALSE(shouldShowHint(99999, 0, 0, 1000000, 86400));
}

TEST("auto_consolidate: zoneMarkerName sanitizes unsafe chars") {
    ASSERT_EQ(zoneMarkerName("default"), std::string("consolidate-default.ts"));
    ASSERT_EQ(zoneMarkerName("a/b c.d"), std::string("consolidate-a_b_c_d.ts"));
    ASSERT_EQ(zoneMarkerName("_keep"),   std::string("consolidate-_keep.ts"));
}

namespace {
// Reference: compare every pair, straight from the definition.
std::vector<DupeMerge> slowDupes(const std::vector<DupeItem>& v, double t) {
    std::vector<DupeMerge> out;
    std::vector<char> gone(v.size(), 0);
    for (size_t i = 0; i < v.size(); ++i)
        for (size_t j = i + 1; j < v.size() && !gone[i]; ++j) {
            if (gone[j]) continue;
            double sim;
            if (!v[i].vec.empty() && !v[j].vec.empty()) {
                sim = icmg::embed::cosine(v[i].vec, v[j].vec);
            } else {
                auto a = dupes_detail::words(v[i].text), b = dupes_detail::words(v[j].text);
                std::vector<std::string> both;
                std::set_intersection(a.begin(), a.end(), b.begin(), b.end(),
                                      std::back_inserter(both));
                const size_t uni = a.size() + b.size() - both.size();
                sim = uni ? (double)both.size() / (double)uni : 0.0;
            }
            if (sim < t) continue;
            const bool keep_i = v[i].frequency >= v[j].frequency;
            out.push_back({keep_i ? i : j, keep_i ? j : i, sim});
            gone[keep_i ? j : i] = 1;
        }
    return out;
}
}  // namespace

TEST("consolidate near_dupes: same merges as comparing every pair") {
    std::mt19937 rng(7);
    size_t total = 0;
    for (double t : {0.3, 0.5, 0.75, 0.85, 1.0}) {
        for (int round = 0; round < 40; ++round) {
            std::vector<DupeItem> v;
            for (int i = 0; i < 60; ++i) {
                DupeItem d;
                if (!v.empty() && rng() % 2) {
                    d.text = v[rng() % v.size()].text;       // near copy
                    if (rng() % 2) d.text += " extra" + std::to_string(rng() % 5);
                } else {
                    const int n = (int)(rng() % 12);         // may be empty
                    for (int k = 0; k < n; ++k) d.text += "word" + std::to_string(rng() % 30) + " ";
                }
                d.frequency = (int)(rng() % 4);
                if (rng() % 3 == 0) d.vec = {(float)(rng() % 5), (float)(rng() % 5), 1.0f};
                v.push_back(d);
            }
            auto fast = findNearDupes(v, t, icmg::embed::cosine);
            auto slow = slowDupes(v, t);
            ASSERT_EQ(fast.size(), slow.size());
            for (size_t k = 0; k < fast.size(); ++k) {
                ASSERT_EQ(fast[k].keeper, slow[k].keeper);
                ASSERT_EQ(fast[k].loser, slow[k].loser);
            }
            total += fast.size();
        }
    }
    ASSERT_TRUE(total > 1000);
}

TEST("consolidate near_dupes: a removed note never absorbs another one") {
    std::vector<DupeItem> v = {{"alpha beta gamma", 1, {}},
                               {"alpha beta gamma", 5, {}},
                               {"alpha beta gamma", 1, {}}};
    auto m = findNearDupes(v, 0.85, icmg::embed::cosine);
    ASSERT_EQ(m.size(), (size_t)2);
    ASSERT_EQ(m[0].keeper, (size_t)1);
    ASSERT_EQ(m[1].keeper, (size_t)1);
}

TEST("consolidate near_dupes: stops when told and keeps the merges found so far") {
    std::vector<DupeItem> v = {{"alpha beta gamma", 1, {}}, {"alpha beta gamma", 1, {}},
                               {"delta omega sigma", 1, {}}, {"delta omega sigma", 1, {}}};
    int asked = 0;
    bool stopped = false;
    auto m = findNearDupes(v, 0.85, icmg::embed::cosine, [&] { return ++asked > 1; }, &stopped);
    ASSERT_TRUE(stopped);
    ASSERT_EQ(m.size(), (size_t)1);

    stopped = false;
    m = findNearDupes(v, 0.85, icmg::embed::cosine, [] { return false; }, &stopped);
    ASSERT_FALSE(stopped);
    ASSERT_EQ(m.size(), (size_t)2);
}

TEST("consolidate command: skips while another one holds the project lock") {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "icmg_consolidate_lock_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const std::string db = (dir / "data.db").string();
    const std::string lock = db + ".consolidate.lock";
    auto& cfg = icmg::core::Config::instance();
    icmg::core::ensureProjectDb(db);
    cfg.setProjectDbOverride(db);

    auto run = [] {
        std::ostringstream buf;
        auto* old = std::cout.rdbuf(buf.rdbuf());
        try {
            icmg::core::Registry<icmg::cli::BaseCommand>::instance()
                .create("memory-consolidate")->run({});
        } catch (const std::exception& e) { buf << "threw: " << e.what(); }
        std::cout.rdbuf(old);
        return buf.str();
    };
    { std::ofstream f(lock); }               // held, owner not written yet
    const std::string held = run();
    const bool kept = fs::exists(lock);
    fs::remove(lock, ec);
    const std::string free = run();
    const bool released = !fs::exists(lock);
    cfg.clearProjectDbOverride();
    fs::remove_all(dir, ec);

    ASSERT_CONTAINS(held, "already running");
    ASSERT_TRUE(kept);                       // never removes someone else's lock
    ASSERT_CONTAINS(free, "< 2 nodes");
    ASSERT_TRUE(released);
}

TEST("auto_consolidate: marker round-trip + missing/corrupt -> 0") {
    namespace fs = std::filesystem;
    fs::path p = fs::temp_directory_path() / "icmg_consolidate_marker_test.ts";
    std::error_code ec; fs::remove(p, ec);
    ASSERT_EQ(readMarkerTs(p.string()), 0LL);          // missing -> 0
    writeMarkerTs(p.string(), 1730000000LL);
    ASSERT_EQ(readMarkerTs(p.string()), 1730000000LL); // round-trip
    { std::ofstream f(p); f << "not-a-number"; }
    ASSERT_EQ(readMarkerTs(p.string()), 0LL);          // corrupt -> 0
    fs::remove(p, ec);
}
