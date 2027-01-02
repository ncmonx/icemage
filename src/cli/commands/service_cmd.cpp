// v1.1.0 Task 6.5: `icmg service` — resident daemon manager.
//
// Subcommands:
//   start        Spawn detached `icmg service run`
//   stop         Signal running daemon to exit
//   status       Show PID + last-tick per task
//   run          Blocking ticker loop (invoked by launcher VBS)
//   install      Schedule logon-trigger task → wscript //B //Nologo service.vbs
//   uninstall    Remove logon-trigger task
//
// One daemon per user session. Replaces 5 per-project scheduled tasks
// with 1 logon-trigger. Internal ticker runs commands in-process via
// Registry<BaseCommand>::create → zero subprocess fork → no popup flash.

#include "../base_command.hpp"
#include "../../core/registry.hpp"
#include "../../core/path_utils.hpp"
#include "../../core/service_loop.hpp"
#include "../../core/service_install.hpp"
#include "../../core/exec_utils.hpp"
#include "../../core/process_stop.hpp"
#include "../../core/spawn_detached.hpp"   // v2.34.11: handle-free service spawn

#include <nlohmann/json.hpp>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using nlohmann::json;

namespace icmg::cli {

class ServiceCommand : public BaseCommand {
public:
    std::string name()        const override { return "service"; }
    std::string description() const override {
        return "Resident daemon: ticks backup/maintain/mirror/sentinel in-process";
    }

    void usage() const override {
        std::cout <<
            "Usage: icmg service <action>\n\n"
            "Actions:\n"
            "  start        Spawn detached daemon\n"
            "  stop         Signal running daemon to exit\n"
            "  status       Show PID + last-tick per task\n"
            "  run          Blocking ticker loop (invoked by launcher)\n"
            "  install      Schedule logon-trigger task (Windows)\n"
            "  uninstall    Remove logon-trigger task\n";
    }

    int run(const std::vector<std::string>& args) override {
        if (args.empty() || hasFlag(args, "--help")) { usage(); return 0; }
        const std::string& sub = args[0];
        if (sub == "run")       return doRun();
        if (sub == "start")     return doStart();
        if (sub == "stop")      return doStop();
        if (sub == "status")    return doStatus();
        if (sub == "install")   return doInstall();
        if (sub == "uninstall") return doUninstall();
        std::cerr << "icmg service: unknown action '" << sub << "'\n";
        return 1;
    }

private:
    int doRun() {
        core::ServiceLoop loop;
        return loop.run();
    }

    int doStart() {
        // v1.27.3: stop existing service first so post-upgrade the OLD
        // binary's service (still holding `Global\icmg-service-<USER>`
        // mutex from CreateMutexA in service_loop.cpp) gets terminated
        // before we spawn the new binary's service. Without this step,
        // `update --apply` left the OLD pid still running — popup-killer
        // thread + cron tick + exec_server pipe all stayed on the stale
        // binary until next user logon.
        // v2.35.2: a service we cannot stop keeps the mutex, so a new one would
        // exit at once. Say so instead of claiming a restart.
        int64_t pid = 0;
        const core::StopState st =
            core::stopFromPidFile(core::servicePidPath(), kServiceImagePrefix, pid);
        if (isStillThere(st)) {
            reportStillThere(st, pid);
            return 1;
        }
        if (st == core::StopState::Stopped)
            std::cout << "icmg service: stopped old PID " << pid << "\n";

        // Spawn THIS binary's `service run` fully detached. v2.34.11: was
        // `cmd /c start /B icmg service run` via safeExecShell, which (a) let
        // the service inherit our stdio + the capture pipe, so a piped caller
        // (`icmg service start | cat`, agent shells) waited until the service
        // died, (b) put it in safeExec's job, so the 2 s silence kill could
        // take the fresh service down, and (c) ran whatever `icmg` was on PATH.
        if (!core::spawnDetached({core::selfExePath(), "service", "run"})) {
            std::cerr << "icmg service: spawn failed\n";
            return 1;
        }
        std::cout << "icmg service: spawn requested\n";
        return 0;
    }

    int doStop() {
        int64_t pid = 0;
        const core::StopState st =
            core::stopFromPidFile(core::servicePidPath(), kServiceImagePrefix, pid);
        switch (st) {
            case core::StopState::Stopped:
                std::cout << "icmg service: stopped PID " << pid << "\n";
                return 0;
            case core::StopState::NotRunning:
                std::cout << "icmg service: not running"
                          << (pid > 0 ? " (removed stale PID file)" : " (no PID file)") << "\n";
                return 0;
            case core::StopState::NotOurs:
                std::cout << "icmg service: not running (PID " << pid
                          << " now belongs to another program; left alone)\n";
                return 0;
            case core::StopState::BadPidFile:
                std::cerr << "icmg service: bad PID file\n";
                return 1;
            case core::StopState::Denied:
            case core::StopState::StillRunning:
                break;
        }
        reportStillThere(st, pid);
        return 1;
    }

    // Service programs are icmg / icmg-core (.exe).
    static constexpr const char* kServiceImagePrefix = "icmg";

    static bool isStillThere(core::StopState st) {
        return st == core::StopState::Denied || st == core::StopState::StillRunning;
    }

    static void reportStillThere(core::StopState st, int64_t pid) {
        std::cerr << "icmg service: PID " << pid << " is still running";
        if (st == core::StopState::Denied)
            std::cerr << " (access denied: it was started with higher rights).\n"
                         "  Run `icmg service stop` from an elevated terminal";
        else
            std::cerr << " after " << core::kProcessStopWaitMs / 1000 << " s.\n"
                         "  Check again with `icmg service status`";
        std::cerr << ".\n";
    }

    int doStatus() {
        fs::path pidf = core::servicePidPath();
        if (!fs::exists(pidf)) {
            std::cout << "  running: no\n";
            return 0;
        }
        long long pid = 0;
        { std::ifstream f(pidf); f >> pid; }
        // v1.18.0: validate PID alive — pidfile alone is false positive
        // after taskkill / crash.
        if (!core::processRunning(pid)) {
            std::cout << "  running: no (stale pidfile pid=" << pid << ")\n";
            std::error_code ec;
            fs::remove(pidf, ec);
            return 0;
        }
        std::cout << "  running: yes\n  pid:     " << pid << "\n";

        std::ifstream sf(core::serviceStatePath());
        if (!sf) return 0;
        json j;
        try { sf >> j; } catch (...) { return 0; }
        if (!j.contains("tasks") || !j["tasks"].is_object()) return 0;
        std::cout << "  last-tick:\n";
        int64_t now = (int64_t)std::time(nullptr);
        for (auto& [k, v] : j["tasks"].items()) {
            int64_t ts = v.value("last_success", 0LL);
            std::cout << "    " << k << ": " << (ts ? std::to_string(now - ts) + "s ago" : "never");
            // #324: show the last run's result when it was not a success.
            std::string res = v.value("last_result", std::string());
            if (!res.empty() && res != "ok") {
                int64_t run = v.value("last_run", 0LL);
                std::cout << " (last run " << (run ? std::to_string(now - run) + "s ago" : "?")
                          << ": " << res << ")";
            }
            std::cout << "\n";
        }
        return 0;
    }

    int doInstall() {
        std::string err;
        bool ok = core::installResidentService(&err);
        if (!ok) {
            std::cerr << "icmg service install: " << err << "\n";
            return 1;
        }
#ifdef _WIN32
        std::cout << "icmg service: logon-trigger registered (icmg-service)\n";
#else
        std::cout << "icmg service install: POSIX no-op (systemd/launchd out of scope)\n";
#endif
        int removed = core::cleanupLegacySchtasks();
        if (removed > 0)
            std::cout << "icmg service: cleaned " << removed << " legacy schtasks\n";
        return 0;
    }

    int doUninstall() {
#ifdef _WIN32
        std::string cmd = "MSYS_NO_PATHCONV=1 schtasks /Delete /TN \"icmg-service\" /F";
        auto r = core::safeExecShell(cmd, true, 5000);
        return r.exit_code;
#else
        std::cout << "icmg service uninstall: POSIX no-op.\n";
        return 0;
#endif
    }
};

ICMG_REGISTER_COMMAND("service", ServiceCommand);

} // namespace icmg::cli
