#pragma once
// Hook refresh that respects user edits (issue #281).
//
// `icmg update --apply` refreshes project hooks via `init --install-hooks
// --force`. init used to overwrite every hook file unconditionally, so local
// edits (e.g. an rg fallback added to .claude/grep-hook.js) were silently
// reset on every upgrade. Now init records the hash of every hook it writes in
// <.claude>/.icmg-hook-manifest.json and decides per file:
//   - content still matches the recorded hash -> pristine, upgrade it;
//   - content differs from the record          -> user edit, keep it and drop
//                                                 the new template beside it as
//                                                 <file>.icmg-new;
//   - no record yet (legacy) and content differs -> back up to
//                                                 .claude/.icmg-hook-backup/,
//                                                 then write the template;
//   - `init --overwrite-hooks`                   -> back up, then write.
//
// #309: the legacy branch above clobbered a repo's hardened hooks the first
// time a manifest was written (icmg 2.34.2). A file with no record whose
// content differs is now KEPT when `keep_unrecorded` is set -- the caller sets
// it when the file is git-tracked (git already versions it = curated) or when
// the user opted out with `--keep-hooks` / ICMG_KEEP_HOOKS=1.
#include <filesystem>
#include <map>
#include <set>
#include <string>

namespace icmg::cli {

inline constexpr const char* kHookManifestName   = ".icmg-hook-manifest.json";
inline constexpr const char* kHookNewSuffix      = ".icmg-new";
inline constexpr const char* kHookBackupDir      = ".icmg-hook-backup";
inline constexpr const char* kOverwriteHooksFlag = "--overwrite-hooks";
inline constexpr const char* kKeepHooksFlag      = "--keep-hooks";
inline constexpr const char* kKeepHooksEnv       = "ICMG_KEEP_HOOKS";

// #310: the global Read|Glob|Grep PreToolUse rule text, emitted once per
// session via `icmg hookio emit --once` (no `'`/`"`: it sits inside bash -c '...').
inline constexpr const char* kIcmgFirstRuleText =
    "ICMG-FIRST RULE: Before Read/Glob/Grep, use icmg first: icmg context <file>, "
    "icmg pack <task>, icmg graph symbol <Name>, icmg recall <query>, "
    "icmg graph search <query>. Direct tools only if icmg cannot cover it.";

enum class HookAction { Create, Unchanged, Upgrade, KeepUser, BackupAndWrite };

// FNV-1a 64-bit, lowercase hex (16 chars). Stable across platforms/builds.
std::string hookHash(const std::string& content);

// `recorded_hash` empty = no manifest record for this file.
HookAction decideHookAction(bool exists, const std::string& current,
                            const std::string& tmpl,
                            const std::string& recorded_hash, bool overwrite,
                            bool keep_unrecorded = false);

// CRLF -> LF (lone CR kept). hookHash + the Unchanged check use it.
std::string normalizeEol(const std::string& s);

// Parse `git ls-files` output (one '/'-separated path per line, CRLF-safe)
// into a set, for the git-tracked check above.
std::set<std::string> parseGitLsFiles(const std::string& out);

// Manifest keys are paths relative to the .claude dir, '/'-separated.
std::map<std::string, std::string> loadHookManifest(const std::filesystem::path& claude_dir);
bool saveHookManifest(const std::filesystem::path& claude_dir,
                      const std::map<std::string, std::string>& m);

}  // namespace icmg::cli
