#pragma once
// #299: a git worktree that lives inside the project (e.g. <repo>/.wt/work)
// is the SAME repository, but every command that resolves its DB from the
// cwd (Config::projectDbPath(".") -- 225 call sites) used to create a fresh
// <worktree>/.icmg/data.db there: an empty brain, and open handles that kept
// `git worktree remove` from deleting the folder.
//
// linkedWorktreeMainRoot() maps a path inside a LINKED worktree to the main
// checkout's root, using only files git itself writes (no git process):
//   <worktree>/.git                 file: "gitdir: <common>/worktrees/<name>"
//   <common>/worktrees/<name>/commondir   relative path to <common> (".git")
// A submodule also has a `.git` file but no `commondir` -> not a worktree.
#include <filesystem>
#include <string>

namespace icmg::core {

// Main checkout root for a path inside a linked git worktree; "" otherwise
// (normal checkout, submodule, bare repo, not in git, or unreadable files).
std::string linkedWorktreeMainRoot(const std::filesystem::path& start);

// The project DB a linked worktree should share: <main>/.icmg/data.db when
// `start` is inside a linked worktree AND that DB already exists; else "".
std::string sharedWorktreeDbPath(const std::filesystem::path& start);

} // namespace icmg::core
