#pragma once
// #324: how the resident service runs one task -- out of process, time-boxed.
//
// Before #324 every task (and every per-project cron chore) ran IN-PROCESS via
// cmd->run() with no deadline, and service-state.json was written only after
// the whole batch. One hung task (maintain -> `icmg memory consolidate`) froze
// the tick for hours: every last-tick kept ageing, the service held its DB
// handles, and every other icmg call queued behind it.
//
// Now each task is a child `icmg <cmd> <args...>` run through safeExec with a
// wall budget: on expiry the child (and its tree, on Windows) is killed, the
// result is recorded, and the loop moves on. A timed-out task is not retried
// until its interval passes again, so a task that always hangs costs one
// budget per interval instead of wedging the loop.

#include <cstdint>
#include <string>
#include <vector>

namespace icmg::core::service_tasks {

// Wall budget per task, in ms. maintain does the heavy lifting (consolidate,
// vacuum); everything else should finish in seconds.
inline constexpr int kDefaultWallMs  = 10 * 60 * 1000;
inline constexpr int kMaintainWallMs = 30 * 60 * 1000;
inline constexpr int kChoreWallMs    = 15 * 60 * 1000;

// last_result values in service-state.json.
inline constexpr const char* kResultOk      = "ok";
inline constexpr const char* kResultFailed  = "failed";
inline constexpr const char* kResultTimeout = "timeout";

struct TaskSpec {
    const char* name;            // service-state.json key + log label
    int         interval_secs;
    const char* cmd_name;        // icmg subcommand
    std::vector<std::string> argv;
    int         wall_ms = kDefaultWallMs;
};

// The resident schedule.
std::vector<TaskSpec> defaultTasks();

// Due when the interval has passed since the last RUN (success, failure or
// timeout alike) -- last_run, falling back to last_success for state files
// written before #324.
bool isDue(int64_t now, int64_t last_run, int interval_secs);

// argv for the child: { exe, cmd_name, args... }.
std::vector<std::string> childArgv(const std::string& exe, const std::string& cmd_name,
                                   const std::vector<std::string>& args);

// Split a cron chore ("graph update --quiet") on spaces/tabs.
std::vector<std::string> tokenizeChore(const std::string& chore);

struct RunOutcome {
    const char* result = kResultFailed;  // one of kResult*
    int         exit_code = -1;
    int64_t     duration_ms = 0;
};

// Map an ExecResult-like triple to an outcome (pure, for tests).
RunOutcome classify(bool spawned, bool timed_out, int exit_code, int64_t duration_ms);

// Run `icmg <cmd_name> <args...>` (this executable) in the current directory
// under `wall_ms`. Never throws.
RunOutcome runChild(const std::string& cmd_name, const std::vector<std::string>& args,
                    int wall_ms);

}  // namespace icmg::core::service_tasks
