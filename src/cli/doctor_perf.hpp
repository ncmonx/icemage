#pragma once
// `icmg doctor` performance checks: is icmg itself slow or stuck?
// Judging is pure and separate from reading the system, so it can be tested.
#include "../core/proc_sample.hpp"

#include <iosfwd>
#include <set>
#include <string>
#include <vector>

namespace icmg::core { class Db; }

namespace icmg::cli {

struct PerfLimits {
    double runaway_cpu_s = 300;      // CPU seconds used ...
    double runaway_share = 0.5;      // ... and this much of one core over its life
    double suspended_age_s = 60;     // a just-started process may be suspended briefly
    int    recall_ms = 1000;         // v2.35 target for recall
    int    graph_copies = 100;       // old file copies in memory worth a cleanup
};
inline constexpr PerfLimits kPerfLimits{};

enum class ProcTrouble { None, Runaway, Suspended };

struct ProcFinding {
    core::ProcSample proc;
    ProcTrouble      trouble = ProcTrouble::None;
    bool             killable = false;
};

// `keep` = pids that are never killable: this process, service, daemons.
// Killable = a stuck icmg.exe whose parent is gone, so nobody waits for it.
std::vector<ProcFinding> judgeProcesses(const std::vector<core::ProcSample>& procs,
                                        const std::set<unsigned long>& keep,
                                        const PerfLimits& lim = kPerfLimits);

struct MemoryPerf {
    int recall_ms = -1;      // -1 = not measured
    int rows = 0;
    int graph_copies = 0;
};

// Times an uncached recall without touching usage counts or query history.
MemoryPerf measureMemory(core::Db& db);

struct PerfReport {
    int issues = 0;
    int fixed = 0;
};

PerfReport reportProcesses(const std::vector<ProcFinding>& found, bool kill_stuck,
                           bool verbose, std::ostream& out);
PerfReport reportMemory(const MemoryPerf& m, bool verbose, std::ostream& out,
                        const PerfLimits& lim = kPerfLimits);

// Everything above against the live system. `db` may be null.
PerfReport runPerfChecks(core::Db* db, bool kill_stuck, bool verbose, std::ostream& out);

}  // namespace icmg::cli
