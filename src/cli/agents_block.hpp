#pragma once
// AGENTS.md marked-block refresh that respects user edits (2026-12-14).
//
// `icmg init` (also run by `icmg update --apply`) and `icmg emit-agents-md`
// own marker-delimited blocks in AGENTS.md. They used to replace a block
// unconditionally, so rows a user added inside the routing table were silently
// dropped, and -- because the template ends in "\n" while the replaced span
// stopped at the end marker -- every init run left one more blank line.
//
// Now a block goes through decideHookAction() from hook_preserve.hpp (#281 /
// #309), with its hash in the same .claude/.icmg-hook-manifest.json (next to
// the file) under the key "<file name>#<start marker>":
//   - block equals the template (EOL-insensitive) -> unchanged, no write;
//   - block matches the recorded hash              -> pristine, upgrade;
//   - block differs from the record                -> user edit, keep it and
//                                                     write the would-be file
//                                                     as <file>.icmg-new;
//   - no record, file git-tracked or --keep-hooks  -> keep (as above);
//   - no record otherwise / --overwrite-hooks      -> back up, then replace.
// The replaced span includes the newline after the end marker, so a refresh
// never grows blank lines.
#include "hook_preserve.hpp"

#include <filesystem>
#include <map>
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
    std::string tmpl;  // full block incl. both markers, ends with "\n"
};

struct BlockRefresh {
    HookAction action = HookAction::Unchanged;
    std::string text;         // resulting file content
    bool malformed = false;   // end marker missing / before start: left alone
};

// Manifest key for a block, e.g. "AGENTS.md#<!-- icmg:start -->".
std::string agentsBlockKey(const std::string& marker_start,
                           const std::string& file_name = kAgentsMdFile);

// Text between `start` and the following `end` marker ("" when absent).
std::string markedBlockBody(const std::string& text, const std::string& start,
                            const std::string& end);

// Pure: decide + apply one block refresh on `existing` file content.
BlockRefresh refreshMarkedBlock(const std::string& existing,
                                const std::string& marker_start,
                                const std::string& marker_end,
                                const std::string& tmpl,
                                const std::string& recorded_hash,
                                bool overwrite, bool keep_unrecorded);

// Pure: every block of one file, decided against the manifest.
struct AgentsPlan {
    std::string original;
    std::string text;       // what to write (user-edited blocks kept)
    std::string candidate;  // every block refreshed: content for <file>.icmg-new
    bool kept = false;      // >= 1 block kept as a user edit
    bool backup = false;    // >= 1 differing block replaced -> back up first
    std::vector<std::string> kept_blocks;       // start markers kept
    std::vector<std::string> malformed_blocks;  // start markers left alone
    std::map<std::string, std::string> manifest;  // with updated block hashes
};
AgentsPlan planAgentsBlocks(const std::string& original, const std::string& file_name,
                            const std::vector<MarkedBlock>& blocks,
                            std::map<std::string, std::string> manifest,
                            bool overwrite, bool keep_unrecorded);

struct AgentsSyncOptions {
    bool overwrite = false;        // --overwrite-hooks
    bool keep_unrecorded = false;  // --keep-hooks / ICMG_KEEP_HOOKS=1
    bool quiet = false;
};

// Read `file`, its manifest (<dir>/.claude) and git status, then plan.
AgentsPlan planAgentsFile(const std::filesystem::path& file,
                          const std::vector<MarkedBlock>& blocks,
                          const AgentsSyncOptions& opt);

// Plan + write: backup, file, <file>.icmg-new, manifest (when .claude exists).
// Returns 1 if the file was written.
int syncAgentsFile(const std::filesystem::path& file,
                   const std::vector<MarkedBlock>& blocks,
                   const AgentsSyncOptions& opt);

// syncAgentsFile(<root>/AGENTS.md, ...).
int syncAgentsBlocks(const std::filesystem::path& root,
                     const std::vector<MarkedBlock>& blocks,
                     const AgentsSyncOptions& opt);

}  // namespace icmg::cli
