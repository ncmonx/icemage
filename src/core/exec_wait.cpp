// #324: bounded child wait shared by safeExec / safeExecShell. See exec_wait.hpp.
#include "exec_wait.hpp"
#include "proc_tree.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <thread>
#include <vector>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#else
#  include <poll.h>
#  include <signal.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

namespace icmg::core::exec_wait {

namespace {
int64_t nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void markTimedOut(ExecResult& r, Expiry e, Limits lim) {
    r.timed_out = true;
    r.exit_code = kExecTimeoutExit;
    if (!r.err.empty() && r.err.back() != '\n') r.err += '\n';
    r.err += timeoutNote(e, lim);
}
}  // namespace

Expiry checkExpiry(int64_t now, int64_t start, int64_t last_activity, Limits lim) {
    if (lim.wall_ms > 0 && now - start >= lim.wall_ms) return Expiry::Wall;
    if (lim.idle_ms > 0 && now - last_activity >= lim.idle_ms) return Expiry::Idle;
    return Expiry::None;
}

std::string timeoutNote(Expiry e, Limits lim) {
    if (e == Expiry::Wall)
        return "[icmg] killed: still running after " + std::to_string(lim.wall_ms) +
               " ms (wall limit)\n";
    if (e == Expiry::Idle)
        return "[icmg] killed: no output for " + std::to_string(lim.idle_ms) +
               " ms (timeout)\n";
    return {};
}

#ifdef _WIN32

namespace {
bool setJobLimits(HANDLE job, DWORD flags) {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
    li.BasicLimitInformation.LimitFlags = flags;
    return SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                   &li, sizeof(li)) != 0;
}
}  // namespace

// #328: a parent that dies between CreateProcess(SUSPENDED) and ResumeThread
// (hook worker torn down at exit, host kill) used to leave the child
// suspended forever -- hundreds of `git config user.email` seen on one box.
void* createExecJob() {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) setJobLimits(job, JOB_OBJECT_LIMIT_BREAKAWAY_OK | JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE);
    return job;
}

bool releaseKillOnClose(void* job) {
    return job && setJobLimits((HANDLE)job, JOB_OBJECT_LIMIT_BREAKAWAY_OK);
}

namespace {
// PROC_THREAD_ATTRIBUTE_JOB_LIST = ProcThreadAttributeValue(13, input).
// winbase.h only defines it for _WIN32_WINNT >= 0x0A00; the build targets
// 0x0601, so spell it out. Runtime support is Windows 10 / Server 2016+.
constexpr DWORD_PTR kAttrJobList = 0x0002000D;

// Attempt the atomic path: the child is created already inside `job`.
// Returns false (GetLastError set) when the attribute list cannot be built
// or CreateProcessW fails.
bool createWithJobList(const wchar_t* app, wchar_t* cmd, void* env, DWORD flags,
                       HANDLE job, const STARTUPINFOW& base, PROCESS_INFORMATION& pi) {
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    if (size == 0) return false;
    std::vector<unsigned char> buf(size);
    auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buf.data());
    if (!InitializeProcThreadAttributeList(attrs, 1, 0, &size)) return false;
    HANDLE jobs[1] = {job};
    bool ok = UpdateProcThreadAttribute(attrs, 0, kAttrJobList, jobs, sizeof(jobs),
                                        nullptr, nullptr) != 0;
    if (ok) {
        STARTUPINFOEXW six{};
        six.StartupInfo    = base;
        six.StartupInfo.cb = sizeof(six);
        six.lpAttributeList = attrs;
        ok = CreateProcessW(app, cmd, nullptr, nullptr, TRUE,
                            flags | EXTENDED_STARTUPINFO_PRESENT, env, nullptr,
                            &six.StartupInfo, &pi) != 0;
    }
    const DWORD err = GetLastError();
    DeleteProcThreadAttributeList(attrs);
    SetLastError(err);
    return ok;
}

// Errors that mean "this Windows does not know the attribute" -> fall back.
// Anything else (file not found, access denied) is a real failure: retrying
// without the attribute would fail the same way.
bool jobListUnsupported(DWORD err) {
    return err == ERROR_INVALID_PARAMETER || err == ERROR_NOT_SUPPORTED ||
           err == ERROR_CALL_NOT_IMPLEMENTED;
}
}  // namespace

bool createSuspendedInJob(const wchar_t* app, wchar_t* cmd, void* env,
                          unsigned long flags, void* job, const void* startup,
                          SuspendedChild& out, unsigned long* create_err) {
    const auto& si = *static_cast<const STARTUPINFOW*>(startup);
    const DWORD cflags = CREATE_SUSPENDED | (DWORD)flags;
    PROCESS_INFORMATION pi{};
    out = SuspendedChild{};

    // #330: atomic -- no instant where the suspended child exists outside the
    // kill-on-close job, so even a parent killed right after CreateProcessW
    // cannot leave it orphaned.
    if (job && createWithJobList(app, cmd, env, cflags, (HANDLE)job, si, pi)) {
        out.atomic = out.in_job = true;
    } else {
        const DWORD err = job ? GetLastError() : ERROR_NOT_SUPPORTED;
        if (job && !jobListUnsupported(err)) {
            if (create_err) *create_err = err;
            return false;
        }
        // Pre-Windows-10 / no job: create, then assign (the #328 path).
        STARTUPINFOW plain = si;
        if (!CreateProcessW(app, cmd, nullptr, nullptr, TRUE, cflags, env,
                            nullptr, &plain, &pi)) {
            if (create_err) *create_err = GetLastError();
            return false;
        }
        out.in_job = job && AssignProcessToJobObject((HANDLE)job, pi.hProcess);
    }
    out.process = pi.hProcess;
    out.thread  = pi.hThread;
    out.pid     = pi.dwProcessId;
    return true;
}

bool runWin(const wchar_t* app, wchar_t* cmd, void* env, unsigned long flags,
            bool merge_stderr, Limits lim, const OutFn& on_out,
            ExecResult& r, unsigned long* create_err) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hOutR = nullptr, hOutW = nullptr, hErrR = nullptr, hErrW = nullptr;
    CreatePipe(&hOutR, &hOutW, &sa, 0);
    SetHandleInformation(hOutR, HANDLE_FLAG_INHERIT, 0);
    if (merge_stderr) {
        DuplicateHandle(GetCurrentProcess(), hOutW, GetCurrentProcess(),
                        &hErrW, 0, TRUE, DUPLICATE_SAME_ACCESS);
    } else {
        CreatePipe(&hErrR, &hErrW, &sa, 0);
        SetHandleInformation(hErrR, HANDLE_FLAG_INHERIT, 0);
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.hStdOutput  = hOutW;
    si.hStdError   = hErrW;
    si.hStdInput   = GetStdHandle(STD_INPUT_HANDLE);
    si.dwFlags     = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    // The job lets a timeout kill the whole tree (cmd.exe / bash -> the real
    // worker). BREAKAWAY_OK: spawnDetached() daemons leave the job, so they
    // survive both a normal finish and a kill. #328: kill-on-close only while
    // the child is suspended (see createExecJob in exec_wait.hpp). #330: the
    // child is born inside the job (createSuspendedInJob).
    HANDLE job = (HANDLE)createExecJob();

    SuspendedChild child;
    const int64_t t0 = nowMs();
    const bool ok = createSuspendedInJob(app, cmd, env, CREATE_NO_WINDOW | flags,
                                         job, &si, child, create_err);
    CloseHandle(hOutW);
    CloseHandle(hErrW);
    if (!ok) {
        CloseHandle(hOutR);
        if (hErrR) CloseHandle(hErrR);
        if (job) CloseHandle(job);
        return false;
    }
    PROCESS_INFORMATION pi{};
    pi.hProcess    = (HANDLE)child.process;
    pi.hThread     = (HANDLE)child.thread;
    pi.dwProcessId = child.pid;
    const bool in_job = child.in_job;
    ResumeThread(pi.hThread);
    if (in_job) releaseKillOnClose(job);   // #328: running now

    struct Pipe { HANDLE h; bool open; bool is_out; };
    Pipe pipes[2] = {{hOutR, true, true}, {hErrR, hErrR != nullptr, false}};
    std::array<char, 4096> buf;
    int64_t last = t0, exited_at = -1;
    int backoff = kPollMinMs;
    Expiry fired = Expiry::None;

    for (;;) {
        bool got = false;
        for (auto& p : pipes) {
            if (!p.open) continue;
            DWORD avail = 0;
            // Peek never blocks. Once every writer is gone it fails; ReadFile
            // then still returns whatever is left in the buffer (it does not
            // block on a broken pipe) before failing itself = EOF.
            if (!PeekNamedPipe(p.h, nullptr, 0, nullptr, &avail, nullptr)) {
                DWORD n = 0;
                while (ReadFile(p.h, buf.data(), (DWORD)buf.size(), &n, nullptr) && n) {
                    if (p.is_out) on_out(buf.data(), n);
                    else r.err.append(buf.data(), n);
                    got = true;
                }
                p.open = false;
                continue;
            }
            if (avail == 0) continue;
            DWORD n = 0;
            DWORD want = (DWORD)std::min<size_t>(avail, buf.size());
            if (!ReadFile(p.h, buf.data(), want, &n, nullptr) || n == 0) { p.open = false; continue; }
            if (p.is_out) on_out(buf.data(), n);
            else r.err.append(buf.data(), n);
            got = true;
        }
        const int64_t now = nowMs();
        if (got) { last = now; backoff = kPollMinMs; continue; }

        const bool any_open = pipes[0].open || pipes[1].open;
        if (exited_at < 0 && WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0)
            exited_at = now;
        if (exited_at >= 0) {
            if (!any_open || now - std::max(exited_at, last) >= kDrainGraceMs) break;
        } else {
            fired = checkExpiry(now, t0, last, lim);
            if (fired != Expiry::None) {
                // v2.35: MSYS bash starts native programs outside the job, so
                // the job kill misses them. Collect before the parents die.
                proc_tree::Descendants escapees(pi.dwProcessId);
                if (!in_job || !TerminateJobObject(job, (UINT)kExecTimeoutExit))
                    TerminateProcess(pi.hProcess, (UINT)kExecTimeoutExit);
                escapees.kill((unsigned)kExecTimeoutExit);
                WaitForSingleObject(pi.hProcess, (DWORD)kKillReapMs);
                break;
            }
        }
        Sleep((DWORD)backoff);
        backoff = std::min(backoff * 2, kPollMaxMs);
    }

    if (fired != Expiry::None) {
        markTimedOut(r, fired, lim);
    } else {
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        r.exit_code = (int)code;
    }
    r.duration_ms = nowMs() - t0;

    CloseHandle(hOutR);
    if (hErrR) CloseHandle(hErrR);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (job) CloseHandle(job);
    return true;
}

#else  // POSIX

void drainAndReap(int pid, int out_fd, int err_fd, Limits lim,
                  const OutFn& on_out, ExecResult& r) {
    const int64_t t0 = nowMs();
    int64_t last = t0, exited_at = -1;
    int status = 0;
    bool reaped = false;
    Expiry fired = Expiry::None;
    bool open[2] = {out_fd >= 0, err_fd >= 0};
    const int fdOf[2] = {out_fd, err_fd};
    std::array<char, 4096> buf;

    for (;;) {
        if (!reaped && waitpid(pid, &status, WNOHANG) == pid) {
            reaped = true;
            exited_at = nowMs();
        }
        struct pollfd fds[2];
        int which[2];
        int nf = 0;
        for (int i = 0; i < 2; ++i)
            if (open[i]) { fds[nf] = {fdOf[i], POLLIN, 0}; which[nf] = i; ++nf; }

        const int64_t now = nowMs();
        if (reaped) {
            if (nf == 0 || now - std::max(exited_at, last) >= kDrainGraceMs) break;
        } else {
            fired = checkExpiry(now, t0, last, lim);
            if (fired != Expiry::None) {
                kill(pid, SIGKILL);
                waitpid(pid, &status, 0);
                reaped = true;
                break;
            }
        }
        if (nf == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(kPollMaxMs));
            continue;
        }
        if (poll(fds, nf, kPollMaxMs) <= 0) continue;
        for (int k = 0; k < nf; ++k) {
            if (!(fds[k].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            const int i = which[k];
            ssize_t n = read(fdOf[i], buf.data(), buf.size());
            if (n <= 0) { open[i] = false; continue; }
            last = nowMs();
            if (i == 0) on_out(buf.data(), (size_t)n);
            else r.err.append(buf.data(), (size_t)n);
        }
    }

    if (out_fd >= 0) close(out_fd);
    if (err_fd >= 0) close(err_fd);
    if (fired != Expiry::None) markTimedOut(r, fired, lim);
    else r.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    r.duration_ms = nowMs() - t0;
}

#endif

}  // namespace icmg::core::exec_wait
