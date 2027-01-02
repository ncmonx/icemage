#pragma once
// Stop a process and report what really happened. `icmg service stop` used to
// fire taskkill, ignore the result and print success, so an elevated service
// that refused to die was reported as stopped.
#include <cstdint>
#include <string>

namespace icmg::core {

// How long callers wait for a process to be gone after the stop request.
inline constexpr int kProcessStopWaitMs = 5000;

enum class StopState {
    Stopped,       // was running, verified gone
    NotRunning,    // nothing to stop (no pid file, or the pid is dead)
    NotOurs,       // the pid now belongs to an unrelated program; left alone
    Denied,        // the OS refused (e.g. started as Administrator)
    StillRunning,  // stop was requested but the process is still there
    BadPidFile,    // the pid file holds no usable pid
};

// True while `pid` exists. A process we may not open still counts as running.
bool processRunning(int64_t pid);

// File name of the program behind `pid`; "" when it cannot be determined.
std::string processImageName(int64_t pid);

// Ask `pid` to end and wait up to wait_ms until it is gone.
StopState stopProcess(int64_t pid, int wait_ms = kProcessStopWaitMs);

// Stop the process recorded in `pid_file`, but only when its program name
// starts with `name_prefix` (case-insensitive): a stale file may name a pid the
// OS has since given to something else. An undeterminable name is accepted.
// The file is removed unless the process is still there (Denied/StillRunning)
// or the file is unreadable. `pid_out` receives the recorded pid.
StopState stopFromPidFile(const std::string& pid_file, const std::string& name_prefix,
                          int64_t& pid_out, int wait_ms = kProcessStopWaitMs);

}  // namespace icmg::core
