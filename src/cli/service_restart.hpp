#pragma once
// Restart of the resident service after `icmg update --apply` swapped the exe.
// Process access is passed in, so the order of the steps can be tested.
#include "../core/update_lock.hpp"
#include <functional>

namespace icmg::cli {

inline constexpr int kServiceReadyWaitMs = 5000;
inline constexpr int kServiceReadyPollMs = 200;

struct ServiceRestartOps {
    std::function<long long()> readPid;       // PID in service.pid, 0 if none
    std::function<bool(long long)> isAlive;
    std::function<bool()> spawnStart;         // run `<new exe> service start`
    std::function<void(int)> sleepMs;
};

enum class ServiceRestart { Restarted, OldStillRunning, NotUp, SpawnFailed };

struct ServiceRestartResult {
    ServiceRestart state = ServiceRestart::NotUp;
    long long pid = 0;    // new PID, or the old one for OldStillRunning
    int waited_ms = 0;
};

inline ServiceRestartResult restartServiceAfterSwap(const ServiceRestartOps& ops) {
    // A service we could not stop (started as Administrator) is still the one
    // in the pid file; only a different live PID is a restart.
    const long long old_pid = ops.readPid();
    const bool old_alive = ops.isAlive(old_pid);

    // The swap is done. While the lock is fresh the dispatcher refuses every
    // command but `update`, so the new `service start` would be refused too.
    core::clearUpdatingLock();

    ServiceRestartResult r;
    if (!ops.spawnStart()) {
        r.state = ServiceRestart::SpawnFailed;
        return r;
    }
    for (;; r.waited_ms += kServiceReadyPollMs) {
        const long long pid = ops.readPid();
        if (pid != old_pid && ops.isAlive(pid)) {
            r.state = ServiceRestart::Restarted;
            r.pid = pid;
            break;
        }
        if (r.waited_ms >= kServiceReadyWaitMs) break;
        ops.sleepMs(kServiceReadyPollMs);
    }
    if (r.state != ServiceRestart::Restarted && old_alive && ops.isAlive(old_pid)) {
        r.state = ServiceRestart::OldStillRunning;
        r.pid = old_pid;
    }
    return r;
}

}  // namespace icmg::cli
