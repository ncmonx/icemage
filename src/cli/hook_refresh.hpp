#pragma once
// Hook refresh that `icmg update --apply` runs in every registered project.
// It used to build a cmd.exe line (`set X=1 && cd /d "<path>" && ...`) and hand
// it to safeExecShell, which prefers bash when one is around: `cd /d` failed
// there, every other project was reported as "skipped", and the reason was
// dropped. Now: argv, explicit directory and env, no shell, error kept.
#include "../core/exec_utils.hpp"

#include <string>
#include <utility>
#include <vector>

namespace icmg::cli {

// `init` writes to a pipe, so its output arrives in one block at the end: the
// silence limit is in practice a limit on the whole run. A slow disk or a virus
// scan of the freshly swapped exe went past the former 15 s.
inline constexpr int kHookRefreshTimeoutMs = 60000;

enum class HookRefreshScope {
    CurrentProject,  // full refresh, including the per-user service trigger
    OtherProject,    // project files only
};

// Places where a registered "project" is a leftover, not something to refresh.
struct SkipRoots {
    std::vector<std::string> temp;    // temp folders of this user
    std::vector<std::string> system;  // folders owned by the OS
};

// The roots of this machine.
SkipRoots machineSkipRoots();

// Why the fan-out leaves `path` alone: "temporary folder", "system folder", or
// "" to refresh it. A top-level Temp / tmp folder (C:/Temp, D:/tmp, /tmp) counts
// as temporary; a deeper folder that merely has that name does not.
std::string refreshSkipReason(const std::string& path, const SkipRoots& roots);

using EnvList = std::vector<std::pair<std::string, std::string>>;

std::vector<std::string> hookRefreshArgv(const std::string& exe, HookRefreshScope scope);

// Run argv (no shell) with `dir` as working directory and `env` added. Both are
// restored afterwards. An unusable dir gives exit_code -1 and the reason in err.
core::ExecResult runInDir(const std::vector<std::string>& argv, const std::string& dir,
                          const EnvList& env, int timeout_ms);

// One line on why a command failed: last non-empty stderr line, else stdout.
std::string execFailureReason(const core::ExecResult& r);

// `skip_service`: leave the per-user service trigger alone (already refreshed).
core::ExecResult refreshProjectHooks(const std::string& exe, const std::string& dir,
                                     HookRefreshScope scope, bool skip_service);

}  // namespace icmg::cli
