// `icmg skill index` speed: each skill file is processed once, the last file
// per node key wins (as before), and an unchanged skill (same content, same
// source, chunks present) is skipped unless --force.

#include "../test_main.hpp"
#include "../../src/cli/commands/skill_index_plan.hpp"

#include <string>
#include <vector>

using namespace icmg::cli;

TEST("skill index plan: same file via two roots is listed once") {
    // ~/.claude and ~/.claude/plugins both reach plugin skills.
    std::vector<std::string> in = {
        "C:/Users/u/.claude\\plugins\\p\\skills\\a.md",
        "C:/Users/u/.claude/plugins\\p\\skills\\a.md",
        "C:/Users/u/.claude\\skills\\b.md",
    };
    auto out = dedupeSkillFiles(in);
    ASSERT_EQ((int)out.size(), 2);
    ASSERT_EQ(out[0], in[0]);  // first spelling kept, order kept
    ASSERT_EQ(out[1], in[2]);
}

TEST("skill index plan: distinct files are all kept") {
    std::vector<std::string> in = {"/a/skills/x.md", "/a/skills/y.md", "/b/skills/x.md"};
    ASSERT_EQ((int)dedupeSkillFiles(in).size(), 3);
}

#ifdef _WIN32
TEST("skill index plan: Windows paths dedupe case-insensitively") {
    std::vector<std::string> in = {"C:/X/skills/A.md", "c:\\x\\SKILLS\\a.md"};
    ASSERT_EQ((int)dedupeSkillFiles(in).size(), 1);
}
#endif

TEST("skill index plan: last file per key wins, in file order") {
    std::vector<std::string> keys = {"skill-a", "skill-b", "skill-a", "", "skill-c"};
    auto idx = lastIndexPerKey(keys);
    ASSERT_EQ((int)idx.size(), 3);
    ASSERT_EQ((int)idx[0], 1);  // skill-b
    ASSERT_EQ((int)idx[1], 2);  // skill-a (the later one)
    ASSERT_EQ((int)idx[2], 4);  // skill-c; empty key dropped
}

TEST("skill index plan: unchanged skill with chunks is skipped") {
    SkillIndexState old{true, "body", "/s/a.md", true};
    ASSERT_FALSE(skillNeedsReindex(old, "body", "/s/a.md", /*wantsChunks=*/true, /*force=*/false));
}

TEST("skill index plan: new, changed, moved, chunkless or forced reindexes") {
    ASSERT_TRUE(skillNeedsReindex(SkillIndexState{}, "body", "/s/a.md", true, false));
    SkillIndexState old{true, "body", "/s/a.md", true};
    ASSERT_TRUE(skillNeedsReindex(old, "body2", "/s/a.md", true, false));
    ASSERT_TRUE(skillNeedsReindex(old, "body", "/s/b.md", true, false));
    ASSERT_TRUE(skillNeedsReindex(old, "body", "/s/a.md", true, /*force=*/true));
    SkillIndexState noChunks{true, "body", "/s/a.md", false};
    ASSERT_TRUE(skillNeedsReindex(noChunks, "body", "/s/a.md", true, false));
}

TEST("skill index plan: a skill that wants no chunks counts as unchanged without them") {
    SkillIndexState old{true, "desc", "/s/a.md", false};
    ASSERT_FALSE(skillNeedsReindex(old, "desc", "/s/a.md", /*wantsChunks=*/false, false));
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
