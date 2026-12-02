// Opt-in bench (ICMG_TEST_BENCH=1): where does `skill index` time go per
// chunk -- tokenizer vs ONNX run? Prints ms/op; asserts only sanity.

#include "../test_main.hpp"
#include "../../src/embed/embedder.hpp"
#include "../../src/imem/skill_chunker.hpp"

#include <chrono>
#include <iostream>
#include <string>

using namespace icmg;

namespace {
std::string sampleSkill() {
    std::string s = "# Sample skill\n\nUse this skill when building C++ with CMake.\n\n";
    for (int i = 0; i < 12; ++i) {
        s += "## Section " + std::to_string(i) + "\n\n";
        for (int j = 0; j < 6; ++j)
            s += "Configure the build with presets, run ctest, keep warnings at zero, "
                 "and prefer target_link_libraries over global flags. ";
        s += "\n\n";
    }
    return s;
}
double msSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
}  // namespace

TEST("bench skill embed: chunk + embed cost per op") {
    auto t0 = std::chrono::steady_clock::now();
    auto e = embed::makeEmbedder();
    double load = msSince(t0);
    if (!e || !e->available()) { std::cout << "    (no embedder; skipped)\n"; return; }

    std::string body = sampleSkill();
    t0 = std::chrono::steady_clock::now();
    auto chunks = imem::SkillChunker::split(body, "skill-sample");
    double split = msSince(t0);
    ASSERT_TRUE(!chunks.empty());

    (void)e->embed(chunks[0].content);  // first run builds the session
    t0 = std::chrono::steady_clock::now();
    int n = 0;
    for (int r = 0; r < 5; ++r)
        for (auto& c : chunks) { ASSERT_EQ((int)e->embed(c.content).size(), 384); ++n; }
    double per = msSince(t0) / n;

    std::cout << "    load=" << load << "ms split=" << split << "ms chunks="
              << chunks.size() << " embed=" << per << "ms/chunk\n";
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
