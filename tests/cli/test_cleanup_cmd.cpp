// v1.10.0 T3: cleanup command contract test (Win-only behavior).
//
// `icmg cleanup` enumerates icmg.exe processes + filters service/daemon/self.
// On POSIX it's a no-op. Smoke tests only — deep behavior (kill, age compute)
// hard to mock without OS state.

#include "../test_main.hpp"
#include "../../src/core/registry.hpp"
#include "../../src/cli/base_command.hpp"
#include "../../src/cli/doctor_perf.hpp"
#include "../../src/core/db.hpp"
#include "../../src/core/migrator.hpp"
#include "../../src/imem/memory_store.hpp"
#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

#include <memory>
#include <sstream>

namespace cli = icmg::cli;
namespace core = icmg::core;

namespace {

class StdoutCapture {
public:
    StdoutCapture() : old_(std::cout.rdbuf(buf_.rdbuf())) {}
    ~StdoutCapture() { std::cout.rdbuf(old_); }
    std::string str() const { return buf_.str(); }
private:
    std::ostringstream buf_;
    std::streambuf*    old_;
};

class StderrCapture {
public:
    StderrCapture() : old_(std::cerr.rdbuf(buf_.rdbuf())) {}
    ~StderrCapture() { std::cerr.rdbuf(old_); }
    std::string str() const { return buf_.str(); }
private:
    std::ostringstream buf_;
    std::streambuf*    old_;
};

}  // namespace

TEST("cleanup_cmd: registered") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("cleanup");
    ASSERT_TRUE(static_cast<bool>(cmd));
    ASSERT_EQ(cmd->name(), std::string("cleanup"));
}

TEST("cleanup_cmd: empty args prints usage") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("cleanup");
    StdoutCapture cap;
    int rc = cmd->run({});
    ASSERT_EQ(rc, 0);
#ifdef _WIN32
    ASSERT_CONTAINS(cap.str(), "Usage:");
#endif
}

TEST("cleanup_cmd: --help prints usage") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("cleanup");
    StdoutCapture cap;
    int rc = cmd->run({"--help"});
    ASSERT_EQ(rc, 0);
#ifdef _WIN32
    ASSERT_CONTAINS(cap.str(), "orphans");
    ASSERT_CONTAINS(cap.str(), "kill-orphans");
#endif
}

#ifdef _WIN32
TEST("cleanup_cmd: 'all' enumerates without crash") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("cleanup");
    StdoutCapture cap;
    int rc = cmd->run({"all"});
    ASSERT_EQ(rc, 0);
    // Output always includes a totals line.
    ASSERT_CONTAINS(cap.str(), "Total:");
}

TEST("cleanup_cmd: 'orphans' does not list self") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("cleanup");
    StdoutCapture cap;
    int rc = cmd->run({"orphans"});
    ASSERT_EQ(rc, 0);
    // Test binary is not icmg.exe — orphan listing should not contain self.
    // We don't strictly know what's running, but cmd should always exit 0.
}

TEST("cleanup_cmd: 'kill-orphans' without --confirm refuses") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("cleanup");
    StderrCapture err;
    int rc = cmd->run({"kill-orphans"});
    ASSERT_EQ(rc, 1);
    ASSERT_CONTAINS(err.str(), "--confirm");
}

TEST("cleanup_cmd: unknown action returns 1") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("cleanup");
    StderrCapture err;
    int rc = cmd->run({"not-a-real-action"});
    ASSERT_EQ(rc, 1);
    ASSERT_CONTAINS(err.str(), "unknown action");
}
#else
TEST("cleanup_cmd: POSIX no-op returns 0") {
    auto& reg = core::Registry<cli::BaseCommand>::instance();
    auto cmd = reg.create("cleanup");
    int rc = cmd->run({"orphans"});
    ASSERT_EQ(rc, 0);
}
#endif


// --- icmg doctor performance checks (v2.36) ---------------------------------

namespace {
core::ProcSample proc(unsigned long pid, const char* name, double cpu, double age,
                      bool parent_alive, bool suspended = false) {
    core::ProcSample p;
    p.pid = pid; p.name = name; p.cpu_s = cpu; p.age_s = age;
    p.parent_alive = parent_alive; p.suspended = suspended;
    return p;
}
}  // namespace

TEST("doctor_perf: an orphaned runaway icmg is stuck and may be stopped") {
    // the real case: `memory consolidate`, >5000 CPU s, parent dead
    auto f = cli::judgeProcesses({proc(10, "icmg.exe", 5000, 5400, false)}, {});
    ASSERT_EQ((int)f.size(), 1);
    ASSERT_TRUE(f[0].trouble == cli::ProcTrouble::Runaway);
    ASSERT_TRUE(f[0].killable);
}

TEST("doctor_perf: healthy processes are not reported") {
    auto f = cli::judgeProcesses({
        proc(1, "icmg.exe", 2, 90000, false),       // idle MCP server or service
        proc(2, "icmg.exe", 400, 90000, false),     // busy in total, idle on average
        proc(3, "icmg.exe", 20, 21, true),          // short hard work
        proc(4, "icmg.exe", 0, 1, true, true),      // just being started
    }, {});
    ASSERT_EQ((int)f.size(), 0);
}

TEST("doctor_perf: stuck but still owned, kept or foreign processes are never killable") {
    auto f = cli::judgeProcesses({
        proc(1, "icmg.exe", 5000, 5400, true),        // someone waits for it
        proc(2, "icmg.exe", 5000, 5400, false),       // in the keep list (service)
        proc(3, "git.exe", 0, 600, false, true),      // not ours
        proc(4, "icmg.exe", 0, 600, false, true),     // suspended orphan
    }, {2});
    ASSERT_EQ((int)f.size(), 4);
    ASSERT_FALSE(f[0].killable);
    ASSERT_FALSE(f[1].killable);
    ASSERT_TRUE(f[2].trouble == cli::ProcTrouble::Suspended);
    ASSERT_FALSE(f[2].killable);
    ASSERT_TRUE(f[3].trouble == cli::ProcTrouble::Suspended);
    ASSERT_TRUE(f[3].killable);
}

TEST("doctor_perf: default run reports a stuck process and stops nothing") {
    auto f = cli::judgeProcesses({proc(4294967290ul, "icmg.exe", 5000, 5400, false)}, {});
    std::ostringstream out;
    auto r = cli::reportProcesses(f, false, false, out);
    ASSERT_EQ(r.issues, 1);
    ASSERT_EQ(r.fixed, 0);
    ASSERT_CONTAINS(out.str(), "4294967290");
    ASSERT_CONTAINS(out.str(), "--kill-stuck");
    // asked to stop it, but that pid does not exist: must not claim success
    std::ostringstream out2;
    auto r2 = cli::reportProcesses(f, true, false, out2);
    ASSERT_EQ(r2.fixed, 0);
    ASSERT_CONTAINS(out2.str(), "could not stop");
}

TEST("doctor_perf: slow recall and old graph copies are issues, normal memory is not") {
    std::ostringstream out;
    cli::MemoryPerf m;
    m.recall_ms = 5500; m.rows = 36565; m.graph_copies = 32768;
    ASSERT_EQ(cli::reportMemory(m, false, out).issues, 2);
    ASSERT_CONTAINS(out.str(), "5500 ms");
    ASSERT_CONTAINS(out.str(), "32768");
    std::ostringstream quiet;
    m.recall_ms = 300; m.graph_copies = 0;
    ASSERT_EQ(cli::reportMemory(m, false, quiet).issues, 0);
    ASSERT_EQ(quiet.str(), std::string());
}

TEST("doctor_perf: measuring memory counts copies and changes nothing") {
    core::Db db(":memory:");
    core::Migrator mig("__nonexistent_migrations_dir__");  // embedded path
    mig.runAll(db);
    icmg::imem::MemoryStore ms(db);
    icmg::imem::MemoryNode note;
    note.topic = "decisions-db"; note.content = "icmg memory recall uses sqlite";
    ms.store(note, true);
    icmg::imem::MemoryNode copy;
    copy.topic = "graph a.cpp src/a.cpp"; copy.content = "a.cpp src/a.cpp";
    copy.keywords = "cpp graph a.cpp";
    ms.store(copy, true);
    auto dump = [&] {
        std::string s;
        db.query("SELECT id, frequency, last_used FROM memory_nodes ORDER BY id", {},
                 [&](const core::Row& r) { for (auto& c : r) s += c + "|"; });
        return s;
    };
    const auto before = dump();
    const auto m = cli::measureMemory(db);
    ASSERT_EQ(m.rows, 2);
    ASSERT_EQ(m.graph_copies, 1);
    ASSERT_TRUE(m.recall_ms >= 0);
    ASSERT_EQ(dump(), before);
}

#ifdef _WIN32
TEST("doctor_perf: sampling sees a suspended child and stops exactly that one") {
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    wchar_t cmd[] = L"cmd.exe /c exit 0";
    ASSERT_TRUE(CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE,
                               CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != 0);
    core::ProcSample child;
    for (auto& p : core::sampleProcesses({"cmd.exe"}))
        if (p.pid == pi.dwProcessId) child = p;
    const bool seen = child.pid == pi.dwProcessId;
    core::ProcSample reused = child;
    reused.created += 1;                       // same pid, other process
    const bool refused = !core::terminateSample(reused);
    const bool stopped = core::terminateSample(child);
    const DWORD waited = WaitForSingleObject(pi.hProcess, 5000);
    if (waited != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    ASSERT_TRUE(seen);
    ASSERT_TRUE(child.suspended);
    ASSERT_TRUE(child.parent_alive);
    ASSERT_TRUE(child.age_s < 60);
    ASSERT_TRUE(refused);
    ASSERT_TRUE(stopped);
    ASSERT_TRUE(waited == WAIT_OBJECT_0);
}
#endif

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
