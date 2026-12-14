// TDD (2026-11-13, issue #281): `icmg update --apply` refreshes project hooks
// via `init --install-hooks --force`, and init used to overwrite every hook
// file unconditionally -- a user's local edits (e.g. an rg fallback added to
// .claude/grep-hook.js) were silently reset on every upgrade.
// Spec: init records the hash of every hook it writes in a manifest. On the
// next refresh a file whose content still matches the recorded hash is
// pristine (safe to upgrade); a file that differs was edited by the user and
// is kept, with the new template dropped next to it as <file>.icmg-new.
// Legacy files (no manifest record yet) that differ from the template are
// backed up to <file>.user-bak before being replaced.
#include "../test_main.hpp"
#include "../../src/cli/hook_preserve.hpp"
#include "../../src/core/inject_dedup.hpp"
#include "../../src/cli/agents_block.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using icmg::cli::HookAction;
using icmg::cli::decideHookAction;
using icmg::cli::hookHash;

TEST("hook_preserve: hash is stable and content-sensitive") {
    ASSERT_EQ(hookHash("abc"), hookHash("abc"));
    ASSERT_TRUE(hookHash("abc") != hookHash("abd"));
    ASSERT_EQ((int)hookHash("").size(), 16);
}

TEST("hook_preserve: missing file -> create") {
    ASSERT_TRUE(decideHookAction(false, "", "T", "", false) == HookAction::Create);
}

TEST("hook_preserve: identical to template -> unchanged") {
    ASSERT_TRUE(decideHookAction(true, "T", "T", "", false) == HookAction::Unchanged);
}

TEST("hook_preserve: pristine older template -> upgrade") {
    std::string old_tmpl = "OLD";
    ASSERT_TRUE(decideHookAction(true, old_tmpl, "NEW", hookHash(old_tmpl), false)
                == HookAction::Upgrade);
}

TEST("hook_preserve: user-edited hook is kept (the #281 regression)") {
    std::string written = "OLD";
    std::string edited  = "OLD + viaRg fallback";
    ASSERT_TRUE(decideHookAction(true, edited, "NEW", hookHash(written), false)
                == HookAction::KeepUser);
}

TEST("hook_preserve: --overwrite-hooks forces backup+write of user edits") {
    ASSERT_TRUE(decideHookAction(true, "EDITED", "NEW", hookHash("OLD"), true)
                == HookAction::BackupAndWrite);
}

TEST("hook_preserve: legacy file without record that differs -> backup+write") {
    ASSERT_TRUE(decideHookAction(true, "LEGACY", "NEW", "", false)
                == HookAction::BackupAndWrite);
}

// #309: icmg 2.34.2 wrote its first manifest in a repo whose hooks were
// hardened + git-tracked, took the legacy branch and clobbered all of them.
TEST("hook_preserve: legacy differing file is KEPT when tracked / --keep-hooks") {
    ASSERT_TRUE(decideHookAction(true, "HARDENED", "NEW", "", false, true)
                == HookAction::KeepUser);
}

TEST("hook_preserve: keep_unrecorded never blocks a pristine upgrade or create") {
    ASSERT_TRUE(decideHookAction(true, "OLD", "NEW", hookHash("OLD"), false, true)
                == HookAction::Upgrade);
    ASSERT_TRUE(decideHookAction(false, "", "NEW", "", false, true) == HookAction::Create);
}

TEST("hook_preserve: --overwrite-hooks still wins over keep_unrecorded") {
    ASSERT_TRUE(decideHookAction(true, "HARDENED", "NEW", "", true, true)
                == HookAction::BackupAndWrite);
}

TEST("hook_preserve: CRLF-only difference is Unchanged / Upgrade, not a user edit") {
    ASSERT_TRUE(decideHookAction(true, "a\r\nb\r\n", "a\nb\n", "", false, true)
                == HookAction::Unchanged);
    ASSERT_TRUE(decideHookAction(true, "OLD\r\n", "NEW\n", hookHash("OLD\n"), false, false)
                == HookAction::Upgrade);
    ASSERT_EQ(hookHash("x\ny\n"), hookHash("x\r\ny\r\n"));
    ASSERT_TRUE(hookHash("x\n") != hookHash("y\n"));
}

TEST("hook_preserve: git ls-files output parses CRLF-safe") {
    auto s = icmg::cli::parseGitLsFiles("hooks/icmg-cap-output.sh\r\ngrep-hook.js\n\n");
    ASSERT_EQ((int)s.size(), 2);
    ASSERT_TRUE(s.count("hooks/icmg-cap-output.sh") == 1);
    ASSERT_TRUE(s.count("grep-hook.js") == 1);
}

// #310: ICMG-FIRST rule once per session (on-disk marker, per-process hooks).
TEST("hook once: first claim emits, second is quiet, other session emits") {
    namespace dd = icmg::core::inject_dedup;
    fs::path dir = fs::temp_directory_path() / "icmg_hook_once_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    ASSERT_TRUE(dd::claimOnce(dir.string(), "sess-A", "RULE"));
    ASSERT_FALSE(dd::claimOnce(dir.string(), "sess-A", "RULE"));
    ASSERT_TRUE(dd::claimOnce(dir.string(), "sess-B", "RULE"));
    ASSERT_TRUE(dd::claimOnce(dir.string(), "sess-A", "OTHER RULE"));
    // no session id -> never silenced
    ASSERT_TRUE(dd::claimOnce(dir.string(), "", "RULE"));
    ASSERT_TRUE(dd::claimOnce(dir.string(), "", "RULE"));
    // hostile session id stays inside dir
    auto n = dd::onceMarkerName("../../x y", "R");
    ASSERT_TRUE(n.find('/') == std::string::npos && n.find(' ') == std::string::npos);
    fs::remove_all(dir, ec);
}

TEST("hook once: rule text is safe inside bash -c '...' + JSON") {
    std::string t = icmg::cli::kIcmgFirstRuleText;
    ASSERT_TRUE(t.find('\'') == std::string::npos);
    ASSERT_TRUE(t.find('"') == std::string::npos);
    ASSERT_TRUE(t.find('$') == std::string::npos);
    ASSERT_TRUE(t.find('`') == std::string::npos);
}

TEST("hook_preserve: manifest round-trips through the .claude dir") {
    fs::path dir = fs::temp_directory_path() / "icmg_hook_preserve_test";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    std::map<std::string, std::string> m;
    m["hooks/icmg-bash-rewrite.sh"] = hookHash("a");
    m["grep-hook.js"] = hookHash("b");
    ASSERT_TRUE(icmg::cli::saveHookManifest(dir, m));
    auto back = icmg::cli::loadHookManifest(dir);
    ASSERT_EQ((int)back.size(), 2);
    ASSERT_EQ(back["grep-hook.js"], hookHash("b"));
    fs::remove_all(dir, ec);
}

TEST("hook_preserve: corrupt or missing manifest loads empty") {
    fs::path dir = fs::temp_directory_path() / "icmg_hook_preserve_bad";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    ASSERT_EQ((int)icmg::cli::loadHookManifest(dir).size(), 0);
    { std::ofstream(dir / icmg::cli::kHookManifestName) << "{not json"; }
    ASSERT_EQ((int)icmg::cli::loadHookManifest(dir).size(), 0);
    fs::remove_all(dir, ec);
}

// ---------------------------------------------------------------------------
// AGENTS.md marked blocks (2026-12-14): `init --install-hooks --keep-hooks`
// replaced the whole <!-- icmg:start --> block, dropping 12 rows a user had
// added to the routing table, and grew one blank line after each block per
// run. The block now follows the same keep-user-edit rules as hook files.
// ---------------------------------------------------------------------------
using icmg::cli::refreshMarkedBlock;

namespace {
const std::string kS = "<!-- x:start -->";
const std::string kE = "<!-- x:end -->";
const std::string kTmpl = "<!-- x:start -->\nNEW\n<!-- x:end -->\n";
const std::string kOld  = "<!-- x:start -->\nOLD\n<!-- x:end -->\n";
const std::string kUser = "<!-- x:start -->\nOLD\nmy row\n<!-- x:end -->\n";
}  // namespace

TEST("agents block: absent -> appended once, with a blank-line separator") {
    auto r = refreshMarkedBlock("# Top\n", kS, kE, kTmpl, "", false, false);
    ASSERT_TRUE(r.action == HookAction::Create);
    ASSERT_EQ(r.text, "# Top\n\n" + kTmpl);
}

TEST("agents block: identical block is Unchanged and adds no blank line") {
    std::string f = "A\n" + kTmpl + "\nB\n";
    auto r = refreshMarkedBlock(f, kS, kE, kTmpl, "", false, false);
    ASSERT_TRUE(r.action == HookAction::Unchanged);
    ASSERT_EQ(r.text, f);
}

TEST("agents block: pristine older block upgrades without growing blank lines") {
    std::string f = "A\n" + kOld + "\nB\n";
    auto r = refreshMarkedBlock(f, kS, kE, kTmpl, hookHash(kOld), false, false);
    ASSERT_TRUE(r.action == HookAction::Upgrade);
    ASSERT_EQ(r.text, "A\n" + kTmpl + "\nB\n");
    auto again = refreshMarkedBlock(r.text, kS, kE, kTmpl, hookHash(kTmpl), false, false);
    ASSERT_EQ(again.text, r.text);
}

TEST("agents block: user-edited block (recorded hash differs) is kept") {
    std::string f = "A\n" + kUser + "B\n";
    auto r = refreshMarkedBlock(f, kS, kE, kTmpl, hookHash(kOld), false, false);
    ASSERT_TRUE(r.action == HookAction::KeepUser);
    ASSERT_EQ(r.text, f);
}

TEST("agents block: unrecorded edit kept when tracked/--keep-hooks, replaced otherwise") {
    std::string f = "A\n" + kUser + "B\n";
    auto keep = refreshMarkedBlock(f, kS, kE, kTmpl, "", false, true);
    ASSERT_TRUE(keep.action == HookAction::KeepUser);
    ASSERT_EQ(keep.text, f);
    auto repl = refreshMarkedBlock(f, kS, kE, kTmpl, "", false, false);
    ASSERT_TRUE(repl.action == HookAction::BackupAndWrite);
    ASSERT_EQ(repl.text, "A\n" + kTmpl + "B\n");
    auto ow = refreshMarkedBlock(f, kS, kE, kTmpl, hookHash(kOld), true, true);
    ASSERT_TRUE(ow.action == HookAction::BackupAndWrite);
}

TEST("agents block: CRLF file and block at EOF without newline are not user edits") {
    std::string crlf = "A\r\n<!-- x:start -->\r\nNEW\r\n<!-- x:end -->\r\nB\r\n";
    ASSERT_TRUE(refreshMarkedBlock(crlf, kS, kE, kTmpl, "", false, false).action
                == HookAction::Unchanged);
    std::string eof = "A\n<!-- x:start -->\nNEW\n<!-- x:end -->";
    ASSERT_TRUE(refreshMarkedBlock(eof, kS, kE, kTmpl, "", false, false).action
                == HookAction::Unchanged);
}

TEST("agents block: end marker before start is left alone") {
    std::string f = "<!-- x:end -->\n<!-- x:start -->\nNEW\n";
    auto r = refreshMarkedBlock(f, kS, kE, kTmpl, "", true, false);
    ASSERT_TRUE(r.malformed);
    ASSERT_EQ(r.text, f);
}

TEST("agents block: syncAgentsBlocks keeps an edit, drops .icmg-new, records hashes") {
    fs::path root = fs::temp_directory_path() / "icmg_agents_block_sync";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / ".claude");
    const std::vector<icmg::cli::MarkedBlock> blocks = {{kS, kE, kTmpl.c_str()}};
    auto slurp = [](const fs::path& p) {
        std::ifstream in(p, std::ios::binary); std::stringstream s; s << in.rdbuf(); return s.str();
    };
    // 1st run: creates the file + records the hash.
    icmg::cli::AgentsSyncOptions opt;
    icmg::cli::syncAgentsBlocks(root, blocks, opt);
    ASSERT_EQ(slurp(root / "AGENTS.md"), kTmpl);
    auto m = icmg::cli::loadHookManifest(root / ".claude");
    ASSERT_EQ(m[icmg::cli::agentsBlockKey(kS)], hookHash(kTmpl));
    // User edits the block; a newer template arrives -> edit kept, new beside it.
    { std::ofstream(root / "AGENTS.md", std::ios::binary) << "<!-- x:start -->\nNEW\nmine\n<!-- x:end -->\n"; }
    const std::string newer = "<!-- x:start -->\nNEWER\n<!-- x:end -->\n";
    const std::vector<icmg::cli::MarkedBlock> blocks2 = {{kS, kE, newer.c_str()}};
    icmg::cli::syncAgentsBlocks(root, blocks2, opt);
    ASSERT_EQ(slurp(root / "AGENTS.md"), "<!-- x:start -->\nNEW\nmine\n<!-- x:end -->\n");
    ASSERT_EQ(slurp(root / ("AGENTS.md" + std::string(icmg::cli::kHookNewSuffix))), newer);
    // User reverts to pristine -> next run upgrades and removes the .icmg-new.
    { std::ofstream(root / "AGENTS.md", std::ios::binary) << kTmpl; }
    icmg::cli::syncAgentsBlocks(root, blocks2, opt);
    ASSERT_EQ(slurp(root / "AGENTS.md"), newer);
    ASSERT_TRUE(!fs::exists(root / ("AGENTS.md" + std::string(icmg::cli::kHookNewSuffix))));
    fs::remove_all(root, ec);
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
