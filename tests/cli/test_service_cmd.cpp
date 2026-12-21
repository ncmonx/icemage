// v1.1.0 Task 6.5: service command + ServiceLoop contract test.

#include "../test_main.hpp"
#include "../../src/core/registry.hpp"
#include "../../src/core/service_loop.hpp"
#include "../../src/core/service_tasks.hpp"
#include "../../src/cli/base_command.hpp"

#include <memory>
#include <string>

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

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
