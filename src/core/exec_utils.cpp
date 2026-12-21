#include "exec_utils.hpp"
#include "msys_quote.hpp"
#include "win_utf8.hpp"
#include "exec_wait.hpp"
#include <stdexcept>
#include <chrono>
#include <array>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <fstream>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#else
#  include <unistd.h>
#  include <sys/wait.h>
#  include <spawn.h>
#  include <poll.h>
extern char** environ;
#endif

namespace icmg::core {

namespace {
    thread_local ExecChunkFn t_chunk_sink;

    // Append a stdout chunk to `out` and forward it to the live sink, if any.
    void takeChunk(std::string& out, const char* data, size_t n) {
        out.append(data, n);
        if (t_chunk_sink) t_chunk_sink(data, n);
    }

}

ExecChunkScope::ExecChunkScope(ExecChunkFn fn) : prev_(std::move(t_chunk_sink)) {
    t_chunk_sink = std::move(fn);
}
ExecChunkScope::~ExecChunkScope() { t_chunk_sink = std::move(prev_); }

#ifdef _WIN32

std::string resolveOnPath(const std::string& program) {
    if (program.empty() || program.find_first_of("/\\") != std::string::npos)
        return program;
    DWORD need = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (need == 0) return program;
    std::wstring path(need, L'\0');
    path.resize(GetEnvironmentVariableW(L"PATH", path.data(), need));
    const std::wstring wname = utf8ToWide(program);
    wchar_t found[MAX_PATH * 4];
    DWORD n = SearchPathW(path.c_str(), wname.c_str(), L".exe",
                          (DWORD)(sizeof(found) / sizeof(found[0])), found, nullptr);
    if (n == 0 || n >= sizeof(found) / sizeof(found[0])) return program;
    return wideToUtf8(std::wstring(found, n));
}

static ExecResult safeExecWin(const std::vector<std::string>& argv,
                               bool merge_stderr, int timeout_ms, int wall_ms) {
    ExecResult result;
    if (argv.empty()) { result.exit_code = -1; return result; }

    // MSYS-aware routing: when running under MSYS2/Git Bash and argv[0] is a
    // bare command name (no path, no .exe/.com), route through bash -lc so:
    //   - `find`/`sort`/`link`/`tee` resolve to MSYS bins, not Windows shadows
    //     (Windows find.exe is a text search tool, NOT GNU find).
    //   - `pnpm`/`npx`/`yarn` (.cmd shims) launch correctly via shell.
    //   - npm prefix and ~/.bashrc PATH augmentations apply.
    // Skip when argv[0] contains '/' or '\\' (explicit path) or has executable
    // extension (user already resolved binary).
    if (std::getenv("MSYSTEM") != nullptr || std::getenv("BASH") != nullptr) {
        const std::string& a0 = argv[0];
        bool has_path = a0.find('/') != std::string::npos || a0.find('\\') != std::string::npos;
        auto ends_with_ci = [](const std::string& s, const char* ext) {
            size_t n = std::strlen(ext);
            if (s.size() < n) return false;
            for (size_t i = 0; i < n; ++i)
                if (std::tolower((unsigned char)s[s.size()-n+i]) != ext[i]) return false;
            return true;
        };
        bool has_ext = ends_with_ci(a0, ".exe") || ends_with_ci(a0, ".com");
        if (!has_path && !has_ext) {
            // Reconstruct shell-quoted command line.
            std::string sh_cmd;
            for (size_t i = 0; i < argv.size(); ++i) {
                if (i) sh_cmd += ' ';
                const std::string& a = argv[i];
                bool need_quote = a.empty() || a.find_first_of(" \t\"'$`\\|&;<>()*?#~!") != std::string::npos;
                if (!need_quote) { sh_cmd += a; continue; }
                sh_cmd += '\'';
                for (char c : a) {
                    if (c == '\'') sh_cmd += "'\\''";
                    else sh_cmd += c;
                }
                sh_cmd += '\'';
            }
            return safeExecShell(sh_cmd, merge_stderr, timeout_ms, wall_ms);
        }
    }

    // Build the child command line with child-flavor-aware quoting
    // (wflog #16755): native children get MSVCRT/CommandLineToArgvW rules;
    // MSYS/Cygwin children (Git Bash usr/bin tools) get MSYS rules, because
    // they re-split `\\` -> `\` / `\"` -> `"` inside quotes and would lose
    // one backslash of every MSVCRT-quoted pair. See core/msys_quote.hpp.
    // #295: bare names resolve via PATH (shell order), not System32-first.
    std::vector<std::string> resolved = argv;
    resolved[0] = resolveOnPath(argv[0]);
    std::string cmd = buildChildCmdline(resolved);

    // #285: wide spawn -- cmd is UTF-8, CreateProcessA would re-encode it
    // through the ANSI code page and mangle anything outside it.
    std::wstring cmdBuf = utf8ToWide(cmd);
    // #324: drain + bounded wait + tree kill live in exec_wait::runWin.
    DWORD create_err = 0;
    bool ok = exec_wait::runWin(nullptr, cmdBuf.data(), nullptr, 0, merge_stderr,
                                {timeout_ms, wall_ms},
                                [&](const char* d, size_t n) { takeChunk(result.out, d, n); },
                                result, &create_err);

    if (!ok) {
        DWORD err = create_err;
        // ERROR_FILE_NOT_FOUND (2) for bare commands → likely MSYS builtin
        // (`find`, `grep`, `awk`) or .cmd/.bat shim (`pnpm.cmd`, `npx.cmd`,
        // `yarn.cmd`) which CreateProcess cannot launch directly. Retry via
        // bash -lc when running under MSYS2/Git Bash so login profile loads
        // /usr/bin + ~/.bashrc PATH augmentations (npm prefix etc.).
        // Retry on ANY Windows (not just MSYS): safeExecShell picks bash under
        // MSYS, else full-path PowerShell -- so builtins/cmdlets (echo, dir,
        // Get-ChildItem) and .cmd/.bat shims resolve where CreateProcess can't.
        if (err == ERROR_FILE_NOT_FOUND) {
            // Reconstruct shell-quoted command line.
            std::string sh_cmd;
            for (size_t i = 0; i < argv.size(); ++i) {
                if (i) sh_cmd += ' ';
                const std::string& a = argv[i];
                bool need_quote = a.empty() || a.find_first_of(" \t\"'$`\\|&;<>()*?#~!") != std::string::npos;
                if (!need_quote) { sh_cmd += a; continue; }
                sh_cmd += '\'';
                for (char c : a) {
                    if (c == '\'') sh_cmd += "'\\''";  // close, escape, reopen
                    else sh_cmd += c;
                }
                sh_cmd += '\'';
            }
            return safeExecShell(sh_cmd, merge_stderr, timeout_ms, wall_ms);
        }
        result.exit_code = -1;
        result.err = "CreateProcess failed: " + std::to_string(err);
        return result;
    }

    return result;
}

ExecResult safeExec(const std::vector<std::string>& argv,
                    bool merge_stderr, int timeout_ms, int wall_ms) {
    return safeExecWin(argv, merge_stderr, timeout_ms, wall_ms);
}

#else // Unix

std::string resolveOnPath(const std::string& program) { return program; }

ExecResult safeExec(const std::vector<std::string>& argv,
                    bool merge_stderr, int timeout_ms, int wall_ms) {
    ExecResult result;
    if (argv.empty()) return result;

    int out_pipe[2], err_pipe[2];
    if (pipe(out_pipe) != 0) { result.exit_code = -1; return result; }
    if (!merge_stderr) {
        if (pipe(err_pipe) != 0) { result.exit_code = -1; return result; }
    }

    pid_t pid;

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, out_pipe[1], STDOUT_FILENO);
    if (merge_stderr) {
        posix_spawn_file_actions_adddup2(&fa, out_pipe[1], STDERR_FILENO);
    } else {
        posix_spawn_file_actions_adddup2(&fa, err_pipe[1], STDERR_FILENO);
    }
    posix_spawn_file_actions_addclose(&fa, out_pipe[0]);
    posix_spawn_file_actions_addclose(&fa, out_pipe[1]);
    if (!merge_stderr) {
        posix_spawn_file_actions_addclose(&fa, err_pipe[0]);
        posix_spawn_file_actions_addclose(&fa, err_pipe[1]);
    }

    // Build argv array for posix_spawn
    std::vector<char*> cargv;
    cargv.reserve(argv.size() + 1);
    for (auto& s : argv) cargv.push_back(const_cast<char*>(s.c_str()));
    cargv.push_back(nullptr);

    int ret = posix_spawnp(&pid, cargv[0], &fa, nullptr, cargv.data(), environ);
    posix_spawn_file_actions_destroy(&fa);

    close(out_pipe[1]);
    if (!merge_stderr) close(err_pipe[1]);

    if (ret != 0) {
        close(out_pipe[0]);
        if (!merge_stderr) close(err_pipe[0]);
        result.exit_code = -1;
        return result;
    }

    // #324: drain + bounded wait + kill-on-expiry live in exec_wait.
    exec_wait::drainAndReap((int)pid, out_pipe[0], merge_stderr ? -1 : err_pipe[0],
                            {timeout_ms, wall_ms},
                            [&](const char* d, size_t n) { takeChunk(result.out, d, n); },
                            result);
    return result;
}

#endif // _WIN32

// ---------------------------------------------------------------------------
// safeExecShell — pass-through to shell, bypassing argv-quoting machinery.
// Needed for `icmg parallel --task "<cmd>"` etc. where the command string is
// a full shell line (paths-with-spaces, pipes, &&) that must NOT be re-tokenized.
// ---------------------------------------------------------------------------
ExecResult safeExecShell(const std::string& cmd_line, bool merge_stderr, int timeout_ms,
                         int wall_ms) {
#ifdef _WIN32
    ExecResult result;
    if (cmd_line.empty()) { result.exit_code = -1; return result; }

    // Pattern: command starts with a quoted absolute path → bypass cmd.exe.
    // cmd.exe's pathname resolver mishandles paths containing dot-prefixed
    // folders like `C:\Users\X\.local\bin\app.exe` even with /s /c quoting,
    // emitting "is not recognized as ... command".
    // Workaround: when first token is a quoted absolute path, call
    // CreateProcessW with lpApplicationName set explicitly — Windows uses
    // the path as-is without parsing. Shell features (pipes, &&, redirects)
    // are NOT supported in this fast path; we detect them and fall through.
    bool use_direct = false;
    std::string app_name;
    std::string cmd_for_direct;
    if (cmd_line.size() > 4 && cmd_line[0] == '"') {
        size_t end_quote = cmd_line.find('"', 1);
        if (end_quote != std::string::npos && end_quote > 3) {
            std::string candidate = cmd_line.substr(1, end_quote - 1);
            // Absolute path? "X:\..." or "X:/..."
            bool absolute = candidate.size() >= 3 && candidate[1] == ':' &&
                            (candidate[2] == '\\' || candidate[2] == '/');
            // No shell metacharacters in the rest of the line
            std::string tail = cmd_line.substr(end_quote + 1);
            bool has_shell = tail.find('|') != std::string::npos ||
                             tail.find('>') != std::string::npos ||
                             tail.find('<') != std::string::npos ||
                             tail.find('&') != std::string::npos ||
                             tail.find(';') != std::string::npos;
            if (absolute && !has_shell) {
                use_direct = true;
                app_name = candidate;
                cmd_for_direct = cmd_line;  // keep quotes — CreateProcessW expects it
            }
        }
    }

    // cmd.exe /s /c "<command>" preserves all internal quotes verbatim
    // (the /s flag strips ONLY the first and last char if both are ").
    //
    // Prefer bash on MSYS — when running under MSYS2/MinGW (or Git Bash),
    // PATH-resolution and shell builtins (cat, head, grep, awk) match the
    // calling shell. cmd.exe loses this when env paths are MSYS-formatted
    // (`/c/...`) instead of `C:\...` — yields "CreateProcess failed: 2"
    // even when binary IS on PATH from bash perspective.
    std::string full_cmd;
    std::wstring child_env;  // per-spawn wide env block (wflog #16755); empty = inherit
    if (use_direct) {
        full_cmd = cmd_for_direct;  // direct exec, no shell wrap
    } else {
        bool prefer_bash = std::getenv("MSYSTEM") != nullptr
                        || std::getenv("BASH") != nullptr;
        // v2.11.1: also probe bash even without MSYS env (e.g. Git Bash on
        // Windows without MSYSTEM set, or Claude Code running from native VS
        // terminal). This fixes `icmg run grep -n "pat\|pat2"` where `\|` is
        // valid GNU grep alternation but PowerShell misparses it as a pipe.
        // Prefer bash whenever it is physically present -- it handles POSIX
        // regex metacharacters correctly and avoids PS parse quirks.
        if (!prefer_bash) prefer_bash = true;  // always probe; bash_path check below guards
        std::string bash_path;
        if (prefer_bash) {
            // Resolve bash.exe by checking common locations; PATH lookup
            // through cmd.exe wouldn't help us at this point.
            const char* candidates[] = {
                "C:/msys64/usr/bin/bash.exe",
                "C:/msys64/mingw64/bin/bash.exe",
                "C:/Program Files/Git/bin/bash.exe",
                "C:/Program Files/Git/usr/bin/bash.exe",
                nullptr
            };
            for (int i = 0; candidates[i]; ++i) {
                std::ifstream f(candidates[i]);
                if (f.good()) { bash_path = candidates[i]; break; }
            }
            if (bash_path.empty()) prefer_bash = false;
        }
        if (prefer_bash) {
            // bash -c with PATH prepended — keep parent's PATH (so Windows-
            // installed tools like git/node/etc. stay reachable) but prepend
            // MSYS bin dirs so `find`/`grep`/`awk`/`sort` resolve to GNU
            // versions, not Windows shadows.
            // Avoid -l (login): would source /etc/profile and OVERRIDE PATH
            // to MSYS-only, breaking tools the user added via Windows install.
            // wflog #16755: do NOT embed cmd_line into the raw CreateProcess
            // string with escaping -- bash.exe re-splits its cmdline with
            // MSYS rules that do NOT halve `\\` runs, so the old
            // escape-quote-and-backslash pass DOUBLED every backslash the
            // caller sent (`C:\dir\f` arrived as `C:\\dir\\f`). Instead pass
            // the command RAW through the child's environment (byte-exact,
            // no quoting layer at all) and let bash eval it. The -c payload
            // is then a CONSTANT containing no backslashes, so it parses the
            // same under every candidate cmdline rule.
            // THREAD-SAFETY: build a per-spawn environment BLOCK for
            // lpEnvironment instead of SetEnvironmentVariableA -- the global
            // env is process-wide and `icmg parallel` calls this from many
            // threads at once (race: tasks swapped each other's commands).
            child_env = wideEnvBlockWith("ICMG_BASH_CMD", cmd_line);  // #285: wide, UTF-8 safe
            // Inject PATH prefix inside bash invocation. Using double-quoted
            // expansion so $PATH expands inside child bash to its inherited
            // value. No profile load → low latency.
            full_cmd = "\"" + bash_path + "\" -c \""
                       "export PATH=\\\"/usr/bin:/mingw64/bin:$PATH\\\"; "
                       "eval \\\"$ICMG_BASH_CMD\\\"\"";
        } else {
            // Prefer pwsh (PS7+) or powershell (PS5) over cmd.exe on non-MSYS Windows.
            // Enables Select-String, Get-ChildItem, etc. without MSYS install.
            // Checked once per process: pwsh.exe first, fall back to powershell.exe.
            static std::string s_shell;
            if (s_shell.empty()) {
                auto envOr = [](const char* k, const char* def) {
                    const char* v = std::getenv(k); std::string s = v ? v : def;
                    for (char& ch : s) if (ch == '\\') ch = '/';
                    return s;
                };
                std::string pf = envOr("ProgramFiles", "C:/Program Files");
                std::string sr = envOr("SystemRoot",   "C:/Windows");
                std::vector<std::string> cands = {
                    pf + "/PowerShell/7/pwsh.exe",
                    pf + "/PowerShell/7.5/pwsh.exe",
                    pf + "/PowerShell/7.4/pwsh.exe",
                };
                std::string ps5 = sr + "/System32/WindowsPowerShell/v1.0/powershell.exe";
                s_shell = resolveWinShell(cands, ps5,
                    [](const std::string& p){ std::ifstream f(p); return f.good(); });
            }
            // Escape inner double-quotes for the -Command "<...>" wrapper.
            std::string esc;
            esc.reserve(cmd_line.size() + 16);
            for (char ch : cmd_line) {
                if (ch == '"') esc += "\\\"";
                else esc += ch;
            }
            // Quote the FULL shell path so CreateProcessW uses it verbatim (no
            // PATH search) -- fixes "CreateProcess failed: 2" on non-MSYS Windows
            // (PS5 lives in a System32 subdir, Store pwsh is an app alias).
            full_cmd = "\"" + s_shell + "\" -NoProfile -NonInteractive -Command \"" + esc + "\"";        }
    }

    std::wstring cmdBuf = utf8ToWide(full_cmd);  // #285: wide spawn

    // When use_direct: pass app_name as lpApplicationName so Windows skips
    // its path-parsing heuristics (which choke on .dotfolder segments).
    const std::wstring wapp = use_direct ? utf8ToWide(app_name) : std::wstring();
    LPCWSTR lp_app = use_direct ? wapp.c_str() : nullptr;
    // Per-spawn env block (bash branch sets ICMG_BASH_CMD); nullptr = inherit.
    LPVOID lp_env = child_env.empty() ? nullptr : (LPVOID)child_env.data();
    // #324: bounded drain; a timeout kills the whole shell tree (job object).
    DWORD create_err = 0;
    bool ok = exec_wait::runWin(lp_app, cmdBuf.data(), lp_env, CREATE_UNICODE_ENVIRONMENT,
                                merge_stderr, {timeout_ms, wall_ms},
                                [&](const char* d, size_t n) { takeChunk(result.out, d, n); },
                                result, &create_err);
    if (!ok) {
        result.exit_code = -1;
        result.err = "CreateProcess failed: " + std::to_string(create_err);
    }
    return result;
#else
    // POSIX: argv-style is already correct (sh -c receives the whole string
    // as a single argument). Reuse safeExec.
    return safeExec({"/bin/sh", "-c", cmd_line}, merge_stderr, timeout_ms, wall_ms);
#endif
}

} // namespace icmg::core

