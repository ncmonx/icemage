#pragma once
// #324: bounded wait for a spawned child -- the drain loop safeExec and
// safeExecShell share on each platform. Reads stdout/stderr without blocking,
// enforces the idle and wall limits, kills on expiry, reaps, fills ExecResult.
//
// Before #324 the Windows path blocked in ReadFile until the pipe closed and
// only THEN called WaitForSingleObject(timeout) (never TerminateProcess); the
// POSIX path stopped reading after a silent poll() and then blocked in
// waitpid(0). So `timeout_ms` bounded nothing, and one runaway child (the
// resident service's maintain -> `icmg memory consolidate`) wedged the service
// tick -- and with it every icmg client -- for hours.
//
// Limits only apply while the DIRECT child is alive. Once it exits, the loop
// keeps draining for kDrainGraceMs and then returns even if a grandchild
// (`cmd &`, a detached daemon) still holds the pipe; that grandchild is left
// running. On expiry the direct child is killed -- on Windows together with
// everything it spawned (job object), except processes started with
// spawnDetached(), which break away from the job.

#include "exec_utils.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace icmg::core::exec_wait {

// After the direct child exits, keep draining this long past the last byte.
inline constexpr int kDrainGraceMs = 250;
// Sleep between polls while no data is ready (doubles from min up to max).
inline constexpr int kPollMinMs = 1;
inline constexpr int kPollMaxMs = 20;
// How long to wait for a killed child to actually go away before reaping.
inline constexpr int kKillReapMs = 5000;

struct Limits {
    int idle_ms = 0;  // max silence (no stdout/stderr byte); <= 0 = no limit
    int wall_ms = 0;  // max total runtime;                    <= 0 = no limit
};

enum class Expiry { None, Idle, Wall };

// Pure: which limit has expired at `now` (all times in ms, same clock).
// Wall wins when both fired.
Expiry checkExpiry(int64_t now, int64_t start, int64_t last_activity, Limits lim);

// Text appended to ExecResult::err when a limit fired (ASCII, one line).
std::string timeoutNote(Expiry e, Limits lim);

// Receives every stdout chunk (the caller appends + forwards to its sink).
using OutFn = std::function<void(const char* data, size_t n)>;

#ifdef _WIN32
// #328: the exec job's two states (handles are HANDLE, typed void* here so
// this header stays <windows.h>-free).
// createExecJob(): BREAKAWAY_OK + KILL_ON_JOB_CLOSE -- for the window while
//   the child is still suspended, so a parent that dies before ResumeThread
//   takes the never-run child with it instead of leaking it forever.
// releaseKillOnClose(): BREAKAWAY_OK only -- once the child runs, closing the
//   job must not take its background work down. Returns false on failure.
void* createExecJob();
bool  releaseKillOnClose(void* job);

// #330: a child created suspended and inside `job`. Handles are HANDLE.
struct SuspendedChild {
    void*         process = nullptr;
    void*         thread  = nullptr;
    unsigned long pid     = 0;
    bool          in_job  = false;  // the child is in `job`
    bool          atomic  = false;  // ...and was born there (JOB_LIST path)
};

// CreateProcessW(CREATE_SUSPENDED | flags) with handle inheritance on, with
// the child put into `job` AT CREATION via PROC_THREAD_ATTRIBUTE_JOB_LIST
// (Windows 10+), so no instant exists where a suspended child sits outside
// the kill-on-close job. Where the attribute is unsupported, or `job` is
// null, falls back to create + AssignProcessToJobObject. `startup` is a
// const STARTUPINFOW*. The caller resumes the thread and closes both handles.
// Returns false when creation fails (*create_err = GetLastError()).
bool createSuspendedInJob(const wchar_t* app, wchar_t* cmd, void* env,
                          unsigned long flags, void* job, const void* startup,
                          SuspendedChild& out, unsigned long* create_err);

// Spawn `cmd` (wide, mutable, as CreateProcessW wants) suspended inside a
// fresh job object, drain both pipes, enforce `lim`. `app` / `env` may be
// null; `flags` are extra CreateProcess flags. Returns false when
// CreateProcessW fails (*create_err = GetLastError(), r untouched).
bool runWin(const wchar_t* app, wchar_t* cmd, void* env, unsigned long flags,
            bool merge_stderr, Limits lim, const OutFn& on_out,
            ExecResult& r, unsigned long* create_err);
#else
// `pid` was spawned with its stdout on out_fd and stderr on err_fd (-1 when
// merged). Drains, enforces `lim`, reaps. Closes both fds.
void drainAndReap(int pid, int out_fd, int err_fd, Limits lim,
                  const OutFn& on_out, ExecResult& r);
#endif

}  // namespace icmg::core::exec_wait
