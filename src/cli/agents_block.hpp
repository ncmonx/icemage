#pragma once
// AGENTS.md marked-block refresh that respects user edits (2026-12-14).
//
// `icmg init` (also run by `icmg update --apply`) owns two marker-delimited
// blocks in AGENTS.md. It used to replace each block unconditionally, so rows
// a user added inside the routing table were silently dropped, and -- because
// the template ends in "\n" while the replaced span stopped at the end marker
// -- every run left one more blank line after each block.
//
// Now a block follows the same rules as hook files (hook_preserve.hpp, #281 /
// #309), keyed in the same .claude/.icmg-hook-manifest.json as
// "AGENTS.md#<marker>":
//   - block equals the template (EOL-insensitive) -> unchanged, no write;
//   - block matches the recorded hash              -> pristine, upgrade;
//   - block differs from the record                -> user edit, keep it and
//                                                     write the would-be file
//                                                     as AGENTS.md.icmg-new;
//   - no record, file git-tracked or --keep-hooks  -> keep (as above);
//   - no record otherwise / --overwrite-hooks      -> back up, then replace.
// The replaced span includes the newline after the end marker, so a refresh
// never grows blank lines.
#include "hook_preserve.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace icmg::cli {

inline constexpr const char* kAgentsMdFile        = "AGENTS.md";
inline constexpr const char* kAgentsBackupSuffix  = ".icmg-bak";
inline constexpr const char* kRoutingBlockStart   = "<!-- icmg:start -->";
inline constexpr const char* kRoutingBlockEnd     = "<!-- icmg:end -->";
inline constexpr const char* kCommandsBlockStart  = "<!-- icmg:commands:start -->";
inline constexpr const char* kCommandsBlockEnd    = "<!-- icmg:commands:end -->";

struct MarkedBlock {
    std::string start;
    std::string end;
    const char* tmpl;  // full block incl. both markers, ends with "\n"
};

struct BlockRefresh {
    HookAction action = HookAction::Unchanged;
    std::string text;         // resulting file content
    bool malformed = false;   // end marker missing / before start: left alone
};

// Manifest key for a block, e.g. "AGENTS.md#<!-- icmg:start -->".
std::string agentsBlockKey(const std::string& marker_start);

// Pure: decide + apply one block refresh on `existing` file content.
BlockRefresh refreshMarkedBlock(const std::string& existing,
                                const std::string& marker_start,
                                const std::string& marker_end,
                                const std::string& tmpl,
                                const std::string& recorded_hash,
                                bool overwrite, bool keep_unrecorded);

struct AgentsSyncOptions {
    bool overwrite = false;        // --overwrite-hooks
    bool keep_unrecorded = false;  // --keep-hooks / ICMG_KEEP_HOOKS=1
    bool quiet = false;
};

// Refresh every block in <root>/AGENTS.md, keeping user edits. Records block
// hashes in <root>/.claude/<kHookManifestName> when that dir exists, and
// treats a git-tracked AGENTS.md as curated. Returns 1 if AGENTS.md was written.
int syncAgentsBlocks(const std::filesystem::path& root,
                     const std::vector<MarkedBlock>& blocks,
                     const AgentsSyncOptions& opt);

}  // namespace icmg::cli
