// safeExec / safeExecShell timeout + shell resolution tests.
#include "../test_main.hpp"
#include "../../src/core/exec_utils.hpp"
#include "../../src/core/exec_wait.hpp"
#include "../../src/core/user_identity.hpp"   // #328
#include "../../src/core/proc_tree.hpp"
#include "../../src/core/spawn_detached.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
// ---- #324: timeout_ms must actually bound the call -------------------------
// Before #324 the Windows path blocked in ReadFile until the pipe closed and the
// POSIX path blocked in waitpid(0), so a runaway child (maintain -> `icmg memory
// consolidate` spinning for hours) wedged the service tick forever.
namespace {
#ifdef _WIN32
const std::vector<std::string> kSleeper = {"ping", "-n", "8", "127.0.0.1"};  // ~7 s
// Shell-neutral: bash, pwsh and cmd all run Windows ping (~7 s, prints 1/s).
const char* kShellSleeper = "ping -n 8 127.0.0.1";
// Absolute cmd.exe (ComSpec): another test may leave PATH trimmed, and a bare
// "cmd" then falls back to bash, which rewrites "/c" into "C:/".
const std::vector<std::string> kEchoHi = {
    std::getenv("ComSpec") ? std::getenv("ComSpec") : "C:\\Windows\\System32\\cmd.exe",
    "/c", "echo hi"};
#else
const std::vector<std::string> kSleeper = {"sleep", "7"};
const char* kShellSleeper = "sleep 7; echo late";
const std::vector<std::string> kEchoHi = {"echo", "hi"};
#endif
}  // namespace

TEST("exec_timeout #324: safeExec kills a child that outlives timeout_ms") {
    auto r = icmg::core::safeExec(kSleeper, false, 500);
    ASSERT_TRUE(r.timed_out);
    ASSERT_EQ(r.exit_code, icmg::core::kExecTimeoutExit);
    ASSERT_TRUE(r.duration_ms < 3000);
}

TEST("exec_timeout #324: safeExecShell kills the whole shell tree on timeout") {
    // wall limit: the Windows sleeper prints every second, so idle never fires.
    auto r = icmg::core::safeExecShell(kShellSleeper, false, 0, 1500);
    ASSERT_TRUE(r.timed_out);
    ASSERT_EQ(r.exit_code, icmg::core::kExecTimeoutExit);
    ASSERT_TRUE(r.duration_ms < 5000);
    ASSERT_TRUE(r.out.find("late") == std::string::npos);
}

TEST("exec_timeout #324: wall_ms kills a child that keeps printing") {
    // ping / sleep never go silent long enough for a 0 (= off) idle limit.
    auto r = icmg::core::safeExec(kSleeper, false, 0, 1500);
    ASSERT_TRUE(r.timed_out);
    ASSERT_TRUE(r.duration_ms < 5000);
    ASSERT_TRUE(r.err.find("wall limit") != std::string::npos);
}

TEST("exec_wait #324: checkExpiry picks idle, wall, or none") {
    using namespace icmg::core::exec_wait;
    Limits both{100, 1000};
    ASSERT_TRUE(checkExpiry(50, 0, 0, both) == Expiry::None);
    ASSERT_TRUE(checkExpiry(150, 0, 0, both) == Expiry::Idle);
    ASSERT_TRUE(checkExpiry(150, 0, 100, both) == Expiry::None);   // fresh output
    ASSERT_TRUE(checkExpiry(1000, 0, 990, both) == Expiry::Wall);  // wall wins
    Limits none{0, 0};
    ASSERT_TRUE(checkExpiry(1000000, 0, 0, none) == Expiry::None);
    ASSERT_TRUE(timeoutNote(Expiry::None, both).empty());
    ASSERT_TRUE(timeoutNote(Expiry::Idle, both).find("100 ms") != std::string::npos);
}

TEST("exec_timeout #324: a fast child keeps its output and is not flagged") {
    auto r = icmg::core::safeExec(kEchoHi, false, 10000);
    if (r.out.find("hi") == std::string::npos)
        std::cerr << "    [diag] exit=" << r.exit_code << " ms=" << r.duration_ms
                  << " timed_out=" << r.timed_out << " out=[" << r.out << "] err=[" << r.err << "]\n";
    ASSERT_FALSE(r.timed_out);
    ASSERT_EQ(r.exit_code, 0);
    ASSERT_TRUE(r.out.find("hi") != std::string::npos);
}

// resolveWinShell — pure shell-path resolution (CreateProcess PATH-search fix)
TEST("resolveWinShell: first existing pwsh candidate wins") {
    std::vector<std::string> cands = {"a/pwsh.exe", "b/pwsh.exe"};
    auto onlyB = [](const std::string& p){ return p == "b/pwsh.exe"; };
    ASSERT_EQ(icmg::core::resolveWinShell(cands, "ps5.exe", onlyB), std::string("b/pwsh.exe"));
}

TEST("resolveWinShell: order respected (first match)") {
    std::vector<std::string> cands = {"a/pwsh.exe", "b/pwsh.exe"};
    auto all = [](const std::string&){ return true; };
    ASSERT_EQ(icmg::core::resolveWinShell(cands, "ps5.exe", all), std::string("a/pwsh.exe"));
}

TEST("resolveWinShell: none exist -> powershell5 fallback") {
    std::vector<std::string> cands = {"a/pwsh.exe", "b/pwsh.exe"};
    auto none = [](const std::string&){ return false; };
    ASSERT_EQ(icmg::core::resolveWinShell(cands, "C:/Win/System32/WindowsPowerShell/v1.0/powershell.exe", none),
              std::string("C:/Win/System32/WindowsPowerShell/v1.0/powershell.exe"));
}

TEST("resolveWinShell: empty candidates skipped") {
    std::vector<std::string> cands = {"", "ok/pwsh.exe"};
    auto exok = [](const std::string& p){ return p == "ok/pwsh.exe"; };
    ASSERT_EQ(icmg::core::resolveWinShell(cands, "ps5", exok), std::string("ok/pwsh.exe"));
}
// ---- #295: bare argv0 resolves via PATH order, not System32-first ----------
#ifdef _WIN32
#include <windows.h>
#include <filesystem>
#include <fstream>
namespace {
struct PathEnvGuard {
    std::wstring saved; bool had;
    PathEnvGuard() {
        DWORD n = GetEnvironmentVariableW(L"PATH", nullptr, 0);
        had = n != 0;
        saved.resize(n);
        if (n) saved.resize(GetEnvironmentVariableW(L"PATH", saved.data(), n));
    }
    ~PathEnvGuard() { SetEnvironmentVariableW(L"PATH", had ? saved.c_str() : nullptr); }
};
}  // namespace

TEST("resolveOnPath #295: PATH order beats System32 for a bare .exe name") {
    namespace fs = std::filesystem;
    fs::path dir = fs::temp_directory_path() / "icmg_t295_path";
    fs::create_directories(dir);
    { std::ofstream(dir / "cmd.exe") << "x"; }   // shadows System32\cmd.exe
    PathEnvGuard g;
    std::wstring p = dir.wstring() + L";" + g.saved;
    SetEnvironmentVariableW(L"PATH", p.c_str());
    std::string r = icmg::core::resolveOnPath("cmd.exe");
    ASSERT_TRUE(fs::equivalent(fs::path(r), dir / "cmd.exe"));
    std::string r2 = icmg::core::resolveOnPath("cmd");  // .exe appended
    ASSERT_TRUE(fs::equivalent(fs::path(r2), dir / "cmd.exe"));
    fs::remove_all(dir);
}

TEST("resolveOnPath #295: explicit path and unknown names pass through") {
    ASSERT_EQ(icmg::core::resolveOnPath("C:/x/y.exe"), std::string("C:/x/y.exe"));
    ASSERT_EQ(icmg::core::resolveOnPath("sub\\y.exe"), std::string("sub\\y.exe"));
    ASSERT_EQ(icmg::core::resolveOnPath("no_such_prog_295_zz"),
              std::string("no_such_prog_295_zz"));
}
#endif

// ---- #311 CI hang: a detached child must not pin its caller's stdout pipe ----
// `icmg init` ran `icmg rule-daemon start` through safeExecShell; the forked
// daemon kept the pipe's write end as its stdout, so the read loop never saw
// EOF and init hung (Linux/macOS only -- Windows spawns with bInheritHandles
// FALSE). Here a fork stands in for the caller: its stdout is our pipe, it
// spawnDetached()s a 3 s sleeper and exits. EOF must arrive long before 3 s.
#ifndef _WIN32
#include "../../src/core/spawn_detached.hpp"
#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

TEST("spawnDetached #311: detached child does not hold the caller's stdout pipe") {
    int p[2];
    ASSERT_TRUE(pipe(p) == 0);
    pid_t caller = fork();
    ASSERT_TRUE(caller >= 0);
    if (caller == 0) {
        dup2(p[1], STDOUT_FILENO);
        dup2(p[1], STDERR_FILENO);
        close(p[0]); close(p[1]);
        icmg::core::spawnDetached({"sleep", "3"});
        _exit(0);
    }
    close(p[1]);
    int st = 0; waitpid(caller, &st, 0);
    struct pollfd fd = {p[0], POLLIN, 0};
    bool eof = false;
    char buf[64];
    while (poll(&fd, 1, 1500) > 0) {
        if (read(p[0], buf, sizeof buf) <= 0) { eof = true; break; }
    }
    close(p[0]);
    ASSERT_TRUE(eof);
}
#endif

// ---- #328: git identity without a spawn; job kills only a suspended child --

TEST("user_identity #328: [user] email is read") {
    auto e = icmg::core::gitConfigUserEmail("[core]\n\tautocrlf = true\n[user]\n\tname = Kak\n\temail = kak@x.id\n");
    ASSERT_TRUE(e.has_value());
    ASSERT_EQ(*e, std::string("kak@x.id"));
}

TEST("user_identity #328: last email wins, case-insensitive keys, quotes + comments stripped") {
    auto e = icmg::core::gitConfigUserEmail("[User]\nEmail = a@x\n[core]\nemail = no@x\n[user]\n  email = \"b@x\" ; old was a@x\n");
    ASSERT_TRUE(e.has_value());
    ASSERT_EQ(*e, std::string("b@x"));
}

TEST("user_identity #328: email outside [user] or absent -> nullopt") {
    ASSERT_TRUE(!icmg::core::gitConfigUserEmail("[core]\nemail = no@x\n# [user]\n").has_value());
    ASSERT_TRUE(!icmg::core::gitConfigUserEmail("").has_value());
}

TEST("user_identity #328: header-line value is honoured") {
    auto e = icmg::core::gitConfigUserEmail("[user] email = inline@x\n");
    ASSERT_TRUE(e.has_value());
    ASSERT_EQ(*e, std::string("inline@x"));
}

TEST("user_identity #328: [user \"sub\"] email is a different key") {
    auto e = icmg::core::gitConfigUserEmail("[user]\nemail = real@x\n[user \"work\"]\nemail = sub@x\n");
    ASSERT_TRUE(e.has_value());
    ASSERT_EQ(*e, std::string("real@x"));
}

TEST("user_identity #328: [include] / [includeIf] are flagged for the git fallback") {
    bool inc = false;
    icmg::core::gitConfigUserEmail("[user]\nemail = a@x\n[include]\npath = ~/.work\n", &inc);
    ASSERT_TRUE(inc);
    inc = false;
    icmg::core::gitConfigUserEmail("[includeIf \"gitdir:~/w/\"]\npath = w\n", &inc);
    ASSERT_TRUE(inc);
    inc = true;
    icmg::core::gitConfigUserEmail("[user]\nemail = a@x\n", &inc);
    ASSERT_TRUE(!inc);
}

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
namespace {
// Start a long ping suspended inside `job` (and optionally resume it).
PROCESS_INFORMATION spawnInJob(HANDLE job, bool resume) {
    wchar_t cmd[] = L"ping -n 30 127.0.0.71";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, nullptr, &si, &pi))
        return pi;
    AssignProcessToJobObject(job, pi.hProcess);
    if (resume) ResumeThread(pi.hThread);
    return pi;
}
}  // namespace

// The orphan of #328: parent gone (job handle closed) while the child is
// still suspended -> the child must die, not linger suspended forever.
TEST("exec job #328: closing the job kills a still-suspended child") {
    HANDLE job = (HANDLE)icmg::core::exec_wait::createExecJob();
    ASSERT_TRUE(job != nullptr);
    auto pi = spawnInJob(job, /*resume=*/false);
    ASSERT_TRUE(pi.hProcess != nullptr);
    CloseHandle(job);
    DWORD w = WaitForSingleObject(pi.hProcess, 5000);
    if (w != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    ASSERT_EQ((long)w, (long)WAIT_OBJECT_0);
}

// Once running (releaseKillOnClose), closing the job must NOT take the
// child's background work down -- a normal finish leaves it alone.
TEST("exec job #328: after release, closing the job leaves a running child alive") {
    HANDLE job = (HANDLE)icmg::core::exec_wait::createExecJob();
    ASSERT_TRUE(job != nullptr);
    auto pi = spawnInJob(job, /*resume=*/true);
    ASSERT_TRUE(pi.hProcess != nullptr);
    ASSERT_TRUE(icmg::core::exec_wait::releaseKillOnClose(job));
    CloseHandle(job);
    DWORD w = WaitForSingleObject(pi.hProcess, 1500);
    TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    ASSERT_EQ((long)w, (long)WAIT_TIMEOUT);
}

// #330: the child is born inside the job -- already a member while still
// suspended, before anyone calls AssignProcessToJobObject.
TEST("exec job #330: suspended child is in the job right after creation") {
    HANDLE job = (HANDLE)icmg::core::exec_wait::createExecJob();
    ASSERT_TRUE(job != nullptr);
    wchar_t cmd[] = L"ping -n 30 127.0.0.72";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    icmg::core::exec_wait::SuspendedChild c;
    unsigned long err = 0;
    ASSERT_TRUE(icmg::core::exec_wait::createSuspendedInJob(
        nullptr, cmd, nullptr, CREATE_NO_WINDOW, job, &si, c, &err));
    BOOL member = FALSE;
    IsProcessInJob((HANDLE)c.process, job, &member);
    const bool atomic = c.atomic, in_job = c.in_job;
    CloseHandle(job);   // kill-on-close takes the suspended child down
    DWORD w = WaitForSingleObject((HANDLE)c.process, 5000);
    if (w != WAIT_OBJECT_0) TerminateProcess((HANDLE)c.process, 1);
    CloseHandle((HANDLE)c.thread); CloseHandle((HANDLE)c.process);
    ASSERT_TRUE(atomic);          // Windows 10+: JOB_LIST path taken
    ASSERT_TRUE(in_job);
    ASSERT_TRUE(member != FALSE);
    ASSERT_EQ((long)w, (long)WAIT_OBJECT_0);
}

// #330: a bad command fails cleanly (no fallback retry, error reported).
TEST("exec job #330: missing program reports the create error") {
    HANDLE job = (HANDLE)icmg::core::exec_wait::createExecJob();
    ASSERT_TRUE(job != nullptr);
    wchar_t cmd[] = L"icmg-no-such-program-330.exe";
    STARTUPINFOW si{}; si.cb = sizeof(si);
    icmg::core::exec_wait::SuspendedChild c;
    unsigned long err = 0;
    const bool ok = icmg::core::exec_wait::createSuspendedInJob(
        nullptr, cmd, nullptr, CREATE_NO_WINDOW, job, &si, c, &err);
    CloseHandle(job);
    ASSERT_TRUE(!ok);
    ASSERT_EQ((long)err, (long)ERROR_FILE_NOT_FOUND);
    ASSERT_TRUE(c.process == nullptr);
}
#endif

// ---- v2.35: a timeout must also kill native programs that escaped the job
// through MSYS bash, and must leave spawnDetached() daemons alone. ----------
using icmg::core::proc_tree::Pid;
using icmg::core::proc_tree::PidPair;
using icmg::core::proc_tree::selectDescendants;

TEST("proc_tree: selectDescendants walks all levels, ignores strangers and cycles") {
    const std::vector<PidPair> procs = {
        {10, 1}, {11, 10}, {12, 11}, {20, 2}, {1, 12}, {0, 0}};
    auto all = [](Pid, Pid) { return true; };
    const std::vector<Pid> want = {10, 11, 12};
    ASSERT_TRUE(selectDescendants(procs, {1}, all) == want);
    ASSERT_TRUE(selectDescendants(procs, {99}, all).empty());
}

TEST("proc_tree: a rejected process hides its whole subtree") {
    const std::vector<PidPair> procs = {{10, 1}, {11, 10}, {12, 1}};
    const std::vector<Pid> want = {12};
    ASSERT_TRUE(selectDescendants(procs, {1}, [](Pid p, Pid) { return p != 10; }) == want);
}

#ifdef _WIN32
#  include <tlhelp32.h>

namespace {
// Git for Windows bash; System32\bash.exe is WSL and would prove nothing here.
const char* kGitBash = "C:\\Program Files\\Git\\bin\\bash.exe";

std::vector<Pid> livePings() {
    std::vector<Pid> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (_wcsicmp(pe.szExeFile, L"ping.exe") == 0) out.push_back(pe.th32ProcessID);
    CloseHandle(snap);
    return out;
}

std::vector<Pid> newPings(const std::vector<Pid>& before) {
    std::vector<Pid> out;
    for (Pid p : livePings())
        if (std::find(before.begin(), before.end(), p) == before.end()) out.push_back(p);
    return out;
}

void killPids(const std::vector<Pid>& pids) {
    for (Pid p : pids)
        if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, p)) {
            TerminateProcess(h, 1);
            CloseHandle(h);
        }
}
}  // namespace

TEST("proc_tree: timeout kills a native program started through MSYS bash") {
    if (GetFileAttributesA(kGitBash) == INVALID_FILE_ATTRIBUTES) {
        std::cerr << "    [skip] no Git bash\n";
        return;
    }
    const auto before = livePings();
    auto r = icmg::core::safeExec({kGitBash, "-c", "ping -n 20 127.0.0.1; echo late"},
                                  false, 0, 3000);
    Sleep(300);
    const auto left = newPings(before);
    killPids(left);
    ASSERT_TRUE(r.timed_out);
    ASSERT_TRUE(r.out.find("127.0.0.1") != std::string::npos);  // ping did start
    ASSERT_EQ(left.size(), (size_t)0);
}

TEST("proc_tree: a spawnDetached daemon is marked and never collected") {
    const auto before = livePings();
    ASSERT_TRUE(icmg::core::spawnDetached({"ping", "-n", "20", "127.0.0.1"}));
    const auto mine = newPings(before);
    bool marked = mine.size() == 1 && icmg::core::proc_tree::isDetached(mine[0]);
    icmg::core::proc_tree::Descendants d(GetCurrentProcessId());
    const bool collected = !mine.empty() &&
        std::find(d.pids().begin(), d.pids().end(), mine[0]) != d.pids().end();
    killPids(mine);
    ASSERT_EQ(mine.size(), (size_t)1);
    ASSERT_TRUE(marked);
    ASSERT_FALSE(collected);
}
#endif
