#include "doctor_perf.hpp"

#include "../core/db.hpp"
#include "../core/memory_visibility.hpp"
#include "../core/path_utils.hpp"
#include "../core/proc_tree.hpp"
#include "../graph/graph_memory_copies.hpp"
#include "../imem/memory_store.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <ostream>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#endif

namespace fs = std::filesystem;

namespace icmg::cli {

namespace {

constexpr char kIcmgExe[] = "icmg.exe";
constexpr char kGitExe[] = "git.exe";
// Ordinary words, so the scorer has matches to rank in any project.
constexpr char kProbeQuery[] = "fix error config build test";
constexpr int  kProbeLimit = 5;

ProcTrouble troubleOf(const core::ProcSample& p, const PerfLimits& lim) {
    if (p.suspended && p.age_s >= lim.suspended_age_s) return ProcTrouble::Suspended;
    if (p.cpu_s >= lim.runaway_cpu_s && p.cpu_s >= p.age_s * lim.runaway_share)
        return ProcTrouble::Runaway;
    return ProcTrouble::None;
}

// Resident processes legitimately outlive their parent.
std::set<unsigned long> residentPids(const std::vector<core::ProcSample>& procs) {
    std::set<unsigned long> keep;
#ifdef _WIN32
    keep.insert(GetCurrentProcessId());
    for (const auto& p : procs)
        if (core::proc_tree::isDetached(p.pid)) keep.insert(p.pid);
#else
    (void)procs;
#endif
    std::vector<fs::path> dirs{fs::path(core::icmgGlobalDir())};
    for (const char* var : {"USERPROFILE", "HOME"})
        if (const char* home = std::getenv(var)) dirs.push_back(fs::path(home) / ".icmg");
    for (const auto& dir : dirs)
        for (const char* name : {"service.pid", "rule-daemon.pid", "daemon.pid"}) {
            unsigned long pid = 0;
            std::ifstream f(dir / name);
            if (f >> pid) keep.insert(pid);
        }
    return keep;
}

}  // namespace

std::vector<ProcFinding> judgeProcesses(const std::vector<core::ProcSample>& procs,
                                        const std::set<unsigned long>& keep,
                                        const PerfLimits& lim) {
    std::vector<ProcFinding> out;
    for (const auto& p : procs) {
        const ProcTrouble t = troubleOf(p, lim);
        if (t == ProcTrouble::None) continue;
        out.push_back({p, t, p.name == kIcmgExe && !p.parent_alive && !keep.count(p.pid)});
    }
    return out;
}

MemoryPerf measureMemory(core::Db& db) {
    MemoryPerf m;
    db.query("SELECT COUNT(*) FROM " ICMG_VISIBLE_MEMORY, {}, [&](const core::Row& r) {
        if (!r.empty()) m.rows = std::atoi(r[0].c_str());
    });
    m.graph_copies = graph::countGraphCopies(db);

    // recallAsOf: same load and scoring as recall, but no cache and no writes.
    imem::MemoryStore store(db);
    const auto t0 = std::chrono::steady_clock::now();
    store.recallAsOf(kProbeQuery, (int64_t)std::time(nullptr), kProbeLimit);
    m.recall_ms = (int)std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0).count();
    return m;
}

PerfReport reportProcesses(const std::vector<ProcFinding>& found, bool kill_stuck,
                           bool verbose, std::ostream& out) {
    PerfReport r;
    for (const auto& f : found) {
        ++r.issues;
        out << "  [!] " << f.proc.name << " PID " << f.proc.pid
            << (f.trouble == ProcTrouble::Runaway ? " is using a lot of CPU" : " is suspended")
            << " (CPU " << (long long)f.proc.cpu_s << " s, age "
            << (long long)(f.proc.age_s / 60) << " min"
            << (f.proc.parent_alive ? "" : ", its parent is gone") << ")\n";
        if (!f.killable) {
            out << "      left alone: in use, resident, or not an icmg process\n";
        } else if (!kill_stuck) {
            out << "      stop it with: icmg doctor --kill-stuck\n";
        } else if (core::terminateSample(f.proc)) {
            ++r.fixed;
            out << "      stopped\n";
        } else {
            out << "      could not stop it (already gone, or started as Administrator)\n";
        }
    }
    if (found.empty() && verbose) out << "  [ok] no stuck icmg or git process\n";
    return r;
}

PerfReport reportMemory(const MemoryPerf& m, bool verbose, std::ostream& out,
                        const PerfLimits& lim) {
    PerfReport r;
    if (m.recall_ms > lim.recall_ms) {
        ++r.issues;
        out << "  [!] recall is slow: " << m.recall_ms << " ms over " << m.rows
            << " memories (target " << lim.recall_ms << " ms)\n";
    } else if (verbose && m.recall_ms >= 0) {
        out << "  [ok] recall: " << m.recall_ms << " ms over " << m.rows << " memories\n";
    }
    if (m.graph_copies >= lim.graph_copies) {
        ++r.issues;
        out << "  [!] " << m.graph_copies << " of " << m.rows
            << " memories are old file copies\n"
               "      remove them (a backup is made first) with: icmg graph update\n";
    }
    return r;
}

PerfReport runPerfChecks(core::Db* db, bool kill_stuck, bool verbose, std::ostream& out) {
    const auto procs = core::sampleProcesses({kIcmgExe, kGitExe});
    PerfReport total = reportProcesses(judgeProcesses(procs, residentPids(procs)),
                                       kill_stuck, verbose, out);
    if (db) {
        try {
            total.issues += reportMemory(measureMemory(*db), verbose, out).issues;
        } catch (const std::exception& e) {
            ++total.issues;
            out << "  [!] memory speed could not be measured: " << e.what() << "\n";
        }
    }
    return total;
}

}  // namespace icmg::cli
