#include "detector.hpp"
#include "command_shape.hpp"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace icmg::tkil {

Detector::Detector() {
    // Order matters — first match wins
    patterns_ = {
        // Git
        {"git log",    CmdType::GitLog},
        {"git diff",   CmdType::GitLog},
        {"git show",   CmdType::GitLog},
        {"git status", CmdType::GitLog},

        // Package managers (before build to catch "npm install" before "npm run build")
        {"npm install",  CmdType::PackageManager},
        {"npm ci",       CmdType::PackageManager},
        {"yarn install", CmdType::PackageManager},
        {"yarn add",     CmdType::PackageManager},
        {"pnpm install", CmdType::PackageManager},
        {"pip install",  CmdType::PackageManager},
        {"pip3 install", CmdType::PackageManager},
        {"gem install",  CmdType::PackageManager},
        {"cargo add",    CmdType::PackageManager},
        {"go get",       CmdType::PackageManager},

        // v1.21.3 (F3): per-language dedicated filters — these match BEFORE
        // the generic Build/Test patterns below (first-match wins).
        {"cargo build",      CmdType::Rust},
        {"cargo check",      CmdType::Rust},
        {"cargo run",        CmdType::Rust},
        {"cargo test",       CmdType::Rust},
        {"go build",         CmdType::Go},
        {"go test",          CmdType::Go},
        {"go run",           CmdType::Go},
        {"go vet",           CmdType::Go},
        {"mvn ",             CmdType::Java},
        {"mvnw ",            CmdType::Java},
        {"./mvnw",           CmdType::Java},
        {"gradle ",          CmdType::Java},
        {"gradlew ",         CmdType::Java},
        {"./gradlew",        CmdType::Java},
        {"dotnet build",     CmdType::Dotnet},
        {"dotnet publish",   CmdType::Dotnet},
        {"dotnet test",      CmdType::Dotnet},
        {"dotnet restore",   CmdType::Dotnet},
        {"msbuild",          CmdType::Dotnet},
        {"swift build",      CmdType::Swift},
        {"swift test",       CmdType::Swift},
        {"swift run",        CmdType::Swift},
        {"xcodebuild",       CmdType::Swift},
        {"kotlinc",          CmdType::Kotlin},

        // Build (generic — for cmake/make/ninja/npm/yarn that don't have
        // dedicated filters).
        {"cmake",          CmdType::Build},
        {"make",           CmdType::Build},
        {"ninja",          CmdType::Build},
        {"npm run build",  CmdType::Build},
        {"yarn build",     CmdType::Build},

        // Test (generic JS/Python; lang-specific test commands routed above)
        {"npm test",     CmdType::Test},
        {"npm run test", CmdType::Test},
        {"yarn test",    CmdType::Test},
        {"pytest",       CmdType::Test},
        {"python -m pytest", CmdType::Test},
        {"jest",         CmdType::Test},
        {"mocha",        CmdType::Test},

        // Dedicated test/compile/lint reporters (more specific than generic Test)
        {"vitest",       CmdType::Vitest},
        {"npx vitest",   CmdType::Vitest},
        {"pnpm vitest",  CmdType::Vitest},
        {"playwright test", CmdType::Playwright},
        {"npx playwright",  CmdType::Playwright},
        {"pnpm playwright", CmdType::Playwright},
        {"tsc",          CmdType::Tsc},
        {"npx tsc",      CmdType::Tsc},
        {"pnpm tsc",     CmdType::Tsc},
        {"yarn tsc",     CmdType::Tsc},
        {"eslint",       CmdType::Lint},
        {"npx eslint",   CmdType::Lint},
        {"pnpm eslint",  CmdType::Lint},
        {"ruff check",   CmdType::Lint},
        {"ruff ",        CmdType::Lint},
        {"cargo clippy", CmdType::Rust},
        {"golangci-lint",CmdType::Go},
        {"dotnet format",CmdType::Lint},
        {"prettier",     CmdType::Lint},
        {"black ",       CmdType::Lint},
        {"flake8",       CmdType::Lint},
        {"mypy ",        CmdType::Lint},

        // Search
        {"grep",   CmdType::Search},
        {"rg ",    CmdType::Search},
        {"ag ",    CmdType::Search},
        {"find ",  CmdType::Search},
        {"fd ",    CmdType::Search},

        // v1.20.4 (F6): logs commands route to log-dedup filter — order
        // matters; these match BEFORE generic "docker build"/"docker-compose"
        // because vector lookup walks in declaration order (longest specific).
        {"docker compose logs", CmdType::Logs},
        {"docker-compose logs", CmdType::Logs},
        {"docker logs",         CmdType::Logs},
        {"kubectl logs",        CmdType::Logs},
        {"journalctl",          CmdType::Logs},

        // Docker
        {"docker build",   CmdType::Docker},
        {"docker-compose", CmdType::Docker},
        {"docker compose", CmdType::Docker},

        // GitHub CLI (2026-07-10): `gh api` emits pretty-printed JSON with
        // zero prior filter coverage -- see gh_filter.cpp for the fix.
        {"gh api",     CmdType::Gh},
        {"gh pr",      CmdType::Gh},
        {"gh issue",   CmdType::Gh},
        {"gh release", CmdType::Gh},
        {"gh run",     CmdType::Gh},
        {"gh repo",    CmdType::Gh},
        {"gh gist",    CmdType::Gh},
        {"gh workflow",CmdType::Gh},

        // DB CLIs (Phase 21 Task 5c). Schema dumps fall through to Default
        // so the full output is preserved (mysqldump etc. produce DDL the
        // user usually wants verbatim).
        {"sqlcmd",   CmdType::Db},
        {"osql",     CmdType::Db},
        {"mysql ",   CmdType::Db},
        {"mariadb ", CmdType::Db},
        {"psql ",    CmdType::Db},

        // Runtime / scripting interpreters — output usually short for trivia
        // (--version, --help) but long stack traces on error. Use Test filter
        // strategy (capture failures, summary on success).
        {"node ",     CmdType::Test},
        {"node.exe",  CmdType::Test},
        {"deno ",     CmdType::Test},
        {"bun ",      CmdType::Test},
        {"ts-node ",  CmdType::Test},
        {"tsx ",      CmdType::Test},
        {"python ",   CmdType::Test},
        {"python3 ",  CmdType::Test},
        {"py ",       CmdType::Test},
        {"ruby ",     CmdType::Test},
        {"php ",      CmdType::Test},
        {"java ",     CmdType::Test},
        {"perl ",     CmdType::Test},
        {"lua ",      CmdType::Test},
        {"dotnet run",CmdType::Test},
        {"go run",    CmdType::Test},

        // Listing / streaming — pass through default (head50 + tail20 cap).
        {"ls ",       CmdType::Default},
        {"dir ",      CmdType::Default},
        {"tree ",     CmdType::Default},
        {"cat ",      CmdType::Default},
        {"head ",     CmdType::Default},
        {"tail ",     CmdType::Default},
        {"wc ",       CmdType::Default},
        {"sort ",     CmdType::Default},
        {"uniq ",     CmdType::Default},
        {"awk ",      CmdType::Default},
        {"sed ",      CmdType::Default},
        {"printf ",   CmdType::Default},
        {"echo ",     CmdType::Default},
        {"curl ",     CmdType::Default},
        {"wget ",     CmdType::Default},
    };
}

// Filters that keep only errors/summaries. They may run on a chain with unknown
// commands, but not on one where another step prints content of its own.
static bool isNoiseType(CmdType t) {
    switch (t) {
        case CmdType::Search: case CmdType::GitLog: case CmdType::Gh:
        case CmdType::Db:     case CmdType::Default: return false;
        default: return true;
    }
}

CmdType Detector::detect(const std::string& command) const {
    std::string cmd = trimSpace(command);

    // 2026-07-07: classify what a shell wrapper runs, not the wrapper itself
    // (`"C:\\Program Files\\Git\\bin\\bash.exe" -c "..."`).
    std::string inner;
    if (unwrapShellC(cmd, inner)) cmd = inner;

    // 2026-07-08: unwrap `powershell`/`pwsh -File <script>` wrappers by
    // reading the SCRIPT's content and classifying that instead. Found while
    // investigating why a sibling project's savings-dashboard still sat at
    // ~33-40% even after the bash -c fix above: a companion agent
    // harness (a DIFFERENT codebase from icmg) writes the real command to a
    // temp .ps1 file and runs it as
    // `powershell -NoProfile -ExecutionPolicy Bypass -File <temp>\run.ps1`.
    // Confirmed in production: 3511 invocations of this exact shape, 12.7MB
    // raw (excluding one already-fixed 472MB outlier), only ~38% filtered.
    // Unlike bash -c, the real command lives in a FILE, not the command
    // string -- but detect() runs BEFORE execution (Tkil::runFiltered calls
    // detect() first, executes later), so the script is normally still on
    // disk. Best-effort: if the file is gone/unreadable, degrade silently to
    // whatever the wrapper string itself would classify as (Default) --
    // never throw, never behave worse than before this fix.
    {
        std::string lc = cmd;
        std::transform(lc.begin(), lc.end(), lc.begin(), ::tolower);
        bool is_ps = (lc.rfind("powershell", 0) == 0) || (lc.rfind("pwsh", 0) == 0);
        if (is_ps) {
            size_t fpos = lc.find(" -file ");
            if (fpos != std::string::npos) {
                std::string rest = cmd.substr(fpos + 7);
                while (!rest.empty() && rest.front() == ' ') rest.erase(rest.begin());
                bool quoted = !rest.empty() && rest.front() == '"';
                std::string path;
                if (quoted) {
                    size_t end = rest.find('"', 1);
                    path = (end == std::string::npos) ? rest.substr(1) : rest.substr(1, end - 1);
                } else {
                    size_t sp = rest.find(' ');
                    path = (sp == std::string::npos) ? rest : rest.substr(0, sp);
                }
                if (!path.empty()) {
                    std::error_code ec;
                    if (std::filesystem::exists(path, ec) && !ec) {
                        std::ifstream f(path, std::ios::binary);
                        if (f) {
                            std::ostringstream ss;
                            ss << f.rdbuf();
                            std::string script = ss.str();
                            while (!script.empty() &&
                                   (script.back() == '\n' || script.back() == '\r' || script.back() == ' '))
                                script.pop_back();
                            size_t start = 0;
                            while (start < script.size() && (script[start] == ' ' || script[start] == '\n' || script[start] == '\r'))
                                ++start;
                            if (start > 0) script.erase(0, start);
                            if (!script.empty()) return classifyStage(script).first;
                        }
                    }
                }
            }
        }
    }

    // v2.36 B2: every step of a chain counts. A filter built for one command
    // must not run over the output of another: it would drop it silently. Mixed
    // chains use Default, which marks every cut.
    bool found = false;
    int steps = 0;
    CmdType type = CmdType::Default;
    for (auto& p : splitPipelines(cmd)) {
        if (isSetupStep(p)) continue;
        auto [t, known] = classifyStage(outputStage(p));
        ++steps;
        if (!found) { type = t; found = true; continue; }
        if (t == type || (isNoiseType(type) && (!known || isNoiseType(t)))) continue;
        return CmdType::Default;
    }
    // The git filter picks ONE format (log, diff, status) for all the output.
    if (steps > 1 && type == CmdType::GitLog) return CmdType::Default;
    return type;
}

std::pair<CmdType, bool> Detector::classifyStage(const std::string& stage) const {
    const std::string low = lowerAscii(normalizeGitFlags(stage));
    for (auto& p : patterns_) {
        const std::string pat = lowerAscii(p.prefix);
        if (low.rfind(pat, 0) == 0 || low.rfind("sudo " + pat, 0) == 0 || low.rfind("time " + pat, 0) == 0)
            return {p.type, true};
    }
    return {CmdType::Default, false};
}

} // namespace icmg::tkil
