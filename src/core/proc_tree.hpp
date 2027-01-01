#pragma once
// v2.35: kill what a job object cannot. MSYS/Cygwin bash starts native
// programs with CREATE_BREAKAWAY_FROM_JOB whenever the job allows it, so on a
// timeout TerminateJobObject() took bash down and left the real worker running
// (`icmg memory consolidate`, 3+ CPU hours). The job has to keep allowing
// breakaway for spawnDetached() daemons, so a timeout also walks the
// parent-pid tree and kills the escapees, skipping marked daemons.

#include <functional>
#include <utility>
#include <vector>

namespace icmg::core::proc_tree {

using Pid = unsigned long;
using PidPair = std::pair<Pid, Pid>;  // {pid, parent pid}

// Pure: every descendant of `roots` in `procs`, parents before children, roots
// excluded. `accept(pid, parent)` false drops that process AND its subtree.
std::vector<Pid> selectDescendants(const std::vector<PidPair>& procs,
                                   const std::vector<Pid>& roots,
                                   const std::function<bool(Pid, Pid)>& accept);

#ifdef _WIN32
// Mark a just-started process (HANDLE) as a deliberate daemon. The mark is a
// named event whose only handle lives in that process, so it goes away with it.
bool markDetached(void* process, Pid pid);
bool isDetached(Pid pid);

// Open handles to the live descendants of a process. Collect BEFORE killing
// the root: a dead parent breaks the chain.
class Descendants {
public:
    explicit Descendants(Pid root);
    ~Descendants();
    Descendants(const Descendants&) = delete;
    Descendants& operator=(const Descendants&) = delete;

    const std::vector<Pid>& pids() const { return pids_; }
    // Terminate them all, plus any child they started since collection.
    void kill(unsigned exit_code);

private:
    bool collect();  // true when something new was found
    Pid root_;
    std::vector<Pid>   pids_;
    std::vector<void*> handles_;  // parallel to pids_; held so pids stay unique
};
#endif

}  // namespace icmg::core::proc_tree
