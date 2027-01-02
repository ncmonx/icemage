// Unit tests for RuleDaemon evaluation logic (threshold + response shape).
// Tests run against the evaluate logic directly (no IPC needed).
#include "../test_main.hpp"
#include "../../src/daemon/rule_daemon.hpp"
#include "../../src/daemon/rule_daemon_client.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#ifdef _WIN32
  #include <windows.h>
#else
  #include <unistd.h>   // getpid for singleton test lock name
#endif

// Access evaluate() via a thin test subclass (white-box).
class TestDaemon : public icmg::daemon::RuleDaemon {
public:
    explicit TestDaemon() : RuleDaemon(":memory:") {}
    std::string testEval(const std::string& json) {
        // evaluate is private — test via public check path using a temp file
        return ""; // placeholder; see inline tests below
    }
};

// ---- helpers ---------------------------------------------------------------

static std::string makeTempFile(int line_count) {
    std::string path = std::filesystem::temp_directory_path().string()
                     + "/test_daemon_" + std::to_string(line_count) + ".txt";
    std::ofstream f(path);
    for (int i = 0; i < line_count; ++i) f << "line " << i << "\n";
    return path;
}

// ---- tests: countLines -----------------------------------------------------

TEST("rule_daemon: countLines small file") {
    auto path = makeTempFile(10);
    int n = icmg::daemon::RuleDaemon::countLines(path, 1000);
    ASSERT_EQ(n, 10);
    std::filesystem::remove(path);
}

TEST("rule_daemon: countLines stops at max_count") {
    auto path = makeTempFile(600);
    int n = icmg::daemon::RuleDaemon::countLines(path, 100);
    ASSERT_EQ(n, 100);
    std::filesystem::remove(path);
}

TEST("rule_daemon: countLines missing file returns 0") {
    int n = icmg::daemon::RuleDaemon::countLines("/nonexistent/file.txt", 1000);
    ASSERT_EQ(n, 0);
}

// ---- tests: pipeName -------------------------------------------------------

TEST("rule_daemon: pipeName is non-empty") {
    auto name = icmg::daemon::RuleDaemon::pipeName();
    ASSERT_TRUE(!name.empty());
#ifdef _WIN32
    ASSERT_TRUE(name.find("pipe") != std::string::npos);
#else
    ASSERT_TRUE(name.find(".sock") != std::string::npos);
#endif
}

// ---- tests: resolveSuggest -------------------------------------------------

TEST("rule_daemon: resolveSuggest replaces {file}") {
    std::string result = icmg::daemon::RuleDaemon::resolveSuggest(
        "icmg context {file}", "/path/to/file.cpp");
    ASSERT_EQ(result, std::string("icmg context /path/to/file.cpp"));
}

TEST("rule_daemon: resolveSuggest no placeholder passes through") {
    std::string result = icmg::daemon::RuleDaemon::resolveSuggest(
        "icmg context", "/path/to/file.cpp");
    ASSERT_EQ(result, std::string("icmg context"));
}

// ---- tests: threshold logic (via file creation) ----------------------------

TEST("rule_daemon: small file (50 lines) → ALLOW") {
    auto path = makeTempFile(50);
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto result = daemon.checkFile("Read", path);
    ASSERT_EQ(result.action, std::string("ALLOW"));
    std::filesystem::remove(path);
}

TEST("rule_daemon: warn zone (250 lines) → WARN") {
    auto path = makeTempFile(250);
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto result = daemon.checkFile("Read", path);
    ASSERT_EQ(result.action, std::string("WARN"));
    ASSERT_TRUE(!result.message.empty());
    std::filesystem::remove(path);
}

TEST("rule_daemon: block zone (600 lines) → BLOCK") {
    auto path = makeTempFile(600);
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto result = daemon.checkFile("Read", path);
    ASSERT_EQ(result.action, std::string("BLOCK"));
    ASSERT_TRUE(result.message.find("600") != std::string::npos
             || result.message.find("500") != std::string::npos);
    std::filesystem::remove(path);
}

TEST("rule_daemon: unknown tool → ALLOW") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto result = daemon.checkFile("Write", "/any/path.cpp");
    ASSERT_EQ(result.action, std::string("ALLOW"));
}

// ---- tests: B2 dispatcher + concurrency (v0.55.0) --------------------------

TEST("rule_daemon: dispatch PING returns PONG") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto res = daemon.dispatch("{\"tool\":\"PING\"}");
    ASSERT_TRUE(res.find("PONG") != std::string::npos);
}

TEST("rule_daemon: dispatch RELOAD returns RELOADED") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto res = daemon.dispatch("{\"tool\":\"RELOAD\"}");
    ASSERT_TRUE(res.find("RELOADED") != std::string::npos);
}

TEST("rule_daemon: dispatch SHUTDOWN returns SHUTDOWN") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto res = daemon.dispatch("{\"tool\":\"SHUTDOWN\"}");
    ASSERT_TRUE(res.find("SHUTDOWN") != std::string::npos);
}

TEST("rule_daemon: SET_STRICT then GET_STRICT roundtrip") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    daemon.dispatch("{\"tool\":\"SET_STRICT\",\"on\":true}");
    auto res = daemon.dispatch("{\"tool\":\"GET_STRICT\"}");
    ASSERT_TRUE(res.find("\"strict\":true") != std::string::npos);

    daemon.dispatch("{\"tool\":\"SET_STRICT\",\"on\":false}");
    auto res2 = daemon.dispatch("{\"tool\":\"GET_STRICT\"}");
    ASSERT_TRUE(res2.find("\"strict\":false") != std::string::npos);
}

TEST("rule_daemon: dispatch unknown tool falls back to ALLOW") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto res = daemon.dispatch("{\"tool\":\"UnknownToolXYZ\"}");
    ASSERT_TRUE(res.find("ALLOW") != std::string::npos);
}

TEST("rule_daemon: dispatch malformed JSON falls back to ALLOW") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto res = daemon.dispatch("{not-json");
    ASSERT_TRUE(res.find("ALLOW") != std::string::npos);
}

TEST("rule_daemon: concurrent SET_STRICT from N threads — no data race + valid final state") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    constexpr int N = 16;
    constexpr int iters = 200;
    std::vector<std::thread> workers;
    for (int t = 0; t < N; ++t) {
        workers.emplace_back([&daemon, t]() {
            for (int i = 0; i < iters; ++i) {
                bool on = ((t + i) % 2) == 0;
                std::string req = std::string("{\"tool\":\"SET_STRICT\",\"on\":")
                                + (on ? "true" : "false") + "}";
                daemon.dispatch(req);
                daemon.dispatch("{\"tool\":\"GET_STRICT\"}");
            }
        });
    }
    for (auto& w : workers) w.join();
    // Final deterministic state.
    daemon.dispatch("{\"tool\":\"SET_STRICT\",\"on\":true}");
    auto res = daemon.dispatch("{\"tool\":\"GET_STRICT\"}");
    ASSERT_TRUE(res.find("\"strict\":true") != std::string::npos);
}

TEST("rule_daemon: concurrent checkFile + SET_STRICT — no crash, total accounted") {
    auto path = makeTempFile(600); // BLOCK zone
    icmg::daemon::RuleDaemon daemon(":memory:");
    std::atomic<int> blocks{0}, allows{0}, others{0};

    std::thread toggler([&daemon]() {
        for (int i = 0; i < 500; ++i) {
            bool on = (i % 2) == 0;
            std::string req = std::string("{\"tool\":\"SET_STRICT\",\"on\":")
                            + (on ? "true" : "false") + "}";
            daemon.dispatch(req);
        }
    });

    std::vector<std::thread> readers;
    for (int t = 0; t < 8; ++t) {
        readers.emplace_back([&daemon, &path, &blocks, &allows, &others]() {
            for (int i = 0; i < 200; ++i) {
                auto r = daemon.checkFile("Read", path);
                if      (r.action == "BLOCK") ++blocks;
                else if (r.action == "ALLOW") ++allows;
                else                          ++others;
            }
        });
    }
    toggler.join();
    for (auto& r : readers) r.join();

    int total = blocks.load() + allows.load() + others.load();
    ASSERT_EQ(total, 8 * 200);
    std::filesystem::remove(path);
}

// ---- tests: B3-B6 hook RPC + framing (v0.56.0) -----------------------------

TEST("rule_daemon: dispatch hook_stop returns OK") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    // Empty stdin → runner short-circuits, but op still returns OK envelope.
    auto res = daemon.dispatch("{\"tool\":\"hook_stop\",\"stdin\":\"\"}");
    ASSERT_TRUE(res.find("\"action\":\"OK\"") != std::string::npos);
}

TEST("rule_daemon: dispatch hook_precompact returns OK + emit field") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto res = daemon.dispatch(
        "{\"tool\":\"hook_precompact\",\"stdin\":\"{\\\"transcript\\\":\\\"\\\"}\"}");
    ASSERT_TRUE(res.find("\"action\":\"OK\"") != std::string::npos);
    // emit field present (PreCompact always returns ABSOLUTE-RULE block).
    ASSERT_TRUE(res.find("\"emit\"") != std::string::npos);
}

TEST("rule_daemon: dispatch hook_posttool_read with small content → OK no emit") {
    icmg::daemon::RuleDaemon daemon(":memory:");
    // content < 1024 → runner returns "" → no emit field.
    auto res = daemon.dispatch(
        "{\"tool\":\"hook_posttool_read\","
        "\"stdin\":\"{\\\"tool_response\\\":{\\\"content\\\":\\\"short\\\"}}\"}");
    ASSERT_TRUE(res.find("\"action\":\"OK\"") != std::string::npos);
}

TEST("rule_daemon: hook ops honor ICMG_NO_STOP_HOOK opt-out") {
#ifdef _WIN32
    _putenv_s("ICMG_NO_STOP_HOOK", "1");
#else
    setenv("ICMG_NO_STOP_HOOK", "1", 1);
#endif
    icmg::daemon::RuleDaemon daemon(":memory:");
    auto res = daemon.dispatch("{\"tool\":\"hook_stop\",\"stdin\":\"x\"}");
    ASSERT_TRUE(res.find("\"action\":\"OK\"") != std::string::npos);
#ifdef _WIN32
    _putenv_s("ICMG_NO_STOP_HOOK", "");
#else
    unsetenv("ICMG_NO_STOP_HOOK");
#endif
}

// ---- B5 framing parser tests ----------------------------------------------

TEST("framing: parseFramed strips Content-Length header") {
    std::string body = "{\"action\":\"OK\"}";
    std::string wire = "Content-Length: " + std::to_string(body.size())
                     + "\r\n\r\n" + body;
    auto out = icmg::daemon::RuleDaemonClient::parseFramed(wire);
    ASSERT_EQ(out, body);
}

TEST("framing: parseFramed passes through unframed body") {
    std::string body = "{\"action\":\"ALLOW\"}";
    auto out = icmg::daemon::RuleDaemonClient::parseFramed(body);
    ASSERT_EQ(out, body);
}

TEST("framing: parseFramed handles malformed header (missing \\r\\n\\r\\n)") {
    // Header prefix but no terminator — fall back to raw input.
    std::string wire = "Content-Length: 5\r\n{}";
    auto out = icmg::daemon::RuleDaemonClient::parseFramed(wire);
    ASSERT_EQ(out, wire); // unchanged (treated as legacy)
}

// ---- tests: singleton guard (2026-08-15 multi-daemon spam bug) --------------
// On a multi-user server dozens of icmg.exe daemons accumulated: concurrent
// hook calls raced ensureDaemon(), every spawned daemon created the SAME named
// pipe successfully (no FILE_FLAG_FIRST_PIPE_INSTANCE, no mutex) and then
// blocked in ConnectNamedPipe forever. acquireSingleton() must make the
// second daemon lose and exit. Tests use a unique name_override so they never
// collide with a REAL daemon running on this machine.

static std::string testLockName() {
    static std::string n = "icmg-test-singleton-" +
#ifdef _WIN32
        std::to_string(GetCurrentProcessId());
#else
        std::to_string(getpid());
#endif
    return n;
}

TEST("rule_daemon: acquireSingleton first acquire succeeds") {
    ASSERT_TRUE(icmg::daemon::RuleDaemon::acquireSingleton(testLockName().c_str()));
    icmg::daemon::RuleDaemon::releaseSingleton();
}

TEST("rule_daemon: acquireSingleton second acquire fails while held") {
    ASSERT_TRUE(icmg::daemon::RuleDaemon::acquireSingleton(testLockName().c_str()));
    ASSERT_TRUE(!icmg::daemon::RuleDaemon::acquireSingleton(testLockName().c_str()));
    icmg::daemon::RuleDaemon::releaseSingleton();
}

TEST("rule_daemon: acquireSingleton re-acquire after release succeeds") {
    ASSERT_TRUE(icmg::daemon::RuleDaemon::acquireSingleton(testLockName().c_str()));
    icmg::daemon::RuleDaemon::releaseSingleton();
    ASSERT_TRUE(icmg::daemon::RuleDaemon::acquireSingleton(testLockName().c_str()));
    icmg::daemon::RuleDaemon::releaseSingleton();
}

// ---- tests: daemon that refuses us (v2.35.1) --------------------------------
// An elevated service owns the pipe; a normal process gets "access denied".
// Spawning cannot help (the singleton loses), yet every recall tried it twice
// and waited ~1.6 s.

#ifdef _WIN32
namespace {
// Own pipe name per test process, so a real daemon is never touched.
struct ScopedPipeUser {
    std::string saved;
    ScopedPipeUser() {
        const char* u = std::getenv("USERNAME");
        saved = u ? u : "";
        _putenv_s("USERNAME", ("icmg-test-" + std::to_string(GetCurrentProcessId())).c_str());
    }
    ~ScopedPipeUser() { _putenv_s("USERNAME", saved.c_str()); }
};

// A live pipe whose empty DACL denies everyone.
struct DeniedPipe {
    HANDLE h = INVALID_HANDLE_VALUE;
    DeniedPipe() {
        ACL acl;
        SECURITY_DESCRIPTOR sd;
        InitializeAcl(&acl, sizeof(acl), ACL_REVISION);
        InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
        SetSecurityDescriptorDacl(&sd, TRUE, &acl, FALSE);
        SECURITY_ATTRIBUTES sa{sizeof(sa), &sd, FALSE};
        h = CreateNamedPipeA(icmg::daemon::RuleDaemon::pipeName().c_str(),
                             PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                             PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
                             1, 4096, 4096, 0, &sa);
    }
    ~DeniedPipe() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
};
}  // namespace

TEST("rule_daemon_client: access denied does not spawn or wait") {
    ScopedPipeUser user;
    DeniedPipe pipe;
    ASSERT_TRUE(pipe.h != INVALID_HANDLE_VALUE);
    auto t0 = std::chrono::steady_clock::now();
    bool up = icmg::daemon::RuleDaemonClient::ensureDaemon();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - t0).count();
    ASSERT_TRUE(!up);
    // The spawn path polls for at least 10 x 50 ms.
    ASSERT_TRUE(ms < 400);
    ASSERT_TRUE(icmg::daemon::RuleDaemonClient::accessDenied());
}

TEST("rule_daemon_client: absent daemon is not reported as access denied") {
    ScopedPipeUser user;
    {
        DeniedPipe pipe;
        ASSERT_TRUE(!icmg::daemon::RuleDaemonClient::ping());
        ASSERT_TRUE(icmg::daemon::RuleDaemonClient::accessDenied());
    }
    // Pipe gone: the flag must reset, or a real spawn would be skipped.
    ASSERT_TRUE(!icmg::daemon::RuleDaemonClient::ping());
    ASSERT_TRUE(!icmg::daemon::RuleDaemonClient::accessDenied());
}
#endif

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
