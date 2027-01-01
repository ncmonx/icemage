// `icmg savings --daily` (2026-06-14): console per-day saved-token breakdown.
// Before this, per-day savings was only visible in --html (SVG chart); the
// plain console showed only the window aggregate. formatDailySavingsRows is the
// pure render step (newest-first, capped), tested here without a DB.
#include "../test_main.hpp"
#include "../../src/cli/savings_daily.hpp"
#include "../../src/cli/invocation_savings.hpp"

using namespace icmg::cli;

// ---- Test 1: empty map -> no rows -------------------------------------------
TEST("savings_daily: empty map yields no rows") {
    std::map<std::string, int64_t> by_day;
    ASSERT_EQ((int)formatDailySavingsRows(by_day, 14).size(), 0);
}

// ---- Test 2: newest date first ----------------------------------------------
TEST("savings_daily: rows are newest-first") {
    std::map<std::string, int64_t> by_day{
        {"2026-06-12", 100}, {"2026-06-13", 200}, {"2026-06-14", 300}};
    auto rows = formatDailySavingsRows(by_day, 14);
    ASSERT_EQ((int)rows.size(), 3);
    ASSERT_CONTAINS(rows[0], "2026-06-14");   // newest first
    ASSERT_CONTAINS(rows[0], "300");
    ASSERT_CONTAINS(rows[2], "2026-06-12");   // oldest last
}

// ---- Test 3: maxRows caps the output ----------------------------------------
TEST("savings_daily: maxRows caps output") {
    std::map<std::string, int64_t> by_day{
        {"2026-06-10", 1}, {"2026-06-11", 2}, {"2026-06-12", 3},
        {"2026-06-13", 4}, {"2026-06-14", 5}};
    auto rows = formatDailySavingsRows(by_day, 2);
    ASSERT_EQ((int)rows.size(), 2);
    ASSERT_CONTAINS(rows[0], "2026-06-14");   // still newest-first within cap
    ASSERT_CONTAINS(rows[1], "2026-06-13");
}

// ---- Test 4: maxRows <= 0 -> empty ------------------------------------------
TEST("savings_daily: non-positive maxRows yields no rows") {
    std::map<std::string, int64_t> by_day{{"2026-06-14", 5}};
    ASSERT_EQ((int)formatDailySavingsRows(by_day, 0).size(), 0);
}

// ---- tool_invocations savings: raw and saved use one estimator --------------
static void addInvocation(icmg::core::Db& db, int64_t ts, const std::string& tool,
                          int64_t raw, int64_t filtered, int64_t savedTokens) {
    db.run("CREATE TABLE IF NOT EXISTS tool_invocations ("
           "timestamp INTEGER, tool_name TEXT, raw_bytes INTEGER, "
           "filtered_bytes INTEGER, saved_tokens INTEGER)");
    db.run("INSERT INTO tool_invocations VALUES (?,?,?,?,?)",
           {std::to_string(ts), tool, std::to_string(raw),
            std::to_string(filtered), std::to_string(savedTokens)});
}

TEST("savings_daily: invocation savings never exceed the raw size") {
    icmg::core::Db db(":memory:");
    // The token counter said 1200 saved, but the raw output is only 1000 by bytes/4.
    addInvocation(db, 1000, "run", 4000, 400, 1200);
    auto all = invocationSavings(db, 0, kInvocationsAll);
    ASSERT_EQ((int)all.size(), 1);
    ASSERT_EQ((long long)all[0].raw_tokens, 1000LL);
    ASSERT_EQ((long long)all[0].saved_tokens, 900LL);
    ASSERT_EQ((long long)all[0].actualTokens(), 100LL);
}

TEST("savings_daily: rows that did not filter save nothing") {
    icmg::core::Db db(":memory:");
    addInvocation(db, 1000, "agent", 8000, 400, 0);   // prompt vs reply, no filter
    addInvocation(db, 1000, "manual", 4000, 0, 0);    // filtered size not recorded
    addInvocation(db, 1000, "run", 400, 800, 5);      // output grew
    auto all = invocationSavings(db, 0, kInvocationsAll);
    ASSERT_EQ((int)all.size(), 1);
    ASSERT_EQ((long long)all[0].calls, 3LL);
    ASSERT_EQ((long long)all[0].saved_tokens, 0LL);
    ASSERT_EQ((long long)all[0].actualTokens(), 3100LL);
}

TEST("savings_daily: per-tool and per-day views add up to the total") {
    icmg::core::Db db(":memory:");
    addInvocation(db, 1000, "run", 4000, 400, 1200);
    addInvocation(db, 1000 + 86400, "bash", 8000, 4000, 1100);
    addInvocation(db, 10, "run", 4000, 0, 1000);      // before the cutoff
    auto tools = invocationSavings(db, 500, kInvocationsByTool);
    auto days  = invocationSavings(db, 500, kInvocationsByDay);
    ASSERT_EQ((int)tools.size(), 2);
    ASSERT_EQ(tools[0].group, std::string("bash"));   // most saved first
    ASSERT_EQ((long long)(tools[0].saved_tokens + tools[1].saved_tokens), 1900LL);
    ASSERT_EQ((int)days.size(), 2);
    ASSERT_EQ((long long)(days[0].saved_tokens + days[1].saved_tokens), 1900LL);
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
