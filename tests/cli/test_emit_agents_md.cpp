// TDD (2026-07-05): emit-agents-md merge semantics.
// Feature #2 from docs/plans/2026-07-04-feature-research-2026-landscape.md
// (DO FIRST). Pure-function layer: sync an icmg-managed routing block into
// AGENTS.md idempotently, preserving hand-written user content.
// 2026-12-14: the block now goes through planAgentsBlocks (keep-user-edit
// rules shared with `icmg init`), and init's routing block is never replaced.

#include "../test_main.hpp"
#include "../../src/cli/emit_agents_md.hpp"

#include <string>

using icmg::cli::emitAgentsBlocks;
using icmg::cli::hookHash;
using icmg::cli::icmgRoutingBlock;
using icmg::cli::initOwnsRoutingBlock;
using icmg::cli::kRoutingBlockEnd;
using icmg::cli::kRoutingBlockStart;
using icmg::cli::planAgentsBlocks;
using icmg::cli::wrapIcmgBlock;

namespace {
// Fresh file, no manifest record, not git-tracked.
std::string emitInto(const std::string& existing, const std::string& recorded = "") {
    std::map<std::string, std::string> m;
    if (!recorded.empty()) m[icmg::cli::agentsBlockKey(kRoutingBlockStart)] = recorded;
    return planAgentsBlocks(existing, "AGENTS.md", emitAgentsBlocks(), m, false, false).text;
}
}  // namespace

// 1. Empty input -> emits both markers wrapping the body.
TEST("emit-agents-md: empty input gets the managed block with markers") {
    std::string out = emitInto("");
    ASSERT_CONTAINS(out, kRoutingBlockStart);
    ASSERT_CONTAINS(out, kRoutingBlockEnd);
    ASSERT_CONTAINS(out, "icmg context");
}

// 2. Idempotent: re-emitting yields identical output (no blank-line growth).
TEST("emit-agents-md: sync is idempotent") {
    std::string once  = emitInto("# Head\n");
    std::string twice = emitInto(once);
    ASSERT_EQ(once, twice);
}

// 3. User content ABOVE the block is preserved.
TEST("emit-agents-md: preserves hand-written content above the block") {
    std::string out = emitInto("# My Project\n\nHand-written rules here.\n");
    ASSERT_CONTAINS(out, "Hand-written rules here.");
    ASSERT_CONTAINS(out, "icmg context");
}

// 4. A pristine older emit block is replaced, never duplicated.
TEST("emit-agents-md: re-emit replaces a pristine old block, no duplication") {
    const std::string old_block = wrapIcmgBlock("OLD_BODY");
    std::string second = emitInto("# Head\n\n" + old_block + "tail\n", hookHash(old_block));
    ASSERT_NOT_CONTAINS(second, "OLD_BODY");
    auto p = second.find(kRoutingBlockStart);
    ASSERT_TRUE(second.find(kRoutingBlockStart, p + 1) == std::string::npos);
    ASSERT_CONTAINS(second, "# Head");
    ASSERT_CONTAINS(second, "tail");
}

// 5. A block the user edited after emit wrote it is kept.
TEST("emit-agents-md: a user-edited block is kept") {
    const std::string tmpl = wrapIcmgBlock(icmgRoutingBlock());
    const std::string edited = wrapIcmgBlock(icmgRoutingBlock() + "| My row | `x` |\n");
    std::string out = emitInto("# Head\n\n" + edited, hookHash(tmpl));
    ASSERT_CONTAINS(out, "| My row |");
}

// 6. init's fuller routing block is recognised (the command leaves it alone).
TEST("emit-agents-md: detects init's routing block") {
    std::string init_file = std::string(kRoutingBlockStart) +
        "\n## icmg routing (auto-inserted by `icmg init`)\n\nrows\n" + kRoutingBlockEnd + "\n";
    ASSERT_TRUE(initOwnsRoutingBlock(init_file));
    ASSERT_TRUE(!initOwnsRoutingBlock(emitInto("")));
    ASSERT_TRUE(!initOwnsRoutingBlock("## icmg routing (auto-inserted by `icmg init`)\n"));
}

// 7. The default routing block advertises icmg-first primitives.
TEST("emit-agents-md: default routing block lists icmg primitives") {
    std::string b = icmgRoutingBlock();
    ASSERT_CONTAINS(b, "icmg context");
    ASSERT_CONTAINS(b, "icmg graph symbol");
    ASSERT_CONTAINS(b, "icmg parallel");
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
