// v1.78.4: updating.lock must be checked at icmg startup so new processes
// don't spawn and grab the exe file lock during a binary upgrade swap.
// Before the fix: no check existed — new processes spawned immediately after
// stopOrphanIcmgInstances(), causing rename(self, .bak) to fail.
#include "../test_main.hpp"
#include "../../src/core/update_lock.hpp"
#include "../../src/cli/service_restart.hpp"
#include <filesystem>
#include <fstream>
#include <ctime>
#include <cstdlib>

namespace fs = std::filesystem;

static fs::path testLockPath() {
    const char* p = std::getenv("USERPROFILE");
    if (!p) p = std::getenv("HOME");
    return fs::path(p ? p : ".") / ".icmg" / "updating.lock";
}

struct LockGuard {
    fs::path p;
    explicit LockGuard(const fs::path& path) : p(path) {}
    ~LockGuard() { std::error_code ec; fs::remove(p, ec); }
};

TEST("updating_lock: isUpdatingLockFresh returns false when no lock file") {
    LockGuard g(testLockPath());
    std::error_code ec;
    fs::remove(testLockPath(), ec); // ensure absent
    ASSERT_FALSE(icmg::core::isUpdatingLockFresh());
}

TEST("updating_lock: isUpdatingLockFresh returns true for fresh lock (<5min)") {
    auto lock = testLockPath();
    fs::create_directories(lock.parent_path());
    { std::ofstream f(lock); f << std::time(nullptr) << "\n"; }
    LockGuard g(lock);
    ASSERT_TRUE(icmg::core::isUpdatingLockFresh());
}

TEST("updating_lock: isUpdatingLockFresh returns false for stale lock (>5min)") {
    auto lock = testLockPath();
    fs::create_directories(lock.parent_path());
    { std::ofstream f(lock); f << (std::time(nullptr) - 400) << "\n"; } // 400s old
    LockGuard g(lock);
    ASSERT_FALSE(icmg::core::isUpdatingLockFresh());
}

TEST("updating_lock: isUpdatingLockFresh returns false for empty/corrupt lock") {
    auto lock = testLockPath();
    fs::create_directories(lock.parent_path());
    { std::ofstream f(lock); } // empty
    LockGuard g(lock);
    ASSERT_FALSE(icmg::core::isUpdatingLockFresh());
}

// The update started the new service while its own lock was still fresh, so the
// dispatcher refused `service start` and the update waited 5 s for nothing.
TEST("updating_lock: service start after the swap is not refused by the lock") {
    using namespace icmg::cli;
    LockGuard g(testLockPath());
    icmg::core::writeUpdatingLock();
    ASSERT_TRUE(icmg::core::isUpdatingLockFresh());

    long long pid_file = 0;
    ServiceRestartOps ops;
    ops.readPid = [&] { return pid_file; };
    ops.isAlive = [](long long pid) { return pid == 4242; };
    ops.spawnStart = [&] {
        // what the dispatcher does to every command except `update`
        if (!icmg::core::isUpdatingLockFresh()) pid_file = 4242;
        return true;
    };
    ops.sleepMs = [](int) {};

    const auto r = restartServiceAfterSwap(ops);
    ASSERT_TRUE(r.state == ServiceRestart::Restarted);
    ASSERT_TRUE(r.pid == 4242);
    ASSERT_TRUE(r.waited_ms == 0);
    ASSERT_FALSE(icmg::core::isUpdatingLockFresh());
}

TEST("updating_lock: service restart reports an old, missing or unspawned service") {
    using namespace icmg::cli;
    LockGuard g(testLockPath());
    bool old_alive = true, spawn_ok = true;
    int slept = 0;
    ServiceRestartOps ops;
    ops.readPid = [] { return 77LL; };
    ops.isAlive = [&](long long) { return old_alive; };
    ops.spawnStart = [&] { return spawn_ok; };
    ops.sleepMs = [&](int ms) { slept += ms; };

    auto r = restartServiceAfterSwap(ops);
    ASSERT_TRUE(r.state == ServiceRestart::OldStillRunning);
    ASSERT_TRUE(r.pid == 77);
    ASSERT_TRUE(slept == kServiceReadyWaitMs);

    old_alive = false;
    r = restartServiceAfterSwap(ops);
    ASSERT_TRUE(r.state == ServiceRestart::NotUp);
    ASSERT_TRUE(r.waited_ms == kServiceReadyWaitMs);

    spawn_ok = false;
    icmg::core::writeUpdatingLock();
    r = restartServiceAfterSwap(ops);
    ASSERT_TRUE(r.state == ServiceRestart::SpawnFailed);
    ASSERT_FALSE(icmg::core::isUpdatingLockFresh());
}
