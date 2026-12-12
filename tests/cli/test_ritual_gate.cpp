// Post-change ritual gate — pure-core unit tests (TDD-first, 2026-06-11).
// Positive-side enforcement: after a code change the 5-sync ritual is owed
// until the REQUIRED steps (graph/store/wflog) are observed.

#include "../test_main.hpp"
#include "../../src/cli/ritual_gate.hpp"

using namespace icmg::cli;

TEST("ritual: no change -> never owed") {
    RitualState s;                       // changed = false
    auto v = evaluateRitual(s);
    ASSERT_FALSE(v.owed);
    ASSERT_TRUE(v.missing.empty());
}

TEST("ritual: change with nothing done -> owed, both required missing") {
    RitualState s; s.changed = true;
    auto v = evaluateRitual(s);
    ASSERT_TRUE(v.owed);
    ASSERT_EQ(v.missing.size(), (size_t)2);   // store + wflog
}

TEST("ritual: change + both required done -> satisfied") {
    RitualState s; s.changed = true;
    s.done = {RitualStep::Store, RitualStep::Wflog};
    auto v = evaluateRitual(s);
    ASSERT_FALSE(v.owed);
    ASSERT_TRUE(v.missing.empty());
}

TEST("ritual: advisory steps (graph/zone/verify) do NOT satisfy required") {
    RitualState s; s.changed = true;
    s.done = {RitualStep::Graph, RitualStep::Zone, RitualStep::Verify};
    auto v = evaluateRitual(s);
    ASSERT_TRUE(v.owed);
    ASSERT_EQ(v.missing.size(), (size_t)2);   // still owes store + wflog
}

TEST("ritual: partial -> only the missing required step reported") {
    RitualState s; s.changed = true;
    s.done = {RitualStep::Store};
    auto v = evaluateRitual(s);
    ASSERT_TRUE(v.owed);
    ASSERT_EQ(v.missing.size(), (size_t)1);
    ASSERT_EQ((int)v.missing[0], (int)RitualStep::Wflog);
}

TEST("ritual: stepForCommand maps the five syncs") {
    ASSERT_TRUE(stepForCommand("graph", "update").has_value());
    ASSERT_EQ((int)stepForCommand("graph", "update").value(), (int)RitualStep::Graph);
    ASSERT_EQ((int)stepForCommand("store", "").value(),        (int)RitualStep::Store);
    ASSERT_EQ((int)stepForCommand("memoir", "add").value(),    (int)RitualStep::Store);
    ASSERT_EQ((int)stepForCommand("known-issue", "add").value(),(int)RitualStep::Store);
    ASSERT_EQ((int)stepForCommand("wflog", "save").value(),    (int)RitualStep::Wflog);
    ASSERT_EQ((int)stepForCommand("verify", "").value(),       (int)RitualStep::Verify);
    ASSERT_EQ((int)stepForCommand("zone", "add").value(),      (int)RitualStep::Zone);
}

TEST("ritual: stepForCommand ignores ritual-neutral commands") {
    ASSERT_FALSE(stepForCommand("context", "foo.cpp").has_value());
    ASSERT_FALSE(stepForCommand("recall", "q").has_value());
    ASSERT_FALSE(stepForCommand("graph", "symbol").has_value());  // not "update"
}

TEST("ritual: stepName round-trips the labels") {
    ASSERT_EQ(ritualStepName(RitualStep::Graph),  std::string("graph-update"));
    ASSERT_EQ(ritualStepName(RitualStep::Store),  std::string("store"));
    ASSERT_EQ(ritualStepName(RitualStep::Wflog),  std::string("wflog"));
    ASSERT_EQ(ritualStepName(RitualStep::Verify), std::string("verify"));
    ASSERT_EQ(ritualStepName(RitualStep::Zone),   std::string("zone"));
}

// ---- parseSyncStepsFromCommandLine ----------------------------------------
// The recorder bug (2026-06-12, known-issue #33370): the Bash hook only saw the
// FIRST token of a command and only if it started literally with `icmg ` — so
// `RAW=1 icmg store` (env prefix) and `icmg store && icmg wflog` (chained)
// never recorded, and the Stop-hook ritual gate misfired forever. These pin the
// pure parser that fixes both: strip leading VAR= prefixes + scan all segments.

// ---- per-session state key (bug:ritual-gate-false-positive) ---------------
TEST("ritual session key: flag beats hook beats env") {
    ASSERT_EQ(chooseRitualSessionKey("f1", "h1", "e1"), std::string("f1"));
    ASSERT_EQ(chooseRitualSessionKey("", "h1", "e1"),   std::string("h1"));
    ASSERT_EQ(chooseRitualSessionKey("", "", "e1"),     std::string("e1"));
    ASSERT_EQ(chooseRitualSessionKey("", "", ""),       std::string(""));
}

TEST("ritual session key: sanitized to a safe file name") {
    ASSERT_EQ(sanitizeRitualSessionKey("../a b/c:d"), std::string("abcd"));
    ASSERT_EQ(sanitizeRitualSessionKey("30e6d652-1a_x"), std::string("30e6d652-1a_x"));
    ASSERT_EQ(sanitizeRitualSessionKey(std::string(100, 'a')).size(), (size_t)64);
    // all-junk input falls through to the next source
    ASSERT_EQ(chooseRitualSessionKey("///", "h1", ""), std::string("h1"));
}

TEST("ritual parse: plain single sync command") {
    auto v = parseSyncStepsFromCommandLine("icmg store --topic x \"y\"");
    ASSERT_EQ(v.size(), (size_t)1);
    ASSERT_EQ((int)v[0], (int)RitualStep::Store);
}

TEST("ritual parse: strips VAR= env prefix (RAW=1 icmg ...)") {
    auto v = parseSyncStepsFromCommandLine("RAW=1 icmg wflog save --goal g");
    ASSERT_EQ(v.size(), (size_t)1);
    ASSERT_EQ((int)v[0], (int)RitualStep::Wflog);
}

TEST("ritual parse: chained store && wflog records BOTH in order") {
    auto v = parseSyncStepsFromCommandLine(
        "icmg store --topic x \"y\" && icmg wflog save --goal g");
    ASSERT_EQ(v.size(), (size_t)2);
    ASSERT_EQ((int)v[0], (int)RitualStep::Store);
    ASSERT_EQ((int)v[1], (int)RitualStep::Wflog);
}

TEST("ritual parse: pipe-to-head still detects the sync command") {
    auto v = parseSyncStepsFromCommandLine("icmg store --topic x \"y\" 2>&1 | head -2");
    ASSERT_EQ(v.size(), (size_t)1);
    ASSERT_EQ((int)v[0], (int)RitualStep::Store);
}

TEST("ritual parse: non-icmg + ritual-neutral icmg yield nothing") {
    auto v = parseSyncStepsFromCommandLine(
        "grep foo bar && icmg recall q && icmg context f.cpp");
    ASSERT_TRUE(v.empty());
}

TEST("ritual parse: dedups repeated step (store + memoir both -> Store once)") {
    auto v = parseSyncStepsFromCommandLine("icmg store -t a x && icmg memoir add y");
    ASSERT_EQ(v.size(), (size_t)1);
    ASSERT_EQ((int)v[0], (int)RitualStep::Store);
}

TEST("ritual parse: graph update + store + wflog all captured in order") {
    auto v = parseSyncStepsFromCommandLine(
        "icmg graph update ; icmg store -t a x ; icmg wflog save --goal g");
    ASSERT_EQ(v.size(), (size_t)3);
    ASSERT_EQ((int)v[0], (int)RitualStep::Graph);
    ASSERT_EQ((int)v[1], (int)RitualStep::Store);
    ASSERT_EQ((int)v[2], (int)RitualStep::Wflog);
}

TEST("ritual parse: icmg.exe basename (Windows) still detected") {
    auto v = parseSyncStepsFromCommandLine("icmg.exe wflog save --goal g");
    ASSERT_EQ(v.size(), (size_t)1);
    ASSERT_EQ((int)v[0], (int)RitualStep::Wflog);
}

// #309: touch keyed `icemage-gui-45` (hook payload), store/wflog keyed
// `icemage-gui` (env) -> the gate must still see the steps.
TEST("ritual siblings: <id>-N and <id> are related, unrelated prefixes are not") {
    ASSERT_TRUE(ritualKeysRelated("icemage-gui-45", "icemage-gui"));
    ASSERT_TRUE(ritualKeysRelated("icemage-gui", "icemage-gui_7"));
    ASSERT_FALSE(ritualKeysRelated("icemage-gui", "icemage-gui"));
    ASSERT_FALSE(ritualKeysRelated("icemage-gui", "icemage-guix"));
    ASSERT_FALSE(ritualKeysRelated("abc", "xyz-abc"));
    ASSERT_FALSE(ritualKeysRelated("", "abc"));
}

TEST("ritual siblings: env-keyed steps written after the edit clear the gate") {
    RitualState own; own.changed = true;
    std::vector<RitualSibling> sibs{
        {"icemage-gui", true, {RitualStep::Store, RitualStep::Wflog, RitualStep::Verify}}};
    auto m = mergeRitualSiblings(own, "icemage-gui-45", "icemage-gui", sibs);
    ASSERT_FALSE(evaluateRitual(m).owed);
}

TEST("ritual siblings: stale sibling (older than the edit) does NOT count") {
    RitualState own; own.changed = true;
    std::vector<RitualSibling> sibs{{"icemage-gui", false, {RitualStep::Store, RitualStep::Wflog}}};
    ASSERT_TRUE(evaluateRitual(mergeRitualSiblings(own, "icemage-gui-45", "", sibs)).owed);
}

TEST("ritual siblings: an unrelated concurrent session never clears ours") {
    RitualState own; own.changed = true;
    std::vector<RitualSibling> sibs{{"other-session", true, {RitualStep::Store, RitualStep::Wflog}}};
    ASSERT_TRUE(evaluateRitual(mergeRitualSiblings(own, "icemage-gui-45", "icemage-gui", sibs)).owed);
}

TEST("ritual siblings: legacy shared file (old hook, no session) counts") {
    RitualState own; own.changed = true;
    std::vector<RitualSibling> sibs{{"", true, {RitualStep::Store, RitualStep::Wflog}}};
    ASSERT_FALSE(evaluateRitual(mergeRitualSiblings(own, "sess-1", "", sibs)).owed);
}
