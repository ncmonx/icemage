#include "../test_main.hpp"
#include "../../src/tkil/detector.hpp"
#include "../../src/core/cmd_densify.hpp"
#include "../../src/core/openssl_rng.hpp"
#include "../../src/core/hook_sanitize.hpp"
#include "../../src/core/ide_settings.hpp"
#include "../../src/graph/extractor/ruby_extract.hpp"
#include "../../src/graph/extractor/swift_extract.hpp"
#include "../../src/graph/extractor/kotlin_extract.hpp"
#include "../../src/graph/extractor/scala_extract.hpp"
#include "../../src/graph/extractor/lua_extract.hpp"
#include "../../src/graph/extractor/dart_extract.hpp"
#include <cstring>
#include <algorithm>
#include <filesystem>
#include <fstream>

using icmg::tkil::CmdType;
using icmg::tkil::Detector;
using icmg::core::densifyCommand;

// ---- Detector unit tests ---------------------------------------------------

TEST("detector: git log → GitLog") {
    Detector d;
    ASSERT_EQ(d.detect("git log --oneline"), CmdType::GitLog);
}

TEST("detector: git diff → GitLog") {
    Detector d;
    ASSERT_EQ(d.detect("git diff HEAD~1"), CmdType::GitLog);
}

TEST("detector: git show → GitLog") {
    Detector d;
    ASSERT_EQ(d.detect("git show abc123"), CmdType::GitLog);
}

TEST("detector: git status → GitLog") {
    Detector d;
    ASSERT_EQ(d.detect("git status"), CmdType::GitLog);
}

TEST("detector: cargo build → Rust") {  // v1.21.3 (F3): dedicated lang filter
    Detector d;
    ASSERT_EQ(d.detect("cargo build --release"), CmdType::Rust);
}

TEST("detector: cmake build → Build") {
    Detector d;
    ASSERT_EQ(d.detect("cmake --build ."), CmdType::Build);
}

TEST("detector: make → Build") {
    Detector d;
    ASSERT_EQ(d.detect("make -j8"), CmdType::Build);
}

TEST("detector: cargo test → Rust") {  // v1.21.3 (F3): dedicated lang filter
    Detector d;
    ASSERT_EQ(d.detect("cargo test"), CmdType::Rust);
}

TEST("detector: go build → Go") {  // v1.21.3 (F3)
    Detector d;
    ASSERT_EQ(d.detect("go build ./..."), CmdType::Go);
}

TEST("detector: mvn package → Java") {  // v1.21.3 (F3)
    Detector d;
    ASSERT_EQ(d.detect("mvn package -DskipTests"), CmdType::Java);
}

TEST("detector: gradlew build → Java") {  // v1.21.3 (F3)
    Detector d;
    ASSERT_EQ(d.detect("./gradlew build"), CmdType::Java);
}

TEST("detector: dotnet build → Dotnet") {  // v1.21.3 (F3)
    Detector d;
    ASSERT_EQ(d.detect("dotnet build -c Release"), CmdType::Dotnet);
}

TEST("detector: swift build → Swift") {  // v1.21.3 (F3)
    Detector d;
    ASSERT_EQ(d.detect("swift build"), CmdType::Swift);
}

TEST("detector: kotlinc → Kotlin") {  // v1.21.3 (F3)
    Detector d;
    ASSERT_EQ(d.detect("kotlinc Main.kt"), CmdType::Kotlin);
}

TEST("detector: pytest → Test") {
    Detector d;
    ASSERT_EQ(d.detect("pytest tests/"), CmdType::Test);
}

TEST("detector: jest → Test") {
    Detector d;
    ASSERT_EQ(d.detect("jest --watch"), CmdType::Test);
}

TEST("detector: grep → Search") {
    Detector d;
    ASSERT_EQ(d.detect("grep -r pattern src/"), CmdType::Search);
}

TEST("detector: rg → Search") {
    Detector d;
    ASSERT_EQ(d.detect("rg --type cpp myFunc"), CmdType::Search);
}

TEST("detector: docker → Docker") {
    Detector d;
    ASSERT_EQ(d.detect("docker build -t myapp ."), CmdType::Docker);
}

TEST("detector: npm install → PackageManager") {
    Detector d;
    ASSERT_EQ(d.detect("npm install lodash"), CmdType::PackageManager);
}

TEST("detector: pip install → PackageManager") {
    Detector d;
    ASSERT_EQ(d.detect("pip install requests"), CmdType::PackageManager);
}

TEST("detector: unknown → Default") {
    Detector d;
    ASSERT_EQ(d.detect("ls -la"), CmdType::Default);
}

TEST("detector: empty → Default") {
    Detector d;
    ASSERT_EQ(d.detect(""), CmdType::Default);
}

// ---- shell-wrapper unwrapping (bash -c "...") ------------------------------
// Root cause (2026-07-07): commands routed through a shell wrapper --
// `"C:\Program Files\Git\bin\bash.exe" -c "grep -n foo bar"` -- never matched
// ANY pattern because detect() only prefix-matched the OUTER command string,
// which starts with the interpreter path, not the real inner command.
// Confirmed in production telemetry: 2206 invocations of this exact shape,
// 8.3MB raw, only 1.2% filtered (fell through to CmdType::Default every
// time) even though most of them were plainly `grep ...` inside.

TEST("detector: bash -c wrapper unwraps inner grep → Search") {
    Detector d;
    ASSERT_EQ(d.detect("bash -c \"grep -rn foo src/\""), CmdType::Search);
}

TEST("detector: full-path bash.exe -c wrapper unwraps inner grep → Search") {
    Detector d;
    ASSERT_EQ(d.detect(
        "\"C:\\Program Files\\Git\\bin\\bash.exe\" -c \"grep -n foo bar\""),
        CmdType::Search);
}

TEST("detector: bash -c wrapper with export-PATH preamble still finds real cmd") {
    // Exact production shape: `export PATH=...; <real command>` inside -c.
    Detector d;
    ASSERT_EQ(d.detect(
        "\"C:\\Program Files\\Git\\bin\\bash.exe\" -c "
        "\"export PATH=\\\"/usr/bin:/mingw64/bin:$PATH\\\"; grep -rn foo bar\""),
        CmdType::Search);
}

TEST("detector: sh -c wrapper unwraps inner git log → GitLog") {
    Detector d;
    ASSERT_EQ(d.detect("sh -c \"git log --oneline\""), CmdType::GitLog);
}

TEST("detector: bash -c wrapper with no recognizable inner command → Default (no regression)") {
    Detector d;
    ASSERT_EQ(d.detect("bash -c \"icmg store --topic foo bar\""), CmdType::Default);
}

TEST("detector: plain (non-wrapped) command unaffected by wrapper unwrap logic") {
    Detector d;
    ASSERT_EQ(d.detect("grep -rn foo src/"), CmdType::Search);
}

// ---- compound commands and pipelines (v2.36 B2) ----------------------------
// Measured over 30 days: every wrapped call starts with an `export PATH=...;`
// preamble, and many continue with `cd X &&` or chain several commands. Only
// the first command used to decide the filter, so a filter could drop the
// output of the others without a word.

static std::string wrapped(const std::string& inner) {
    return "\"C:\\Program Files\\Git\\bin\\bash.exe\" -c "
           "\"export PATH=\\\"/usr/bin:/mingw64/bin:\\$PATH\\\"; " + inner + "\"";
}

TEST("detector shape: cd and assignment prefixes do not hide the real command") {
    Detector d;
    ASSERT_EQ(d.detect(wrapped("cd /c/x && cmake --build build")), CmdType::Build);
    ASSERT_EQ(d.detect("cd \"/c/my dir\" && grep -rn foo ."), CmdType::Search);
    ASSERT_EQ(d.detect(wrapped("V=\\\"/c/a; b\\\"; grep -rn foo $V")), CmdType::Search);
    ASSERT_EQ(d.detect("H=$(git rev-parse HEAD); grep -rn foo ."), CmdType::Search);
}

TEST("detector shape: git flags inside a wrapper are normalized too") {
    Detector d;
    ASSERT_EQ(d.detect(wrapped("git -c safe.directory='*' diff --stat")), CmdType::GitLog);
}

TEST("detector shape: mixed content commands use the filter that marks its cuts") {
    Detector d;
    ASSERT_EQ(d.detect("git diff a.cpp; cat b.cpp"), CmdType::Default);
    ASSERT_EQ(d.detect("cmake --build build; tail -5 build.log"), CmdType::Default);
    ASSERT_EQ(d.detect("git log --oneline -3; git diff"), CmdType::Default);
    ASSERT_EQ(d.detect("gh api x\ngrep -n foo y"), CmdType::Default);
}

TEST("detector shape: same-kind chains and unknown followers keep their filter") {
    Detector d;
    ASSERT_EQ(d.detect("grep -n a x; echo ---; grep -n b y"), CmdType::Search);
    ASSERT_EQ(d.detect("cmake -B build && cmake --build build"), CmdType::Build);
    ASSERT_EQ(d.detect("cmake --build build && ctest --test-dir build"), CmdType::Build);
}

TEST("detector shape: a pipeline is classified by the stage that prints") {
    Detector d;
    ASSERT_EQ(d.detect("git diff | grep foo"), CmdType::Search);
    ASSERT_EQ(d.detect("gh run view 1 --log-failed 2>&1 | grep -i fail | head -40"), CmdType::Search);
    ASSERT_EQ(d.detect("git log | head -5"), CmdType::GitLog);
    ASSERT_EQ(d.detect("git diff | wc -l"), CmdType::Default);
}

TEST("detector shape: operators inside quotes, subshells and heredocs do not split") {
    Detector d;
    ASSERT_EQ(d.detect("grep -E \"a|b && c; d\" x"), CmdType::Search);
    ASSERT_EQ(d.detect("grep -E 'a|cat b; c' x"), CmdType::Search);
    ASSERT_EQ(d.detect("grep -n foo $(git ls-files; cat list)"), CmdType::Search);
    ASSERT_EQ(d.detect("python - <<EOF\nx = 1; y = 2\ngit diff\nEOF"), CmdType::Test);
    ASSERT_EQ(d.detect("find . -name x -exec ls {} \\;"), CmdType::Search);
}

TEST("detector shape: shell name later in the command does not break unwrapping") {
    Detector d;
    ASSERT_EQ(d.detect(wrapped("grep -n foo /c/Temp/bashshape.sh")), CmdType::Search);
    ASSERT_EQ(d.detect("bash -lc \"grep -rn foo src/\""), CmdType::Search);
}

// ---- shell-wrapper unwrapping (powershell -File <temp>.ps1) ---------------
// Root cause (2026-07-08): found while investigating why a sibling project's
// savings-dashboard still sat at ~33-40% even after the bash -c fix above.
// A companion agent harness (a DIFFERENT codebase, not icmg) writes the
// real command to a temp .ps1 file and runs it via
// `powershell -NoProfile -ExecutionPolicy Bypass -File <temp>\run.ps1` --
// same failure shape as bash -c, but the real command is in a FILE, not the
// command string itself. Confirmed in production: 3511 invocations of this
// exact shape, 12.7MB raw (excluding one already-fixed 472MB outlier), only
// ~38% filtered. Unlike the bash -c fix, this needs best-effort FILE I/O:
// detect() runs BEFORE the command executes (Tkil::runFiltered calls
// detect() at line 87, execution happens later at line 151), so the temp
// script file is still on disk at classification time in the normal case.
// Must degrade safely to Default if the file is gone/unreadable -- never
// crash, never behave worse than the pre-fix baseline.

TEST("detector: powershell -File <script> classifies by the SCRIPT's content") {
    std::string path = std::filesystem::temp_directory_path().string() + "/icmg_test_detector_ps1_a.ps1";
    { std::ofstream f(path); f << "grep -rn foo src/\n"; }
    Detector d;
    auto result = d.detect("powershell -NoProfile -ExecutionPolicy Bypass -File " + path);
    std::filesystem::remove(path);
    ASSERT_EQ(result, CmdType::Search);
}

TEST("detector: powershell -File wrapper with quoted path still unwraps") {
    std::string path = std::filesystem::temp_directory_path().string() + "/icmg_test_detector_ps1_b.ps1";
    { std::ofstream f(path); f << "git log --oneline\n"; }
    Detector d;
    auto result = d.detect("powershell -NoProfile -ExecutionPolicy Bypass -File \"" + path + "\"");
    std::filesystem::remove(path);
    ASSERT_EQ(result, CmdType::GitLog);
}

TEST("detector: powershell -File pointing at a MISSING file degrades to Default (no crash)") {
    Detector d;
    auto result = d.detect(
        "powershell -NoProfile -ExecutionPolicy Bypass -File "
        "C:\\Users\\Nobody\\AppData\\Local\\Temp\\icmg_test_definitely_missing_12345.ps1");
    ASSERT_EQ(result, CmdType::Default);
}

TEST("detector: pwsh -File also unwraps (not just powershell.exe)") {
    std::string path = std::filesystem::temp_directory_path().string() + "/icmg_test_detector_ps1_c.ps1";
    { std::ofstream f(path); f << "cargo build\n"; }
    Detector d;
    auto result = d.detect("pwsh -NoProfile -File " + path);
    std::filesystem::remove(path);
    ASSERT_EQ(result, CmdType::Rust);  // "cargo build" classifies as Rust, not generic Build
}

TEST("detector: non-powershell -File-shaped command unaffected (no false positive)") {
    Detector d;
    ASSERT_EQ(d.detect("grep -rn -File foo src/"), CmdType::Search);
}


// ---- Command densifier (pre-exec) -----------------------------------------
TEST("densify: git status -> porcelain+branch") {
    ASSERT_EQ(densifyCommand("git status"), std::string("git status --porcelain=v2 --branch"));
}
TEST("densify: git log -> oneline; pytest -> quiet/tb; tsc -> pretty false") {
    ASSERT_EQ(densifyCommand("git log"), std::string("git log --oneline"));
    ASSERT_EQ(densifyCommand("pytest tests/"), std::string("pytest tests/ -q --tb=line"));
    ASSERT_EQ(densifyCommand("tsc"), std::string("tsc --pretty false"));
    ASSERT_EQ(densifyCommand("pip list"), std::string("pip list --format=freeze"));
    ASSERT_EQ(densifyCommand("npm ls"), std::string("npm ls --depth=0"));
}
TEST("densify: idempotent + skips when user gave a conflicting flag") {
    // already-dense -> unchanged (idempotent)
    ASSERT_EQ(densifyCommand("git status --porcelain=v2 --branch"),
              std::string("git status --porcelain=v2 --branch"));
    ASSERT_EQ(densifyCommand("git log --oneline"), std::string("git log --oneline"));
    ASSERT_EQ(densifyCommand("pytest -v"), std::string("pytest -v"));   // explicit verbose wins
}
TEST("densify: bails on shell composition + leaves unknown commands alone") {
    ASSERT_EQ(densifyCommand("git status && echo hi"), std::string("git status && echo hi"));
    ASSERT_EQ(densifyCommand("echo $(git status)"), std::string("echo $(git status)"));
    ASSERT_EQ(densifyCommand("git status | head"), std::string("git status | head"));
    ASSERT_EQ(densifyCommand("ls -la"), std::string("ls -la"));         // no rule -> unchanged
}

// ---- OpenSSL RNG override (BCrypt) -- Server 2019 err126 root fix ----------
#if defined(_WIN32)
TEST("openssl_rng: bcryptFill yields entropy (non-zero, varies, n=0 ok)") {
    unsigned char a[32] = {0}, b[32] = {0};
    ASSERT_TRUE(icmg::core::bcryptFill(a, sizeof(a)));
    ASSERT_TRUE(icmg::core::bcryptFill(b, sizeof(b)));
    bool a_allzero = true; for (unsigned char c : a) if (c) { a_allzero = false; break; }
    ASSERT_FALSE(a_allzero);                       // real entropy, not zeros
    ASSERT_TRUE(std::memcmp(a, b, sizeof(a)) != 0); // two draws differ
    ASSERT_TRUE(icmg::core::bcryptFill(nullptr, 0)); // n=0 is a no-op success
}

TEST("openssl_rng: install routes OpenSSL RNG onto BCrypt") {
    ASSERT_TRUE(icmg::core::installBCryptOpenSSLRand());
}
#endif

// ---- hook_sanitize: drop dead python precompact-snapshot hook -------------
TEST("hook_sanitize: removes python snapshot cmd, keeps native, prunes empties") {
    auto cfg = nlohmann::json::parse(R"({
      "hooks": {
        "PreCompact": [
          { "hooks": [
              { "type": "command", "command": "python3 ~/.claude/hooks/icmg-precompact-snapshot.py" },
              { "type": "command", "command": "icmg hook precompact" }
          ]},
          { "hooks": [
              { "type": "command", "command": "python3 ~/.claude/hooks/icmg-precompact-snapshot.py" }
          ]}
        ]
      }
    })");
    int removed = icmg::core::removeStaleSnapshotHooks(cfg);
    ASSERT_EQ(removed, 2);
    // entry 1 keeps only the native command; entry 2 (now empty) is pruned.
    ASSERT_EQ((int)cfg["hooks"]["PreCompact"].size(), 1);
    ASSERT_EQ((int)cfg["hooks"]["PreCompact"][0]["hooks"].size(), 1);
    ASSERT_CONTAINS(cfg["hooks"]["PreCompact"][0]["hooks"][0]["command"].get<std::string>(), "icmg hook precompact");
}

TEST("hook_sanitize: ensureStatusLine adds when absent, never clobbers") {
    auto a = nlohmann::json::object();
    ASSERT_TRUE(icmg::core::ensureStatusLine(a, "icmg statusline"));
    ASSERT_CONTAINS(a["statusLine"]["command"].get<std::string>(), "icmg statusline");
    ASSERT_EQ(a["statusLine"]["type"].get<std::string>(), std::string("command"));
    // already has one -> untouched
    auto b = nlohmann::json::parse(R"({"statusLine":{"type":"command","command":"mybar"}})");
    ASSERT_FALSE(icmg::core::ensureStatusLine(b, "icmg statusline"));
    ASSERT_EQ(b["statusLine"]["command"].get<std::string>(), std::string("mybar"));
}

// 2026-06-10: .vscode/settings.json terminal file-link gate (B:/ popup #33001).
TEST("ide_settings: enableFileLinks off added when absent, never clobbers") {
    auto a = nlohmann::json::object();
    ASSERT_TRUE(icmg::core::ensureTerminalFileLinksOff(a));
    ASSERT_EQ(a["terminal.integrated.enableFileLinks"].get<std::string>(), std::string("off"));
    // already set (any value) -> untouched, returns false
    auto b = nlohmann::json::parse(R"({"terminal.integrated.enableFileLinks":"notRemote"})");
    ASSERT_FALSE(icmg::core::ensureTerminalFileLinksOff(b));
    ASSERT_EQ(b["terminal.integrated.enableFileLinks"].get<std::string>(), std::string("notRemote"));
}

TEST("hook_sanitize: no-op when no snapshot ref present") {
    auto cfg = nlohmann::json::parse(R"({"hooks":{"Stop":[{"hooks":[{"command":"icmg hook stop"}]}]}})");
    ASSERT_EQ(icmg::core::removeStaleSnapshotHooks(cfg), 0);
    ASSERT_EQ((int)cfg["hooks"]["Stop"].size(), 1);              // untouched
    auto empty = nlohmann::json::object();
    ASSERT_EQ(icmg::core::removeStaleSnapshotHooks(empty), 0);  // no hooks key
}

// ---- ruby extractor (new language) ----------------------------------------
TEST("ruby_extract: require/module/class/def -> imports/namespaces/classes/functions") {
    auto r = icmg::graph::extractRuby(
        "require 'json'\n"
        "require_relative '../lib/foo'\n"
        "module Billing\n"
        "  class Invoice < Base\n"
        "    def total; end\n"
        "    def self.create; end\n"
        "  end\n"
        "end\n");
    auto has = [](const std::vector<std::string>& v, const std::string& x) {
        return std::find(v.begin(), v.end(), x) != v.end();
    };
    ASSERT_TRUE(has(r.imports, "json"));
    ASSERT_TRUE(has(r.imports, "../lib/foo"));
    ASSERT_TRUE(has(r.namespaces, "Billing"));
    ASSERT_TRUE(has(r.classes, "Invoice"));
    ASSERT_TRUE(has(r.functions, "total"));
    ASSERT_TRUE(has(r.functions, "create"));     // def self.create
}

TEST("ruby_extract: empty + non-ruby content -> no symbols") {
    auto r = icmg::graph::extractRuby("");
    ASSERT_EQ((int)(r.imports.size() + r.classes.size() + r.functions.size()), 0);
}

static bool sym_has(const std::vector<std::string>& v, const std::string& x) {
    return std::find(v.begin(), v.end(), x) != v.end();
}

TEST("swift_extract: import/struct/class/func") {
    auto r = icmg::graph::extractSwift(
        "import Foundation\n"
        "struct Point { let x: Int }\n"
        "final class Service {\n"
        "  func run() {}\n"
        "  static func make() {}\n"
        "}\n");
    ASSERT_TRUE(sym_has(r.imports, "Foundation"));
    ASSERT_TRUE(sym_has(r.classes, "Point"));
    ASSERT_TRUE(sym_has(r.classes, "Service"));
    ASSERT_TRUE(sym_has(r.functions, "run"));
    ASSERT_TRUE(sym_has(r.functions, "make"));
}

TEST("kotlin_extract: package/import/class/fun") {
    auto r = icmg::graph::extractKotlin(
        "package com.app\n"
        "import kotlin.collections.List\n"
        "data class User(val id: Int)\n"
        "object Repo {\n"
        "  suspend fun fetch(): User? = null\n"
        "}\n");
    ASSERT_TRUE(sym_has(r.namespaces, "com.app"));
    ASSERT_TRUE(sym_has(r.imports, "kotlin.collections.List"));
    ASSERT_TRUE(sym_has(r.classes, "User"));
    ASSERT_TRUE(sym_has(r.classes, "Repo"));
    ASSERT_TRUE(sym_has(r.functions, "fetch"));
}

TEST("scala_extract: package/import/object/trait/def") {
    auto r = icmg::graph::extractScala(
        "package billing\n"
        "import scala.collection.mutable\n"
        "sealed trait Event\n"
        "case class Paid(amount: Int) extends Event\n"
        "object Ledger {\n"
        "  def post(e: Event): Unit = {}\n"
        "}\n");
    ASSERT_TRUE(sym_has(r.namespaces, "billing"));
    ASSERT_TRUE(sym_has(r.imports, "scala.collection.mutable"));
    ASSERT_TRUE(sym_has(r.classes, "Event"));
    ASSERT_TRUE(sym_has(r.classes, "Paid"));
    ASSERT_TRUE(sym_has(r.classes, "Ledger"));
    ASSERT_TRUE(sym_has(r.functions, "post"));
}

TEST("lua_extract: require + function forms") {
    auto r = icmg::graph::extractLua(
        "local json = require 'json'\n"
        "function M.greet(name) end\n"
        "local function helper() end\n"
        "Handler = function() end\n");
    ASSERT_TRUE(sym_has(r.imports, "json"));
    ASSERT_TRUE(sym_has(r.functions, "M.greet"));
    ASSERT_TRUE(sym_has(r.functions, "helper"));
    ASSERT_TRUE(sym_has(r.functions, "Handler"));
}

TEST("dart_extract: import/class/mixin/enum") {
    auto r = icmg::graph::extractDart(
        "import 'package:flutter/material.dart';\n"
        "abstract class Widget {}\n"
        "mixin Clickable {}\n"
        "enum Color { red, green }\n");
    ASSERT_TRUE(sym_has(r.imports, "package:flutter/material.dart"));
    ASSERT_TRUE(sym_has(r.classes, "Widget"));
    ASSERT_TRUE(sym_has(r.classes, "Clickable"));
    ASSERT_TRUE(sym_has(r.classes, "Color"));
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
