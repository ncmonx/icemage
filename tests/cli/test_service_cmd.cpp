// v1.1.0 Task 6.5: service command + ServiceLoop contract test.

#include "../test_main.hpp"
#include "../../src/core/registry.hpp"
#include "../../src/core/service_loop.hpp"
#include "../../src/core/service_tasks.hpp"
#include "../../src/cli/base_command.hpp"

#include "../../src/core/process_stop.hpp"

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <sddl.h>
#else
#  include <signal.h>
#  include <unistd.h>
#endif

namespace cli = icmg::cli;
namespace core = icmg::core;

TEST("service cmd registered") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("service");
    ASSERT_TRUE(static_cast<bool>(cmd));
    ASSERT_EQ(cmd->name(), std::string("service"));
}

TEST("service status: not-running short-circuits cleanly") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("service");
    ASSERT_TRUE(static_cast<bool>(cmd));
    int rc = cmd->run({"status"});
    ASSERT_EQ(rc, 0);
}

TEST("service state + pid paths are non-empty") {
    auto sp = core::serviceStatePath();
    auto pp = core::servicePidPath();
    ASSERT_TRUE(!sp.empty());
    ASSERT_TRUE(!pp.empty());
}

TEST("service requestStop / shouldStop roundtrip") {
    bool before = core::ServiceLoop::shouldStop();
    core::ServiceLoop::requestStop();
    bool after  = core::ServiceLoop::shouldStop();
    ASSERT_TRUE(!before);
    ASSERT_TRUE(after);
}

// ---- #324: service tasks run as bounded children -----------------------------
namespace st = icmg::core::service_tasks;

TEST("service_tasks #324: every default task has a wall budget, maintain the largest") {
    auto tasks = st::defaultTasks();
    ASSERT_EQ(tasks.size(), (size_t)6);
    for (auto& t : tasks) {
        ASSERT_TRUE(t.wall_ms > 0);
        ASSERT_TRUE(t.wall_ms <= st::kMaintainWallMs);
        if (std::string(t.name) == "maintain") ASSERT_EQ(t.wall_ms, st::kMaintainWallMs);
    }
}

TEST("service_tasks #324: due counts from the last run, not the last success") {
    ASSERT_TRUE(st::isDue(1000, 0, 900));
    ASSERT_FALSE(st::isDue(1000, 500, 900));   // ran (even if it timed out) 500 s ago
    ASSERT_TRUE(st::isDue(1400, 500, 900));
}

TEST("service_tasks #324: child argv and chore tokenizing") {
    auto v = st::childArgv("C:/x/icmg.exe", "backup", {"snapshot", "--note", "auto-hourly"});
    ASSERT_EQ(v.size(), (size_t)5);
    ASSERT_EQ(v[0], std::string("C:/x/icmg.exe"));
    ASSERT_EQ(v[1], std::string("backup"));
    ASSERT_EQ(v[4], std::string("auto-hourly"));
    auto c = st::tokenizeChore("  graph\tupdate  --quiet ");
    ASSERT_EQ(c.size(), (size_t)3);
    ASSERT_EQ(c[1], std::string("update"));
    ASSERT_TRUE(st::tokenizeChore(" \t ").empty());
}

TEST("service_tasks #324: classify maps exec results to ok / failed / timeout") {
    ASSERT_EQ(std::string(st::classify(true, false, 0, 5).result), std::string(st::kResultOk));
    ASSERT_EQ(std::string(st::classify(true, false, 2, 5).result), std::string(st::kResultFailed));
    ASSERT_EQ(std::string(st::classify(true, true, 124, 5).result), std::string(st::kResultTimeout));
    ASSERT_EQ(std::string(st::classify(false, false, -1, 0).result), std::string(st::kResultFailed));
}

// ---- v2.35.2: `service stop` reports what really happened --------------------
namespace {

constexpr int kTestStopWaitMs = 3000;

// A process that lives ~60 s unless stopped; always cleaned up.
class DummyProc {
public:
    // deny_stop (Windows): a DACL that grants only query + synchronize, which is
    // what a normal shell gets on a service started as Administrator.
    explicit DummyProc(bool deny_stop = false) {
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, FALSE};
        PSECURITY_DESCRIPTOR sd = nullptr;
        if (deny_stop && ConvertStringSecurityDescriptorToSecurityDescriptorW(
                             L"D:(A;;0x101000;;;WD)", SDDL_REVISION_1, &sd, nullptr))
            sa.lpSecurityDescriptor = sd;
        wchar_t cmd[] = L"ping.exe -n 60 127.0.0.1";
        STARTUPINFOW si{}; si.cb = sizeof(si);
        if (CreateProcessW(nullptr, cmd, &sa, nullptr, FALSE, CREATE_NO_WINDOW,
                           nullptr, nullptr, &si, &pi_)) pid = pi_.dwProcessId;
        if (sd) LocalFree(sd);
#else
        (void)deny_stop;
        old_ = ::signal(SIGCHLD, SIG_IGN);   // auto-reap, so "gone" means gone
        pid_t p = ::fork();
        if (p == 0) { ::execlp("sleep", "sleep", "60", (char*)nullptr); ::_exit(127); }
        pid = p;
        ::usleep(200000);                    // let exec set the program name
#endif
    }
    ~DummyProc() {
#ifdef _WIN32
        if (pid > 0) {
            TerminateProcess(pi_.hProcess, 0);
            CloseHandle(pi_.hThread);
            CloseHandle(pi_.hProcess);
        }
#else
        if (pid > 0 && core::processRunning(pid)) ::kill((pid_t)pid, SIGKILL);
        ::signal(SIGCHLD, old_);
#endif
    }
    int64_t pid = 0;
#ifdef _WIN32
    static constexpr const char* kName = "PING";
private:
    PROCESS_INFORMATION pi_{};
#else
    static constexpr const char* kName = "sleep";
private:
    void (*old_)(int) = nullptr;
#endif
};

struct TempPidFile {
    std::string path;
    explicit TempPidFile(const std::string& content) {
        path = (std::filesystem::temp_directory_path() / "icmg_test_service_stop.pid").string();
        std::ofstream(path) << content;
    }
    ~TempPidFile() { std::error_code ec; std::filesystem::remove(path, ec); }
    bool exists() const { return std::filesystem::exists(path); }
};

bool is(core::StopState got, core::StopState want) { return got == want; }

}  // namespace

TEST("service stop: a stopped process is verified gone and the pid file removed") {
    DummyProc p;
    ASSERT_TRUE(p.pid > 0);
    ASSERT_TRUE(core::processRunning(p.pid));
    TempPidFile f(std::to_string(p.pid));
    int64_t pid = 0;
    ASSERT_TRUE(is(core::stopFromPidFile(f.path, DummyProc::kName, pid, kTestStopWaitMs),
                   core::StopState::Stopped));
    ASSERT_EQ(pid, p.pid);
    ASSERT_FALSE(core::processRunning(p.pid));
    ASSERT_FALSE(f.exists());
}

TEST("service stop: a reused pid of another program is left alone") {
    DummyProc p;
    TempPidFile f(std::to_string(p.pid));
    int64_t pid = 0;
#if defined(_WIN32) || defined(__linux__)   // the program name is known there
    ASSERT_TRUE(is(core::stopFromPidFile(f.path, "icmg", pid, kTestStopWaitMs),
                   core::StopState::NotOurs));
    ASSERT_TRUE(core::processRunning(p.pid));
    ASSERT_FALSE(f.exists());
#endif
}

TEST("service stop: dead pid, missing file and garbage are told apart") {
    int64_t dead = 0;
    { DummyProc p; dead = p.pid; core::stopProcess(dead, kTestStopWaitMs); }
    int64_t pid = 0;
    TempPidFile stale(std::to_string(dead));
    ASSERT_TRUE(is(core::stopFromPidFile(stale.path, "icmg", pid), core::StopState::NotRunning));
    ASSERT_EQ(pid, dead);
    ASSERT_FALSE(stale.exists());
    ASSERT_TRUE(is(core::stopFromPidFile(stale.path, "icmg", pid), core::StopState::NotRunning));
    ASSERT_EQ(pid, (int64_t)0);
    TempPidFile bad("not-a-pid");
    ASSERT_TRUE(is(core::stopFromPidFile(bad.path, "icmg", pid), core::StopState::BadPidFile));
}

#ifdef _WIN32
TEST("service stop: a refused stop is Denied, and the pid file stays") {
    DummyProc p(/*deny_stop=*/true);
    ASSERT_TRUE(p.pid > 0);
    TempPidFile f(std::to_string(p.pid));
    int64_t pid = 0;
    ASSERT_TRUE(is(core::stopFromPidFile(f.path, DummyProc::kName, pid, kTestStopWaitMs),
                   core::StopState::Denied));
    ASSERT_TRUE(core::processRunning(p.pid));
    ASSERT_TRUE(f.exists());
}
#endif

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
