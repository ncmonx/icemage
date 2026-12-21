// Phase 47 T4: user identity resolution.
// Priority: ICMG_USER env > git user.email > "anonymous"
#pragma once
#include <optional>
#include <string>

namespace icmg::core {

// Resolves once per process; cached static.
// #328: user.email is read from the git config FILES (repo .git/config, then
// ~/.gitconfig, then XDG git/config) instead of spawning `git config` in every
// short-lived icmg process. The spawn is only a fallback when a file pulls in
// an [include]/[includeIf], or the repo uses a .git FILE / GIT_DIR.
const std::string& currentUser();

// Pure parser for one git config file's text: the last [user] email value
// (git: last one wins), or nullopt. *has_include is set when the text has an
// [include] or [includeIf ...] section we did not follow.
std::optional<std::string> gitConfigUserEmail(const std::string& text,
                                              bool* has_include = nullptr);

} // namespace icmg::core
