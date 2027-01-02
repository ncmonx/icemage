// Phase 57: `icmg doctor` — diagnose + auto-fix common drift.
//
// Goes one step beyond `health` (read-only check). Doctor actively repairs:
//   - Missing project hooks → re-run `init --install-hooks --force`
//   - Orphaned `.bak` / `.pending-restart` from stalled updates → archive / clean
//   - Stale sayless hook (no last-trigger after 30d but flag ON) → reinstall
//   - Strict flag set globally but project hooks NOT in strict mode → reinstall strict
//   - DB integrity FAIL → suggest backup + reindex (does NOT auto-modify DB)
//   - Missing bundled DLLs alongside icmg.exe → re-fetch via `update --apply`
//
// Default: report + apply safe fixes. `--dry-run` to preview only.

#include "../base_command.hpp"
#include "../../core/registry.hpp"
#include "../../core/config.hpp"
#include "../../core/db.hpp"
#include "../../core/exec_utils.hpp"
#include "../../wasm/wasm_runtime.hpp"
#include "../../core/command_suggest.hpp"   // feature-map M4: near-dup command check
#include "../registry_docs.hpp"
#include "../doctor_perf.hpp"                // v2.36: stuck processes, slow recall
#include "../../core/dll_probe.hpp"          // doctor --deps: name missing module (err126)
#include "../../core/nul_sweep.hpp"           // doctor: sweep stray `nul` files (2026-07-16)
#ifdef _WIN32
  #include <windows.h>
#endif
#include "../../core/win_api_utf8.hpp"  // moduleFileNameUtf8 (#285)
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace icmg::cli {

class DoctorCommand : public BaseCommand {
public:
    std::string name()        const override { return "doctor"; }
    std::string description() const override {
        return "Diagnose + auto-fix common config drift";
    }

    void usage() const override {
        std::cout <<
            "Usage: icmg doctor [options]\n\n"
            "Checks and (by default) repairs:\n"
            "  - Missing project hooks (.claude/hooks/icmg-*.sh)\n"
            "  - Orphaned .bak / .pending-restart files from stalled updates\n"
            "  - Stale sayless hook trigger (>30d) when sayless ON\n"
            "  - Strict flag global ON but project hooks not in strict mode\n"
            "  - Missing bundled DLLs next to icmg.exe (Windows)\n"
            "  - Stray `nul` files (cwd, home, ~/bin) from the daemon redirect bug\n"
            "  - Stuck icmg/git processes, slow recall, old file copies in memory\n"
            "    (reported only)\n\n"
            "Options:\n"
            "  --dry-run      Report only; apply no fixes\n"
            "  --kill-stuck   Also stop stuck icmg processes whose parent is gone\n"
            "  --verbose      Print details for OK checks too\n";
    }

    int run(const std::vector<std::string>& args) override {
        if (hasFlag(args, "--help")) { usage(); return 0; }

        // --deps: dependency probe. Names the module behind a Windows err126
        // (e.g. a Vulkan ICD / system DLL absent on a headless Server) WITHOUT
        // Process Monitor or admin -- loads each bundled DLL + walks its PE
        // imports + reports which imported DLLs do not resolve on THIS machine.
        if (hasFlag(args, "--deps")) {
            std::string exeDir = ".";
#ifdef _WIN32
            std::string p = icmg::core::moduleFileNameUtf8();
            if (!p.empty()) { auto s = p.find_last_of("\\/");
                      if (s != std::string::npos) exeDir = p.substr(0, s); }
#endif
            std::vector<std::string> cands = {
                "ggml-vulkan.dll", "ggml-cpu.dll", "ggml-base.dll", "ggml.dll",
                "llama.dll", "onnxruntime.dll", "onnxruntime_providers_shared.dll",
                "vulkan-1.dll", "libcrypto-3-x64.dll",
                "libtree-sitter-0.26.dll", "wasmtime.dll", "libzstd.dll"
            };
            auto probes = core::probeBundledDlls(exeDir, cands);
            std::cout << "=== icmg doctor --deps (probe dir: " << exeDir << ") ===\n";
            int bad = 0;
            for (const auto& p : probes) {
                if (!p.present) continue;  // not part of this build's bundle
                if (p.loaded && p.missingImports.empty()) {
                    std::cout << "  OK    " << p.dll << "\n";
                } else {
                    ++bad;
                    std::cout << "  FAIL  " << p.dll;
                    if (!p.loaded) std::cout << "  (load error " << p.err << ")";
                    std::cout << "\n";
                    for (const auto& m : p.missingImports)
                        std::cout << "          -> MISSING: " << m << "\n";
                }
            }
            if (probes.empty())
                std::cout << "  (dependency probe is Windows-only)\n";
            else if (bad == 0)
                std::cout << "  all bundled DLLs load and their imports resolve.\n";
            else
                std::cout << "\n  " << bad << " DLL(s) with unresolved imports -- the MISSING\n"
                             "  lines are the modules absent on THIS machine (the err126 cause).\n";
            return bad == 0 ? 0 : 1;
        }

        bool dry  = hasFlag(args, "--dry-run");
        bool verb = hasFlag(args, "--verbose");

        std::cout << "icmg doctor — " << (dry ? "diagnose only" : "diagnose + auto-fix") << "\n";
        int issues = 0, fixed = 0;

        // 1. Project hooks present?
        fs::path root  = fs::current_path();
        fs::path hooks = root / ".claude" / "hooks";
        if (!fs::exists(hooks)) {
            ++issues;
            // #277 bug 2: say which directory was checked -- doctor works on
            // the current directory, not on a registered project root.
            std::cout << "  ! [hooks] " << hooks.generic_string()
                      << " missing -- run `icmg init` there, or run `icmg doctor` from the project root.\n";
        } else {
            const char* required[] = {
                "icmg-bash-rewrite.sh", "icmg-shrink-read.sh",
                "icmg-cap-output.sh", "icmg-sayless-prompt.sh", nullptr
            };
            int miss = 0;
            for (int i = 0; required[i]; ++i) {
                if (!fs::exists(hooks / required[i])) ++miss;
            }
            if (miss > 0) {
                ++issues;
                std::cout << "  ! [hooks] " << miss << " hook script(s) missing.\n";
                if (!dry) {
                    fixed += runInitInstallHooks() ? 1 : 0;
                }
            } else if (verb) {
                std::cout << "  ✓ [hooks] all 4 required scripts present\n";
            }
        }

        // 2. Strict flag global ON but project hooks not strict?
        fs::path strict_flag = homeDir() / ".icmg" / "strict.flag";
        bool strict_on = fs::exists(strict_flag);
        if (strict_on) {
            fs::path settings = root / ".claude" / "settings.local.json";
            if (fs::exists(settings)) {
                std::ifstream sf(settings);
                std::string content((std::istreambuf_iterator<char>(sf)), {});
                if (content.find("ICMG_SHRINK_STRICT=1") == std::string::npos) {
                    ++issues;
                    std::cout << "  ! [strict] global ON but project hooks NOT in strict mode.\n";
                    if (!dry) {
                        fixed += runInitInstallHooks(/*strict=*/true) ? 1 : 0;
                    }
                } else if (verb) {
                    std::cout << "  ✓ [strict] global ON, project hooks in strict mode\n";
                }
            }
        } else if (verb) {
            std::cout << "  ✓ [strict] global OFF\n";
        }

        // 3. Stale .bak / .pending-restart from stalled upgrade
        auto self = selfPath();
        if (!self.empty()) {
            fs::path bak = self; bak += ".bak";
            fs::path pending = self.parent_path() / ".pending-restart";
            if (fs::exists(bak)) {
                auto age_days = ageDays(bak);
                if (age_days > 7) {
                    ++issues;
                    std::cout << "  ! [update] orphan " << bak.filename().string()
                              << " (" << age_days << "d old) — archiving.\n";
                    if (!dry) {
                        std::error_code ec;
                        fs::path archive = bak; archive += ".archived";
                        fs::rename(bak, archive, ec);
                        if (!ec) ++fixed;
                    }
                } else if (verb) {
                    std::cout << "  ✓ [update] .bak present (" << age_days << "d old, kept)\n";
                }
            }
            if (fs::exists(pending)) {
                auto age_days = ageDays(pending);
                if (age_days > 1) {
                    ++issues;
                    std::cout << "  ! [update] stale .pending-restart ("
                              << age_days << "d old) — removing.\n";
                    if (!dry) {
                        std::error_code ec;
                        fs::remove(pending, ec);
                        if (!ec) ++fixed;
                    }
                }
            }
        }

        // 4. Sayless flag ON but no recent trigger?
        fs::path sayless_flag = homeDir() / ".icmg" / "sayless.flag";
        if (fs::exists(sayless_flag)) {
            fs::path last = homeDir() / ".icmg" / "sayless-last-trigger.txt";
            if (!fs::exists(last)) {
                ++issues;
                std::cout << "  ! [sayless] flag ON but never fired — hook likely missing.\n";
                if (!dry) {
                    bool ok = runInitInstallHooks();
                    fixed += ok ? 1 : 0;
                    if (ok) {
                        // Stamp last-trigger so doctor doesn't re-warn until hook actually fires
                        std::ofstream ts(last);
                        ts << "reinstalled\n";
                    }
                }
            } else {
                auto age_days = ageDays(last);
                if (age_days > 30) {
                    std::cout << "  ⓘ [sayless] last trigger " << age_days
                              << "d ago — re-verify hook in `.claude/settings.local.json`\n";
                } else if (verb) {
                    std::cout << "  ✓ [sayless] last fire " << age_days << "d ago\n";
                }
            }
        }

        // 5. Bundled DLLs next to icmg.exe (Windows only)
#ifdef _WIN32
        if (!self.empty()) {
            fs::path dir = self.parent_path();
            // MSVC ship bundle (matches release zip). NOTE: the old list named
            // MinGW DLLs (libtree-sitter/wasmtime/libzstd) that the MSVC build
            // static-links and does NOT ship -> false "missing" reports. These
            // are the real runtime DLLs icmg.exe + ggml/llama need.
            const char* dlls[] = {
                "ggml.dll", "ggml-base.dll", "ggml-cpu.dll", "ggml-vulkan.dll",
                "llama.dll", "vulkan-1.dll", "onnxruntime.dll",
                "onnxruntime_providers_shared.dll", "libwinpthread-1.dll",
                "libcrypto-3-x64.dll", nullptr
            };
            int dll_miss = 0, dll_have = 0;
            for (int i = 0; dlls[i]; ++i) {
                if (fs::exists(dir / dlls[i])) ++dll_have; else ++dll_miss;
            }
            if (dll_miss > 0) {
                ++issues;
                std::cout << "  ! [dlls] " << dll_miss << " bundled DLL(s) missing -- "
                          << "re-extract the release zip (update --apply does NOT refetch "
                          << "DLLs). Run `icmg doctor --deps` to name unresolved modules.\n";
                // No auto-fix: requires the release zip; may need user confirm.
            } else if (verb) {
                std::cout << "  [ok] [dlls] all " << dll_have << " bundled DLLs present\n";
            }
        }
#endif

        // 5b. WASM runtime (dynamic-loaded wasmtime; optional, graceful-degrade)
        {
            std::string werr;
            if (icmg::wasm::wasmRuntimeAvailable(werr)) {
                if (verb) std::cout << "  [ok] [wasm] runtime available (skill modules enabled)\n";
            } else {
                std::cout << "  [info] [wasm] runtime unavailable: " << werr
                          << " (WASM skill filters disabled)\n";
            }
        }

        // 6. DB integrity (read-only)
        try {
            auto& cfg = core::Config::instance();
            std::string db_path = cfg.projectDbPath(".");
            if (fs::exists(db_path)) {
                core::Db db(db_path);
                std::string ok = "?";
                db.query("PRAGMA integrity_check", {},
                         [&](const core::Row& r){ if (!r.empty()) ok = r[0]; });
                if (ok != "ok") {
                    ++issues;
                    std::cout << "  ! [db] integrity FAIL — DB corrupt.\n"
                              << "    1) `icmg mirror failover` (instant; if mirror exists)\n"
                              << "    2) `icmg backup list` then `icmg backup restore latest`\n"
                              << "    3) If neither: copy " << db_path
                              << " then `icmg backup integrity` to confirm.\n";
                } else if (verb) {
                    std::cout << "  ✓ [db] integrity ok\n";
                }
            }
        } catch (...) {
            ++issues;
            std::cout << "  ! [db] open failed (locked or corrupt)\n";
        }

        // 6b. DB WRITE probe (issue #222): on some headless Server SKUs the
        // encrypted write side crashes err126 while every read works — so a
        // read-only doctor reported "all passed" on a host where `icmg context`
        // (stale-rescan = write) was broken. Exercise the write path with a
        // rolled-back transaction: no persistent change, same crypto/IV code.
        try {
            auto& cfg = core::Config::instance();
            std::string db_path = cfg.projectDbPath(".");
            if (fs::exists(db_path)) {
                core::Db db(db_path);
                db.run("BEGIN IMMEDIATE", {});
                db.run("CREATE TABLE IF NOT EXISTS _doctor_write_probe(x)", {});
                db.run("INSERT INTO _doctor_write_probe(x) VALUES (1)", {});
                db.run("ROLLBACK", {});
                if (verb) std::cout << "  ✓ [db] write probe ok\n";
            }
        } catch (const std::exception& e) {
            ++issues;
            std::cout << "  ! [db] WRITE probe failed — reads work but writes crash on\n"
                         "    this host (err126 class: graph update / context rescan will\n"
                         "    fail). Error: " << e.what() << "\n";
        } catch (...) {
            ++issues;
            std::cout << "  ! [db] WRITE probe failed (unknown error) — graph update /\n"
                         "    context rescan will fail on this host.\n";
        }

        // 7. [commands] feature-map M4: near-duplicate command detector. Catches
        // an accidental dup command (same purpose, two registrations) -- durable
        // anti-dup that does not rely on the build-time reflex rule.
        {
            auto dups = core::findNearDuplicateCommands(registryDocs(), 0.72);
            if (dups.empty()) {
                if (verb) std::cout << "  [ok] [commands] no near-duplicate commands\n";
            } else {
                ++issues;
                std::cout << "  ! [commands] " << dups.size()
                          << " near-duplicate pair(s) -- extend, don't duplicate:\n";
                size_t shown = 0;
                for (const auto& d : dups) {
                    if (shown++ >= 5) { std::cout << "      ... (" << (dups.size()-5) << " more)\n"; break; }
                    std::cout << "      icmg " << d.a << " ~ icmg " << d.b
                              << " (" << (int)(d.score*100) << "%)  -> icmg map " << d.a << "\n";
                }
            }
        }

        // 8. [nul] stray-nul file sweep (2026-07-16). The daemon / safeExecShell
        // stray-nul bug created literal files named `nul` when a Windows `>nul`
        // redirect ran under bash (which treats `nul` as an ordinary filename,
        // not the null device). The spawn fixes stop NEW ones; this removes any
        // leftovers scattered in the cwd, home, and ~/bin (a bare `nul` on PATH
        // actively breaks tooling). Removed even in default mode (safe: the name
        // can only be an artifact); --dry-run reports without deleting.
        {
            std::vector<fs::path> sweepDirs = { fs::current_path() };
            fs::path home = homeDir();
            sweepDirs.push_back(home);
            sweepDirs.push_back(home / "bin");
            auto hits = core::sweepStrayNulFiles(sweepDirs, /*remove=*/!dry);
            if (!hits.empty()) {
                ++issues;
                std::cout << "  ! [nul] " << hits.size()
                          << " stray `nul` file(s)" << (dry ? " found:" : " removed:") << "\n";
                for (const auto& p : hits) std::cout << "      " << p << "\n";
                if (!dry) ++fixed;
            } else if (verb) {
                std::cout << "  [ok] [nul] no stray nul files\n";
            }
        }

        // 9. Is icmg itself slow or stuck? Stopping a process needs --kill-stuck.
        {
            std::unique_ptr<core::Db> db;
            try {
                const std::string db_path = core::Config::instance().projectDbPath(".");
                if (fs::exists(db_path)) db = std::make_unique<core::Db>(db_path);
            } catch (...) {
                // already reported by the [db] checks above
            }
            const PerfReport perf = runPerfChecks(
                db.get(), !dry && hasFlag(args, "--kill-stuck"), verb, std::cout);
            issues += perf.issues;
            fixed += perf.fixed;
        }

        // Summary
        std::cout << "\n";
        if (issues == 0) {
            std::cout << "icmg doctor: all checks passed.\n";
        } else if (dry) {
            std::cout << "icmg doctor: " << issues << " issue(s) found (dry-run; no changes applied).\n";
            std::cout << "  Re-run without --dry-run to apply fixes.\n";
        } else {
            std::cout << "icmg doctor: " << issues << " issue(s) found, "
                      << fixed << " auto-fixed.\n";
            if (fixed < issues) {
                std::cout << "  " << (issues - fixed) << " require manual action (see above).\n";
            }
        }
        return issues == 0 ? 0 : (fixed == issues ? 0 : 1);
    }

private:
    static fs::path homeDir() {
        const char* h = std::getenv("USERPROFILE");
        if (!h) h = std::getenv("HOME");
        return fs::path(h ? h : ".");
    }

    static fs::path selfPath() {
#ifdef _WIN32
        std::string self = icmg::core::moduleFileNameUtf8();
        if (self.empty()) return {};
        return fs::path(self);
#else
        std::error_code ec;
        return fs::canonical("/proc/self/exe", ec);
#endif
    }

    static int ageDays(const fs::path& p) {
        std::error_code ec;
        auto ftime = fs::last_write_time(p, ec);
        if (ec) return -1;
        auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
            ftime - decltype(ftime)::clock::now() + std::chrono::system_clock::now());
        auto now = std::chrono::system_clock::now();
        auto diff = std::chrono::duration_cast<std::chrono::hours>(now - sctp).count();
        return (int)(diff / 24);
    }

    bool runInitInstallHooks(bool strict = false) {
        auto self = selfPath();
        if (self.empty()) return false;
        std::string cmd = "\"" + self.string() + "\" init --install-hooks --force "
                          "--no-agents --no-embedder --no-scan";
        if (strict) cmd += " --strict-read";
        auto res = core::safeExecShell(cmd, true, 15000);
        if (res.exit_code == 0) {
            std::cout << "    → hooks reinstalled" << (strict ? " (strict mode)" : "") << "\n";
            return true;
        }
        std::cout << "    → reinstall FAILED (exit=" << res.exit_code << ")\n";
        return false;
    }
};

ICMG_REGISTER_COMMAND("doctor", DoctorCommand);

} // namespace icmg::cli
