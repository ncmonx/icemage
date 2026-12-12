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

#include <filesystem>
#include <fstream>
#include <string>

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

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
