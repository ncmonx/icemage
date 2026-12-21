// #324: out-of-process, time-boxed service tasks. See service_tasks.hpp.
#include "service_tasks.hpp"

#include "exec_utils.hpp"
#include "path_utils.hpp"

namespace icmg::core::service_tasks {

std::vector<TaskSpec> defaultTasks() {
    return {
        {"backup",         60 * 60,      "backup",         {"snapshot", "--note", "auto-hourly"}},
        {"backup-prune",   60 * 60,      "backup",         {"prune"}},
        {"maintain",       60 * 60 * 6,  "maintain",       {"run"}, kMaintainWallMs},
        {"mirror",         60 * 15,      "mirror",         {"sync"}},
        {"sentinel",       60 * 15,      "sentinel",       {"run", "--quiet"}},
        {"shadow-upgrade", 60 * 60 * 24, "shadow-upgrade", {"check"}},
    };
}

bool isDue(int64_t now, int64_t last_run, int interval_secs) {
    return now - last_run >= interval_secs;
}

std::vector<std::string> childArgv(const std::string& exe, const std::string& cmd_name,
                                   const std::vector<std::string>& args) {
    std::vector<std::string> v;
    v.reserve(args.size() + 2);
    v.push_back(exe);
    v.push_back(cmd_name);
    v.insert(v.end(), args.begin(), args.end());
    return v;
}

std::vector<std::string> tokenizeChore(const std::string& chore) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : chore) {
        if (c == ' ' || c == '\t') {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
        } else {
            cur += c;
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

RunOutcome classify(bool spawned, bool timed_out, int exit_code, int64_t duration_ms) {
    RunOutcome o;
    o.exit_code = exit_code;
    o.duration_ms = duration_ms;
    if (!spawned)        o.result = kResultFailed;
    else if (timed_out)  o.result = kResultTimeout;
    else if (exit_code == 0) o.result = kResultOk;
    else                 o.result = kResultFailed;
    return o;
}

RunOutcome runChild(const std::string& cmd_name, const std::vector<std::string>& args,
                    int wall_ms) {
    try {
        const std::string exe = selfExePath();
        if (exe.empty()) return classify(false, false, -1, 0);
        // No idle limit: a quiet task (vacuum, snapshot) is fine; only the
        // total runtime is capped.
        auto r = safeExec(childArgv(exe, cmd_name, args), /*merge_stderr=*/true,
                          /*timeout_ms=*/0, wall_ms);
        const bool spawned = !(r.exit_code == -1 && r.err.rfind("CreateProcess failed", 0) == 0);
        return classify(spawned, r.timed_out, r.exit_code, r.duration_ms);
    } catch (...) {
        return classify(false, false, -1, 0);
    }
}

}  // namespace icmg::core::service_tasks
