#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <cstddef>
#include <functional>

namespace icmg::core {

// exit_code of a child killed because a limit fired (GNU timeout's 124).
inline constexpr int kExecTimeoutExit = 124;

struct ExecResult {
    std::string out;
    std::string err;
    int         exit_code   = -1;
    int64_t     duration_ms = 0;
    bool        timed_out   = false;  // #324: a limit fired and the child was killed
};

// Resolve a bare program name (no `/` or `\\`) the way the user's shell does:
// walk %PATH% in order (`.exe` appended when there is no extension). Plain
// CreateProcess(NULL, ...) searches System32 BEFORE PATH, so `bash.exe`
// became the WSL shim instead of the Git Bash pwsh/cmd would run (#295:
// different shell, $HOME=/root, and MSYS quoting sent to a native child).
// Returns the input unchanged when it has a path or is not on PATH.
// Non-Windows: identity (execvp already walks PATH).
std::string resolveOnPath(const std::string& program);

// Live output sink (#295: `icmg run --stream` reuses the exact exec path of
// the buffered run instead of its own popen/cmd.exe quoting). While an
// ExecChunkScope is alive, every stdout chunk read by safeExec/safeExecShell
// ON THIS THREAD is also forwarded to fn (the result still collects it).
// Thread-local, so `icmg parallel` workers never see each other's sink;
// nests (restores the previous sink on destruction).
using ExecChunkFn = std::function<void(const char* data, size_t n)>;

class ExecChunkScope {
public:
    explicit ExecChunkScope(ExecChunkFn fn);
    ~ExecChunkScope();
    ExecChunkScope(const ExecChunkScope&) = delete;
    ExecChunkScope& operator=(const ExecChunkScope&) = delete;
private:
    ExecChunkFn prev_;
};

// Safe command execution — argv array, NO shell intermediary.
// On Windows: uses CreateProcess. On Unix: uses posix_spawn/fork+execvp.
// Never passes argv through system() or popen(string).
//
// Limits (#324, enforced on every platform; see core/exec_wait.hpp):
//   timeout_ms  max SILENCE -- no stdout/stderr byte for this long kills the
//               child (Windows: its whole tree). <= 0 = no limit.
//   wall_ms     max total runtime, output or not. <= 0 (default) = no limit.
// Limits stop counting once the direct child exits; a background grandchild
// still holding the pipe is left alone. On a kill: timed_out = true,
// exit_code = kExecTimeoutExit, and err ends with a one-line note.
ExecResult safeExec(const std::vector<std::string>& argv,
                    bool merge_stderr = false,
                    int timeout_ms    = 30000,
                    int wall_ms       = 0);

// Shell command execution — pass-through via /bin/sh -c (Unix) or cmd.exe /s /c (Win).
// Use ONLY when running a user-supplied command string with shell features
// (pipes, redirects, &&, ||, glob expansion, paths with spaces). Bypasses
// argv-quoting that conflicts with cmd.exe's own parser.
//
// Security: cmd_line is run through the shell — caller is responsible for
// trusting / sanitizing the input. Never pass external user input here.
// Same timeout_ms / wall_ms contract as safeExec.
ExecResult safeExecShell(const std::string& cmd_line,
                         bool merge_stderr = false,
                         int timeout_ms    = 30000,
                         int wall_ms       = 0);

// M10: curl binary name. On Windows under PowerShell, bare  is an alias
// M10: curl binary name. On Windows under PowerShell, bare `curl` is an alias
// for Invoke-WebRequest (not curl.exe) -> wrong output. Use `curl.exe` to bypass.
inline const char* curlBin() {
#ifdef _WIN32
    return "curl.exe";
#else
    return "curl";
#endif
}

// Resolve the non-MSYS Windows shell to a FULL absolute path. CreateProcessA's
// PATH search (NULL lpApplicationName) is unreliable here: it misses
// powershell.exe under System32\WindowsPowerShell\v1.0 and the Store/WindowsApps
// pwsh app-execution alias, yielding "CreateProcess failed: 2" for users without
// git-bash. Pure + templated on the existence predicate so it is unit-testable.
// Returns the first existing pwsh candidate, else the PowerShell 5 full path.
template <typename ExistsFn>
inline std::string resolveWinShell(const std::vector<std::string>& candPwsh,
                                   const std::string& powershell5Full,
                                   ExistsFn exists) {
    for (const auto& c : candPwsh) if (!c.empty() && exists(c)) return c;
    return powershell5Full;
}
// Append a bash-safe stderr suppression to a shell command destined for
// safeExecShell(). 2026-07-16: safeExecShell() PREFERS bash (Git Bash / MSYS2)
// whenever bash.exe is found, even on Windows -- so a Windows-style `2>nul`
// redirect does NOT hit the null device there; bash treats `nul` as an
// ordinary relative filename and creates a stray `nul` FILE in the current
// working directory (the 2026-07-16 stray-nul bug). `/dev/null` is understood
// by bash on every platform (Git Bash/MSYS provide it on Windows), so it is
// the correct sink for any command routed through safeExecShell. Use this
// helper instead of hand-writing `2>nul` / `>nul` in a safeExecShell string.
inline std::string suppressStderr(const std::string& cmd) {
    return cmd + " 2>/dev/null";
}

} // namespace icmg::core
