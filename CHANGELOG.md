# Changelog

All notable changes per release. Latest 5 detailed below; older versions: see
[GitHub Releases](https://github.com/ncmonx/icemage/releases). Each release ships
Linux + macOS (CI-built) and Windows binaries with SHA256 sidecars.

## v2.36.0

**icmg notices when it is slow or stuck itself.**

- `icmg doctor` has performance checks: icmg processes that are stuck or
  suspended, slow recall, and old file copies in memory. It only reports them.
  `icmg doctor --kill-stuck` stops a stuck `icmg.exe` whose parent is gone.
- `icmg run` picks its filter from the command that really prints. Before, the
  first word decided, so `cd src && grep ...` or `bash -c "..."` could get the
  wrong filter. The search filter now says how many lines it left out; it used
  to drop lines that were not matches without a word.
- `icmg find` reads all graph edges with one query instead of one per file or
  symbol. On the icemage repo it went from about 1.9 s to 1.4 s, with the same
  results.
- `icmg update` releases its lock before it starts the new service, which could
  cause a false "not up after 5000 ms". The updater that is already installed
  does this update, so the message may appear one last time.
- New tests fail when recall, context or find become much slower on a project
  with 30,000 notes and graph nodes.

## v2.35.3

**`icmg update` leaves temp and system folders alone.**

- Since v2.35.2 the hook refresh reaches every registered project. That
  included leftovers in temp folders and even `C:/Windows/System32`. Those are
  now skipped, and the output says how many.
- The filter belongs to the updater that is running, so it takes effect from
  the first update started by v2.35.3. To drop an old entry before that, run
  `icmg project remove <name>`; the folder itself stays.

## v2.35.2

**`icmg update` refreshes hooks in your other projects again, and
`icmg service stop` tells the truth.**

- On Windows with bash installed, `icmg update --apply` reported every other
  registered project as "skipped": the command was written for cmd.exe but ran
  in bash. It now runs without a shell, and a failure shows its reason. The
  time limit per project is 60 s (was 15 to 20 s).
- `icmg service stop` and `start` check that the old process is really gone.
  If access is denied or it is still running, they say so and return 1. A stale
  PID file that points at another program no longer stops that program.
- `icmg update` names the PID of the new service, or says that the old one is
  still running, instead of always printing "restarted".

## v2.35.1

**`icmg recall` is fast again when icmg-service runs as administrator.**

- On Windows, a normal process may not use the rule daemon of an elevated
  service. Every `recall` and `context` then tried twice to start a second
  daemon that could not win, and waited about 1.6 s. They now continue at once.
  Measured with an elevated service: `recall` 1.71 s to 0.23 s, `context`
  1.76 s to 0.26 s. The permissions of the daemon are unchanged.
- `icmg rule-daemon start`, `stop` and `status` now say that access is denied
  in this case, instead of "started" or "not running".

## v2.35.0

**icmg is light again on large projects.**

- `icmg recall` reads files from the code graph instead of from copies kept in
  memory, and splits each note into words once instead of three times. On a
  project with 36,000 memory rows the median went from 3.76 s to 0.26 s, and
  `icmg context` from about 5 s to 0.70 s. Most top-5 notes stay the same
  (92% over 40 past queries).
- The next `icmg graph scan` removes the old graph copies from memory once. It
  first writes a backup to `.icmg/backups`, which is never pruned
  automatically. `icmg backup restore` no longer prunes the snapshot it is
  restoring.
- `icmg memory consolidate` no longer compares every pair of notes. Only one
  runs per project at a time, and a search stops after 60 s and keeps what it
  found.
- A command timeout on Windows also stops programs started through MSYS bash.
- `icmg savings` no longer reports more than 100% saved: both sides now use the
  same token estimate.
- The internal file lock is created atomically, so two processes starting
  together cannot both get it.

## v2.34.13

**A command child is in its kill-on-close job from the moment it exists (#330).**

- v2.34.12 put the child in the job right after creating it, which left a
  window of a few microseconds where a parent killed at exactly that moment
  could still orphan a suspended child. On Windows 10+ the child is now
  created already inside the job (`PROC_THREAD_ATTRIBUTE_JOB_LIST`), so that
  window is gone. Older Windows keeps the previous create-then-assign path.

## v2.34.12

**No more suspended `git config user.email` processes (#328).**

- Every command child starts suspended so it can be put in a kill-on-timeout
  job before it runs. If icmg died between creating the child and resuming
  it (a hook torn down at exit, a killed host), the child stayed suspended
  forever. The job is now created with kill-on-close, so such a child dies
  with icmg; kill-on-close is cleared right after the resume, so normal
  background work of a child is not affected.
- The user identity (`ICMG_USER`, else git `user.email`) no longer spawns
  git: icmg reads the repo, global and XDG git config itself. It still asks
  git when the answer depends on something it does not parse (`[include]`,
  `[includeIf]`, `GIT_DIR`, worktrees, `GIT_CONFIG_*` env, or an email that
  is only in the system config).

## v2.34.11

**`icmg service start` returns at once, even when its output is piped.**

- It launched the service through `cmd /c start /B icmg service run`, so the
  service inherited the caller's stdio and capture pipe: a piped caller
  (`icmg service start | cat`, agent shells) hung until the service died. The
  new service also sat in the launcher's job, where the 2 s silence limit
  could kill it, and it ran whatever `icmg` was first on PATH. It now starts
  this binary fully detached (no inherited handles, outside the job).

## v2.34.10

**`icmg run --timeout` works, and `icmg parallel` stops killing quiet tasks.**

- `icmg run --timeout N` was documented for a long time but never parsed: the
  flag and its value ran as part of the child command. It is now a leading
  icmg-run flag (`--timeout N` or `--timeout=N`, ms): the command and its
  whole process tree are killed after N ms total, exit 124. With it, the 60 s
  silence limit of a buffered run no longer applies, so a build that prints
  only at the end can run up to N. A bad value is an error (exit 2), and a
  child's own `--timeout` after the command name is left alone.
- `icmg parallel --timeout-ms N` is now a wall limit, default none. Since
  v2.34.9 it was a 60 s silence limit, which killed
  `icmg verify --command "<build>"` tasks that print only when they finish.
- Cron chores ran twice inside `icmg service`: the embedded rule-daemon still
  had its old cron thread, which ran every due chore again in the service's
  own folder (not the project) with a 30 s silence kill. It is removed; chores
  run once, in their project folder, time-boxed. On one machine this had left
  17 `icmg memory consolidate` runs going at 100% CPU.
- Windows: stdin-reading commands (`hookio get`, `--ctx-stdin`) read nothing
  when started with stdin = NUL, because NUL counts as a TTY to `_isatty`.
  Only a real console now skips the read.
- The legacy-schtasks sweep (`init`, `cronjobs`) caps `schtasks /Query` at
  30 s total; on a busy Task Scheduler it trickled output for minutes.

## v2.34.9

**A stuck `icmg service` task can no longer freeze icmg (#324).**

- The resident service ran every task (backup, maintain, mirror, sentinel,
  shadow-upgrade, project cron chores) inside its own process with no time
  limit, and saved `service-state.json` only after the whole batch. When one
  task hung, every `last-tick` kept ageing, the service stayed busy, and other
  icmg calls (`profile`, `config`) timed out until the process was killed.
- Each task now runs as a child `icmg <task>` with a time limit (maintain 30
  min, cron chores 15 min, others 10 min). On expiry the child is killed,
  the run is recorded as `timeout`, and the loop goes on. State is saved
  after each task; `icmg service status` shows a failed or timed-out last run.
- `safeExec` / `safeExecShell` now enforce their timeout. On Windows the
  reader blocked until the pipe closed and never killed the child; on Linux
  and macOS it waited for the child forever after a quiet period. The
  timeout now counts silence, a new optional `wall_ms` caps total runtime,
  a killed child returns exit code 124 with `timed_out` set, and on Windows
  the whole process tree is killed (job object). Detached daemons leave the
  job, so they keep running.
- New modules: `src/core/exec_wait.*` (bounded wait), `src/core/service_tasks.*`
  (task table and child runner). Tests: 7 new.

## v2.34.8

**`icmg emit-agents-md` follows the same keep-your-edits rules as `icmg init`.**

- emit-agents-md had its own writer for the `<!-- icmg:start -->` block. It
  replaced the block on every run, so it dropped rows a user added and, on a
  project set up by `icmg init`, swapped init's full routing table for its
  shorter one (and init swapped it back on the next upgrade).
- Both commands now share `src/cli/agents_block.*`: an edited block is kept
  (refresh lands in `AGENTS.md.icmg-new`), a pristine one upgrades, and
  `--overwrite-hooks` / `--keep-hooks` work for emit-agents-md too. When
  init's routing block is present, emit-agents-md leaves it alone and
  `--check` passes.
- The routing markers are defined once (`agents_block.hpp`); `tool_wiring`
  and emit-agents-md reuse them.
- AGENTS.md of this repo: removed 85 blank lines left by older refreshes.
- Tests: emit-agents-md suite rewritten for the shared planner (7), plus a
  14-step end-to-end run.

## v2.34.7

**`icmg init` / `icmg update` keep your edits to the AGENTS.md blocks.**

- Refreshing hooks rewrote the whole `<!-- icmg:start -->` and
  `<!-- icmg:commands:start -->` blocks of AGENTS.md, even with
  `--keep-hooks`, so rows a user added to the routing table were dropped
  silently. Each run also left one more blank line after each block.
- The blocks now follow the hook-file rules (#281, #309): a block equal to the
  template is not touched; a pristine older block is upgraded; an edited
  block (or an unrecorded one in a git-tracked AGENTS.md, or with
  `--keep-hooks`) is kept, and the refreshed file is written beside it as
  `AGENTS.md.icmg-new`. `--overwrite-hooks` replaces it after saving the old
  file to `.claude/.icmg-hook-backup/AGENTS.md`. Block hashes are recorded in
  `.claude/.icmg-hook-manifest.json`.
- A refresh replaces the end marker's line break too, so it no longer grows
  blank lines.
- Tests: 8 new (decision table, CRLF, block at EOF, malformed markers, and a
  file-level keep/upgrade/`.icmg-new` round trip).

## v2.34.6

**Git leash: the allowlist guard (ID=32) blocks writes to the file, not mentions of it.**

- ID=32 used to block any command that named the leash allowlist and had a
  `>`, `cp`, `sed -i`... anywhere, so PR bodies and commit messages that
  mentioned the file next to `<remote>` were refused.
- It now blocks a redirect whose target names the file (quoted, `$(...)` or
  glob targets too), a writer command in the same simple command (tee, cp,
  mv, sed -i, perl, curl -o, Set-Content, Out-File, ...), and indirection: a
  variable assigned the path, xargs, read loops or eval, when the command
  writes anywhere.
- Tests: 16 write forms blocked, 5 mention-only commands allowed.

## v2.34.5

**Git leash: direct push to main is blocked on public remotes only.**

- ID=18 used to block `git push <any remote> main` (and `HEAD:main`). A
  project often keeps a private mirror, sometimes a develop one too, whose
  main is pushed to as routine; those pushes now pass.
- Still blocked by default: `origin`, `upstream`, and any URL or path target
  (contains `/`, `:` or `@`). The list lives in one place,
  `LEASH_PUBLIC_REMOTES` in the leash template.
- `<repo>/.icmg/leash-allow` (user-written only, #311) gains
  `protect-main:<remote>` to guard another remote; `push-main:<remote>` still
  lifts the guard and wins over `protect-main`.
- CI: Linux and macOS keep a ccache cache between runs (#318, #319). Warm
  jobs: Linux ~20 min -> ~3.5 min, macOS ~16-23 min -> ~7 min.

## v2.34.4

**Fix: hook templates fail closed again and keep the downstream hardening (#314).**

- Git leash: the template ran under `set -u` but read optional env vars bare
  (`$ICMG_REBUILD_FRESH_OFF`, `$ICMG_PYTHON_OFF`, `$ICMG_NO_BASH`, and
  `$PATH`). With them unset, which is the default, bash exited 1 before the
  later rules ran, and the hook protocol reads 1 as allow. So rm -rf,
  curl|bash, force-kill, python -c and leash self-protection never fired.
  Every optional read in every template is now `${VAR:-}`, including
  `$ICMG_NO_AUTO_COMPACT` and `$APPDATA` in prompt-recall and the
  `${HOME:-$USERPROFILE}` fallbacks.
- macOS: `/bin/bash` there is 3.2, which has no `${VAR,,}`. The leash
  lowercased the command that way, so on a Mac the variable stayed unset and
  `set -u` killed the hook (allow) on every call. It now lowercases with `tr`
  on bash 3.
- The leash gets the 2026-08-27 sweep: it matches on a copy of the command
  with quoted spans blanked and `git -C/-c/--git-dir` stripped. So
  `echo "git push origin main"` is no longer blocked, while
  `git -C repo push --force`, `--delete` and `git push -u origin x` are.
  The #311 allowlist (`.icmg/leash-allow`, ID=32) is kept.
- New `.claude/hooks/_common.sh`: zero-spawn `hook_field`, `json_escape`,
  `hook_context` and `hook_trivial_cmd`. The hooks source it instead of
  spawning `icmg hookio` or `jq` per field (about 200 ms each on Windows). If
  it is missing they fall back to `icmg hookio` rather than stop guarding.
  `hook_field` unescapes `\\` first, so `C:\new` stays a backslash and not a
  newline. Only bash-rewrite takes the trivial-command fast path, and never
  for compound commands.
- `grep-hook.js` gets the downstream fixes (compound and mutating commands,
  Grep `file:line` output). `covenant-task-session` no longer exits 1 when
  there are no covenants. All templates are ASCII only.
- The templates moved out of `init_cmd.cpp` (3170 to 1950 lines) into
  `src/cli/hook_templates_*.hpp`. New `tests/cli/test_hook_templates.cpp`
  runs the real templates with bash under an empty environment: every hook
  must exit 0 or 2 without "unbound variable", and the leash must still
  block late rules.

## v2.34.3

**Fix: the ritual gate clears, hook refresh keeps your hooks, hooks cost fewer tokens.**

- Ritual Stop gate (#309): when `touch` and `store`/`wflog` land under
  different keys for one session (hook payload `icemage-gui-45` vs env
  `icemage-gui`), the gate now also counts steps from the sibling key (or the
  legacy shared file) written after the last edit. An unrelated session never
  clears yours. The block message names the session it checked
  (`[icmg ritual @ <id>]`). Every `ritual` action accepts `--hook-stdin` to
  take the id from the hook JSON.
- Hook refresh (#309): `icmg update --apply` / `init --install-hooks --force`
  no longer replaces a git-tracked hook that icmg has no record of. It keeps
  the file and writes the new template as `<file>.icmg-new`. New
  `--keep-hooks` (or `ICMG_KEEP_HOOKS=1`) applies the same rule to untracked
  hooks. `--overwrite-hooks` still replaces them, after a backup.
- Token cost (#310): the global `ICMG-FIRST RULE` PreToolUse line now shows
  once per session instead of on every Read/Glob/Grep, via
  `icmg hookio emit --once`. Hook refresh upgrades the old every-call hook.
- Git leash (#311): ID=18 (direct push to main) honors a per-repo allowlist
  the user writes, `<repo>/.icmg/leash-allow` with `push-main:<remote>`
  lines. It also catches `HEAD:main` refspecs. Agents cannot write that file
  (ID=32). The bypass hint now says `ICMG_LEASH_OFF=1` must be set in the
  agent's environment, because inline in the command it does nothing.
- Hook refresh treats a CRLF-only difference as unchanged.
- Linux/macOS: `icmg init` could hang forever. `rule-daemon start` forked the
  daemon with the caller's stdout still attached, so whoever read init's
  output through a pipe never saw it end. Detached children now point
  stdin/stdout/stderr at `/dev/null` (`rule-daemon start` and every
  `spawnDetached` caller).

## v2.34.2

**Fix: the Windows zip was missing DLLs.**

- `icmg-*-win-x64.zip` from v2.33.x to v2.34.1 shipped without
  `libcrypto-3-x64.dll` (SQLCipher's OpenSSL) and without the VC runtime
  (`msvcp140*.dll`, `vcruntime140*.dll`, `vcomp140.dll`). On a machine that
  did not already have them on PATH, `icmg.exe` failed to start with
  `STATUS_DLL_NOT_FOUND` (0xC0000135). The zip now bundles them.
- New release gate `scripts/check-win-deps.ps1`: reads every exe/dll
  dependency with dumpbin and fails the release on any DLL that is neither
  packaged nor part of Windows. `release-win.ps1` also runs the packaged exe
  with a clean PATH before uploading.

## v2.34.1

**Security: wasmtime 43.0.0 -> 48.0.11 (LTS), plus small fixes.**

- wasmtime runtime 43.0.0 -> 48.0.11 LTS (Dec 2026 advisories, 2 critical).
  The bundled `wasmtime.dll` is now the official MSVC build and no longer
  needs `libzstd.dll`. C-API headers re-vendored from the same release.
- `icmg update --apply` no longer fails with "file in use" when the recorded
  system path is the running exe's own folder; it reports the system binary
  as already up to date.
- `icmg ritual` and `icmg mine` hints use the canonical
  `icmg store <topic> "..."` form.
- `icmg run` bookmark pointer logic moved into
  `core::bookmarkForLossyOutput` and covered by unit tests (opt-out, nothing
  hidden, save + pointer).

## v2.34.0

**Dependency security refresh, MCP 2026-07-28, Skills over MCP, context bookmarks.**

- Dependencies: SQLite 3.47.2 -> 3.55.0, llama.cpp/ggml b9297 -> b13097
  (CVE-2026-27940 GGUF parser), onnxruntime 1.25.1 -> 1.32.0, tree-sitter
  0.26.0 -> 0.27.2, nlohmann/json 3.11.3 -> 3.12.0.
- MCP server speaks the 2026-07-28 stateless protocol: version in
  `params._meta`, `server/discover`, `resultType`, cacheable list results
  (`ttlMs`/`cacheScope`), unknown version -> `-32022`. Legacy `initialize`
  clients keep working.
- Skills over MCP (`io.modelcontextprotocol/skills`): `skills/list`,
  `skills/get` and `skill://<name>/<file>` reads from `.claude/skills` (project,
  then home). Every file carries size + sha256; only manifest-listed files can
  be read, so path traversal is refused.
- Context bookmarks: when `icmg run` shortens output it keeps the raw stream
  and prints one pointer line `[bm-xxxxxxxxxxxx: N of M raw lines hidden ...]`.
  `icmg load <id> [--lines A-B] [--grep TEXT]` brings it back; `icmg load
  --list` shows what is kept (newest 200). Opt-out: `ICMG_NO_BOOKMARK=1`.
- `icmg init` hooks: the anti-duplicate regex works under Git Bash, and the
  recall gate recognises commands that start with `cd <dir> &&`.

## v2.33.3

**`icmg skill index` fix.**

- Re-running `skill index` no longer re-embeds hundreds of skills. Root cause:
  `ContextNodeStore::upsert` returned a stale row id when the skill already
  existed, so chunks were written under (and deleted from) another skill.
  It now returns the real id.
- `~/.claude/plugins` is no longer walked twice, the embedding model loads
  once per run, unchanged skills are skipped, and embedding runs outside the
  database lock with one short write per skill.
- Measured on ~1300 skill files: one healing run, then 11 s with 0 updated
  (was 10+ minutes every run).

## v2.33.2

**Three fixes.**

- **#300 / #302:** text with invalid UTF-8 (for example a lone 0x97 byte from
  a Windows-1252 file) no longer crashes JSON output with `type_error 316`.
  Every JSON dump goes through one safe path that replaces bad bytes.
- **#301 / #303:** concurrent writers no longer fail with "database is locked"
  mid-transaction. Writes start with `BEGIN IMMEDIATE`, so they wait for the
  lock up front instead of failing on a stale snapshot.
- **#299:** a git worktree inside the project (for example `.wt/work`) shares
  the main checkout's brain instead of creating its own `.icmg/data.db`, which
  locked the folder and blocked `git worktree remove`.

## v2.33.1

**Graph: no word-presence links from or to `.git/` and `.icmg/`.** v2.33.0
treated those folders as vendored code, so `.git/logs/HEAD` could still
"use" `third_party` headers (63 such edges in this repo). They are now
metadata (also `.svn/`, `.hg/`) and never take part in xref. Run
`icmg graph scan . --force` once to drop old edges. The Windows exe also
reports the right FileVersion again (the v2.33.0 `.rc` still said 2.32.1).

## v2.33.0

**Search lands the right file in one call.** Models often needed several
`find` / `recall` calls to reach one file. Measured on 18 real queries from
this repo: the right file came first 0/18 times (MRR .204).

- **`icmg find` ranking.** Term counts are BM25-saturated and length-
  normalised, a term must start a word (`rank` hits `doRank`, not `frank`),
  the file name and directory count as evidence, the file that DEFINES the
  exact identifier gets a bonus (comments and strings excluded), matching
  more of the intent beats repeating one word, and test files rank below
  their source unless the intent mentions tests. Now 17/18 first, MRR .956.
- **Cleaner graph.** Word-presence `uses` edges no longer connect project
  files to `third_party` / vendored or out-of-project files (one header had
  70 such edges), skip class names declared in more than 3 files, and stale
  ones are removed on rebuild. Run `icmg graph rebuild` once to clean an
  existing project. `icmg context` Imports/Used-by and `find`'s PageRank
  blend get the benefit.
- **Miss hints.** A `find` or `find --name` miss prints one next command;
  `recall` on a code name whose results never mention it points to
  `icmg graph symbol` / `icmg grep --smart` / `icmg find --name`.

## v2.32.1

**#295: `icmg run` never re-parses your arguments as shell code.**

- **Quoted heredocs and scripts stay literal.** `icmg run bash -c "<script>"`
  re-joined argv with `"..."` quoting that left `$` and backticks live, and
  the shell-operator check read `\"` as a closing quote, so the joined line
  went through an OUTER shell. Backticks in a `<<'P'` body ran, `$HOME`
  expanded, the first line could vanish. Argv tokens are now quoted with
  `$` / backtick escaped, the check honours `\"`, and the parser is the exact
  inverse, so every token reaches the child byte for byte.
- **`--stream` uses the same exec path.** It had its own popen/cmd.exe
  quoting (same bug, plus paths with spaces broke and the exit code was
  always 0). It now streams live through the buffered run's exec path and
  returns the child's exit code.
- **Bare program names resolve like your shell.** `bash.exe` without a path
  went to `C:\Windows\System32\bash.exe` (WSL; `HOME=/root`) because
  `CreateProcess` searches System32 before `PATH`, while pwsh/cmd run the Git
  Bash on `PATH`. Bare names now walk `PATH` in order.

**#294: follow-up to #292.**

- **Secret filter: no more leaks through derived data.** With the default
  `mask`, the stored text was redacted but the secret still reached two side
  paths built from the raw text: the `[auto-kw]` keywords
  (`password,<secret>,...`) and the abbreviation auto-learner, which saved
  `password -> <secret>` in the `abbreviations` table. Now the filter runs
  before every store hook, auto keywords are derived from the text with the
  secret spans removed, the secret's own tokens are scrubbed from sibling
  fields (keywords, tags), and `MemoryStore::update` is filtered too.
- **MCP: allowlist and no-egress switch.** `icmg mcp serve --tools a,b,c`
  (env `ICMG_MCP_ALLOW`) lists AND allows only those tools; any other call is
  refused. `--no-network` (env `ICMG_MCP_NO_NETWORK=1`) hides and refuses the
  egress tools `icmg_fetch`, `icmg_batch` and `icmg_sync`. Both combine with
  `--read-only` and `ICMG_MCP_DENY`.
- **`icmg parallel` start order.** Tasks now start in submission order (a
  fixed worker pool instead of a thread per task), so `--fail-fast` reliably
  skips the tasks after a failure. This also fixes the flaky
  `parallel: fail_fast` test.

## v2.32.0

**#292: one icmg brain can serve many users safely.**

- **Namespaces.** `icmg store --ns user:12` writes into a tenant namespace;
  `icmg recall --ns user:12,shared` sees only those (also `$ICMG_NS` and the
  MCP `namespace` argument). No `--ns` keeps the old single-user behaviour.
  The filter is part of the shared visibility predicate, so every memory read
  honours it, and the recall/pack caches and store dedup are keyed per
  namespace (new migration 0048).
- **Provenance.** Memories record a trust level. Sources `web`, `file`,
  `fetch`, `ingest`, `import`, `url`, `doc`, `tool` are `untrusted` by default
  (`--trust` overrides); recall marks them `[UNTRUSTED]` and JSON/MCP output
  carries `"untrusted": true`, so agents can treat them as data, not
  instructions. `--ttl` takes units: `30m`, `12h`, `7d`, `2w` (a bare number
  is still days).
- **Secret/PII filter on store.** Every memory and knowledge write is scanned
  (API keys, tokens, passwords, URL credentials, SSN, Luhn-checked card
  numbers, plus your own regex file). `ICMG_SECRET_FILTER=mask` (default)
  redacts, `reject` refuses the write (exit 3), `warn` only reports, `off`
  disables.
- **MCP.** `icmg mcp serve [--read-only]` (also `icmg --mcp-server
  --read-only`, same as `ICMG_MCP_READONLY=1`) hides and refuses every
  mutating tool. New read-only tools `icmg_pack` and `icmg_graph_symbol`.

## v2.31.1

**#290: a Bash hook answer no longer stands in for a command it cannot
replace.**

- The icmg-first gate answers only a single read-only command. A command
  with `&&`, `||`, `;`, `|`, `>`, `<`, a backtick or `$(`, an in-place edit
  (`sed -i`, `perl -i`, `awk -i inplace`) or a leading `cd`/`pushd` now runs
  for real. Before, `cd x && sed -i ... f; cat f` came back as
  `icmg context f`: the `sed` never ran and the `cd` was lost.
- Read answers need a file that exists at that exact path
  (`icmg context --exact-path`). A missing file is reported by the shell
  instead of being matched to another file with the same name. `head`/`tail -n N`
  are answered with only those N lines.
- Plain `ls`/`dir` runs in the shell. Only recursive listings (`ls -R`,
  `Get-ChildItem -Recurse`, `find` with `-name`/`-type f`) are answered, and
  only for the directory the command named.
- `icmg context` caches on the full argument list, so `--head`, `--tail` and
  `--skeleton` no longer replay an earlier full read.
- `icmg files --glob '**/*.cpp'` also matches files directly under the root.

## v2.31.0

**#288: memories carry their author, and private ones stay private when
several OS accounts share one project folder.**

- Every memory row now records its author (Windows user SID, POSIX `uid:<n>`,
  or `ICMG_USER`) and a visibility: `private` (author only) or `team`
  (everyone). Migration 0047 adds both columns.
- New memories pick a default from the topic: session, memoir, moment,
  persona, feeling, profile, handoff and `_*` notes are `private`; decisions,
  known issues, corrections and architecture notes are `team`. Override with
  `icmg store --private|--team`.
- Recall, pack, wake-up, cross-recall, MCP tools and the prompt auto-inject
  hooks show your own memories plus `team` ones, never another account's
  `private` ones. `icmg recall --all-authors` lifts the filter explicitly.
- Existing rows (no author) count as `team`, so nothing changes until you
  opt in. `icmg memory retag <ids>|--topic <prefix> --private|--team` marks
  them; it changes only your own rows and untagged ones (which become yours).
- `.remember/<user>/now.md` and `recent.md` are read when that folder exists
  (wake-up, `icmg compact`); otherwise the shared `.remember/` as before.
- Tests: `test_memory_visibility`.

## v2.30.4

**Follow-up to #285: non-ASCII paths work everywhere on Windows, and text
written by older builds is repaired.**

- Fix: v2.30.3 made `icmg run` pass arguments through unchanged, but the rest
  of icmg still used ANSI Windows APIs. An install dir or project path with
  characters outside the system code page (`cafe-acute`, CJK, box-drawing)
  broke self-location, daemon/update/init spawns and "open in browser".
- Every `CreateProcessA`, `GetModuleFileNameA` and `ShellExecuteA` call in the
  C++ sources now goes through `src/core/win_api_utf8` (`createProcessUtf8`,
  `moduleFileNameUtf8`, `shellExecuteUtf8`, backed by the wide APIs).
  `selfExePath()` is wide too.
- `icmg.exe.manifest` sets the process ANSI code page to UTF-8 (Windows 10
  1903+), so `std::filesystem` and remaining narrow calls decode UTF-8 too.
- One-time repair: TEXT values that older builds stored in the system ANSI
  code page (invalid UTF-8) are re-encoded to UTF-8 in the project, global and
  persona DBs. Runs once per DB, recorded in table `icmg_text_repair`. Valid
  UTF-8, ASCII, BLOBs and FTS virtual/shadow tables are not touched; FTS
  indexes stay in sync through their triggers.
- Tests: `test_win_api_utf8`, `test_legacy_text_repair`. Full suite 2694/2694.

## v2.30.3

**Hotfix for #285: `icmg run` mangled non-ASCII arguments on Windows.**

- Fix: icmg was ANSI end to end on Windows. `main()` got argv already
  converted to the ANSI code page, and children were spawned with
  `CreateProcessA` plus an ANSI environment block. Characters outside
  cp1252 were best-fitted or replaced (U+2502 became `|`, CJK became `?`).
- icmg now reads its own command line with `GetCommandLineW` and keeps it
  UTF-8 internally. `safeExec` / `safeExecShell` (used by `icmg run`,
  `icmg grep`, `icmg parallel`, ...) spawn with `CreateProcessW` and a wide
  `CREATE_UNICODE_ENVIRONMENT` block. Arguments, the shell command text and
  inherited environment variables now reach the child byte-for-byte.
- New helper `src/core/win_utf8` (UTF-8 <-> UTF-16, wide argv, wide env
  block) and test `test_win_utf8` (8 cases, 3 of them spawn a real child).

## v2.30.2

**Hotfix for #283: the AGENTS.md template taught a wrong `zone add` form
that created junk zones.**

- Fix: the "MANDATORY post-change sync" step written by `icmg init` now says
  `icmg zone add <subsystem> <path-glob>`. The old text,
  `icmg zone add <path> --zone <subsystem>`, created a zone named after the
  path with the literal glob `--zone`, which matches nothing.
- Fix: `icmg zone add` validates its arguments before writing anything. A
  name or glob that starts with `--`, an empty argument, or more than two
  arguments (an unquoted glob with spaces) now exits 1 with a usage hint and
  creates no zone. Existing junk zones can be removed with `icmg zone rm`.

## v2.30.1

**Hotfix for #281: Grep patterns with `|`, `(` or `"` broke, and
`update --apply` reset locally edited hooks.**

- Fix: `icmg grep` now passes the pattern to `rg` as a single argv element.
  The old path joined the rg arguments into one shell string and ran it
  through bash / PowerShell, so `a|b`, `foo\(` and `dataField="x"` were
  split or executed (`command not found`, `unexpected EOF`). No shell is
  involved any more, so any regex or literal works.
- Fix: the hook refresh run by `icmg update --apply` (and `init --force`)
  no longer resets hooks you edited. `init` records the hash of every hook it
  writes in `.claude/.icmg-hook-manifest.json`. On refresh, a hook that still
  matches its recorded hash is upgraded. A hook you edited is kept and the new
  template is written next to it as `<file>.icmg-new`. Pass
  `init --overwrite-hooks` to replace edited hooks anyway. Hooks from older
  versions (no manifest yet) that differ from the template are copied to
  `.claude/.icmg-hook-backup/` before they are replaced.
- The generated `grep-hook.js` passes `literal` / `multiline` through to rg
  and falls back to calling `rg` directly (argv, no shell) if the
  `icmg grep` output shows a shell error.

## v2.30.0

**Model-AI ref flow (problem -> solution refs shared across projects) and a
fix for #279.**

- Fix #279: `icmg update --apply` no longer rewrites your `CLAUDE.md`. Its
  hook refresh runs `init --install-hooks ... --no-import`, so the background
  CLAUDE.md / plan / skill imports do not run. Plain `icmg init` still imports
  CLAUDE.md into the graph but no longer slims it into a pointer stub. Slimming
  is opt-in: `icmg init --slim` or `icmg claudemd import --slim`.
  `icmg claudemd restore` still recovers a file slimmed by v2.29.x.
- New: Model-AI ref DB, stored next to `icmg.exe` in `icmg-persona.db`.
  When a task finishes with edits and a passing verification (exit 0), the
  Stop hook writes a short problem -> solution ref (files touched + the verify
  command) back to this DB. Near-duplicates are skipped and at most 3 refs are
  written per session. Set `ICMG_REF_WRITEBACK=0` to turn this off.
- The prompt hook checks Model-AI refs first, then project memory. It looks
  in other registered projects only when neither source has a confident hit
  (ref coverage >= 0.5 or a local hit of at least `med` tier). That lookup is
  limited to 800 ms and 3 hits. Set `ICMG_REF_LOOKUP=0` to turn off the
  Model-AI lookup.
- `icmg recall --refs <q>` searches the Model-AI ref DB.
  `icmg recall --forget-ref <id>` deletes a stale or noisy ref.
- `recall --all-projects` and the cross-project lookup now skip scratch,
  temp, build, home and system folders that were registered by accident.
- Fixed mojibake in the README v2.29.1 entry.
- Test: the wasm "1000 cached calls" budget now measures thread CPU time
  instead of wall time, so it no longer fails on a busy machine.

## v2.29.1

**Hotfix for #277: hook reinstall and self-update can no longer destroy
state.**

- `icmg doctor` / `icmg init` hook reinstall now writes
  `.claude/settings.local.json` atomically and validates it first: a failed
  reinstall leaves the previous file intact instead of an empty one.
- Hook scripts are written as UTF-8, so em-dashes and arrows in the shipped
  hooks no longer turn into mojibake on non-UTF-8 Windows code pages.
- `icmg update --apply` swaps the binary with a rename-aside + rollback, and
  `safe-rollback` reuses the same path: a failed swap always restores the
  previous `icmg.exe` instead of leaving none.
- Removed a stray UTF-8 BOM from `src/core/db.cpp`; a new test keeps `src/`
  BOM-free.
- Bench-only (experimental): `bench-recall --adjacent W [--adjacent-seeds S]`
  pulls the +-W same-session turns of the top S hits into the rerank head.
  Bench tests (`tests/**/test_bench_*.cpp`) are now opt-in in the test
  binary: set `ICMG_TEST_BENCH=1` or pass a filter.

Tests: 2686/2686 passing (2625 default + 61 opt-in bench).

## v2.29.0

**Memory + token research pack: new opt-in retrieval stages, safer
compaction, smarter context cuts.** Everything below is opt-in or a strict
quality fix; default recall ranking is unchanged from v2.28.0.

Memory benchmark stages (`icmg bench-recall --dataset ...`):

- `--prf B` -- RM3 pseudo-relevance feedback: the question plus the top-10
  feedback terms run as a second lexical query, interpolated with weight B.
- `--cover L` -- coverage-greedy top 30: favours memories that add new query
  terms and penalises redundancy.
- `--rerank-gate T` -- skips the cross-encoder when the fused top-1 has a
  clear margin and covers every query term; the skip count goes to stderr.
- `ICMG_BENCH_GATE_TRACE=<file.jsonl>` -- logs, per question, the BM25 and
  fused top-1/top-2 scores, query coverage, the ranking before and after the
  cross-encoder, and the gold ids, so any gate policy can be replayed offline
  without re-running the model. Ranking is unchanged while tracing.

A/B on our harness (BM25-only base, `--no-semantic --no-rerank`;
LongMemEval_s 500 q user-session, LoCoMo10 1536 q):

| stage | LongMemEval_s | LoCoMo10 |
|---|---|---|
| `--prf 0.2` | all@5 .820 -> .840, NDCG@10 .881 -> .891 | any@1 .308 -> .290 (worse) |
| `--prf 0.5` | all@5 .820 -> .854, NDCG@10 .881 -> .892 | any@1 .308 -> .229 (drift) |
| `--cover 1.0` | all@5 .820 -> .794 (worse) | any@1 .308 -> .337 |

Each stage helps one dataset and hurts the other, so none of them became a
default.

Rerank-gate study (default pipeline: semantic alpha 0.3 + rerank 20, replayed
from the trace; replay reproduces the official run exactly):

| gate policy | LoCoMo10 skip / dNDCG@10 | LongMemEval_s skip / dNDCG@10 |
|---|---|---|
| `--rerank-gate 0.3` (fused margin + full coverage) | 1.6% / -0.001 | 2.4% / 0.000 |
| BM25 margin >= 0.4, no coverage | 15.5% / -0.009 | 35.2% / -0.006 |
| no rerank at all | 100% / -0.121 | 100% / -0.034 |
| oracle (skip only when rerank cannot help) | 61.9% / +0.016 | 81.2% / +0.008 |

The headroom is real, but no score-margin signal finds it on both datasets
(AUC <= .62 on LoCoMo10), so the cross-encoder stays on for every query and
the gate stays opt-in.

Live memory:

- `ICMG_RECENCY=actr` -- opt-in ACT-R base-level activation (Petrov 2006
  approximation) in place of exp recency x log(2+freq). No benchmark claim:
  LongMemEval/LoCoMo carry no usage history.
- `recall --get <ids>` counts as reuse: each fetched memory gets one
  frequency + last-used bump, feeding the existing frequency/recency terms.
- Compaction fidelity for `compact-bg`: summaries are rebuilt from original
  memories only (never from earlier compactions or session snapshots), every
  line carries its source `[#id]`, sentence cuts no longer stop at version
  dots ("v2.28.0" -> "v2"), and byte caps cut on a UTF-8 character boundary.

Token:

- `icmg context` over budget keeps whole lines plus the signatures of the
  cut-off symbols (prefix + skeleton, then skeleton, then line truncate)
  instead of cutting mid-line.

Fixes:

- 199 double-encoded UTF-8 sequences (mojibake) repaired: 163 in hook advice
  messages, the AGENTS.md routing block written by `icmg init`, and docs,
  plus 36 in `CMakeLists.txt` comments and messages. Agents previously read a
  garbled "ABSOLUTE RULE ... icmg FIRST" header in every initialised project.
- Dense-RRF pipeline test no longer assumes a local embedding model (fixes
  CI on machines without ONNX models).

31 new tests -- **2672/2672 tests pass**, with and without an embedder
(`ICMG_EMBEDDER=none`).

## v2.28.0

**Memory benchmarks: LongMemEval + LoCoMo, and a stronger recall stack.**
`icmg bench-recall --dataset longmemeval|locomo <file.json>` scores the
memory engine on the two standard AI-memory benchmarks (retrieval-only
Recall@k / NDCG@k, no LLM judge). Every corpus runs in an isolated
`:memory:` brain, never touching the project DB or the shared daemon cache.

- **Default retrieval pipeline** (applied only when the ONNX model is
  present, plain BM25 otherwise): cross-encoder rerank of the top 20 with
  150-word max-passage chunks (`--no-rerank` opts out) + hybrid BM25/dense
  blend at alpha 0.3 (`--no-semantic` opts out; an explicit `--semantic`
  keeps alpha 0.5).
- **BM25 word tokenizer is now the default** for live recall too: split on
  non-alnum ASCII, UTF-8 bytes kept, English stopwords dropped
  (`ICMG_BM25_TOKENIZER=legacy` reverts).
- **Live recall rerank** -- `icmg recall --rerank N` (and the MCP
  `icmg_recall` param) re-orders hits with the same cross-encoder
  (ms-marco-MiniLM-L-6-v2, one ONNX session, 2 passages per memory). Opt-in;
  costs ~5 s with chunking.
- **Bench flags** -- `--semantic [--alpha A]`, `--granularity user-session`
  (one doc per LongMemEval session, user turns only), `--no-as-of`,
  `--score-abstention`, `--rerank N --rerank-chunk W`, ablation stages
  `--fusion blend|rrf --enrich --neighbours --chunk --user-view --temporal
  --group --mmr`, preset `--pipeline v2`. Progress line on stderr every 30 s
  with ETA, so `--json` stdout stays clean.
- **Fixes** -- the pipeline now honours `--score-abstention` (before,
  every `_abs` question ranked empty under any pipeline flag);
  `--dataset` runs no longer route through the shared daemon (one LoCoMo
  corpus took 5m26s instead of 4.7s and flushed the live recall cache);
  bash-advice hook quotes a command holding quotes as one shell word.

**Results** (default pipeline vs plain BM25):

LongMemEval_s, 500 questions, `--granularity user-session --no-as-of
--score-abstention`:

| Run | any@1 | any@5 | any@10 | all@5 | NDCG@10 |
|---|---|---|---|---|---|
| BM25 | .854 | .952 | .966 | .820 | .881 |
| + rerank 20 / chunk 150 | .936 | .964 | .968 | .876 | .927 |
| **+ semantic 0.3 (default)** | **.942** | **.982** | **.990** | **.926** | **.956** |

Biggest gains: multi-session all@5 .789 -> .910, single-session-preference
any@5 .767 -> .833.

LoCoMo10, 1536 questions:

| Run | any@1 | any@5 | any@10 | all@5 | NDCG@10 |
|---|---|---|---|---|---|
| BM25 | .308 | .542 | .626 | .456 | .430 |
| + rerank 20 / chunk 150 | .501 | .648 | .680 | .535 | .550 |
| **+ semantic 0.3 (default)** | **.514** | **.701** | **.741** | **.575** | **.584** |
| `--pipeline v2` (opt-in, slower) | .528 | .766 | .827 | .636 | .636 |

Caveat: retrieval-only numbers, measured on our harness. Other projects
report different metric definitions, so these are not a head-to-head
leaderboard claim.

57 new tests. **2641/2641 ✓.**

## v2.27.0

**2026 host-compatibility audit** -- icmg now wires itself correctly into
every major AI coding host (audited against each host's official docs,
2026-10-26). All extend `icmg init --all-tools`; deterministic, zero-LLM:

- **Fixed stale rules-file targets** (`src/cli/tool_wiring.hpp`) -- gemini
  now writes `GEMINI.md` (was a never-read `.gemini/icmg.md`), windsurf
  writes `.windsurf/rules/` (`.windsurfrules` deprecated but still
  detected), and the AGENTS.md readers (zed, codex, amp, opencode) get an
  idempotent managed block in `AGENTS.md` that never touches user content
  and no-ops when init's full icmg block is already present.
- **Five new hosts** -- cline (`.clinerules/`), antigravity
  (`.agents/rules/` with `model_decision` frontmatter for progressive
  disclosure), roo (`.roo/rules/`), kilo (`.kilocode/rules/`), junie
  (`.junie/guidelines.md`). 13 hosts total.
- **MCP auto-wiring** (`src/cli/mcp_wiring.hpp`, new) -- registers the
  42-tool icmg MCP server with every detected host: project `.mcp.json`
  (Claude Code), cursor + vscode `mcp.json` (stdio-typed), gemini
  `settings.json`, windsurf home config. Merge-only: user keys and a
  customized `icmg` entry are never clobbered; unparseable configs are
  left untouched.
- **Gemini CLI hook parity** (`src/cli/gemini_hook_wiring.hpp`, new) --
  SessionStart -> `icmg session-inject` (same JSON both hosts expect) and
  BeforeTool `read_file|read_many_files` -> `icmg hook pretooluse-read
  --format gemini`. The new `--format gemini` flag translates the Claude
  PreToolUse output schema (deny -> decision/reason, updatedInput ->
  `tool_input` merge with `absolute_path`, additionalContext ->
  systemMessage) and the input side accepts Gemini's `absolute_path`.
- **Docs debt cleared** -- 107 undocumented commands indexed in CLAUDE.md
  command-families section; `lint-claudemd` now reports 0 stale.

20 new tests. **2584/2584 ✓.**

## v2.26.0

**Four web-research-backed capabilities** (internet deep-research 2026-10-23,
`docs/plans/2026-10-23-feature-research-non-memory.md`). All extend existing
commands, deterministic, zero-LLM:

- **`icmg lint-claudemd`** — validates every backticked `icmg <sub>` reference
  in CLAUDE.md/AGENTS.md against the live command Registry and suggests a
  one-sentence precedence guard (stale instruction files beat code 90.1% of
  the time, arXiv 2610.30571). New: `src/cli/claudemd_lint.hpp`.
- **`icmg rule-viol` actor audit** — destructive-action taxonomy
  (`src/cli/action_taxonomy.hpp`) + actor-attributed audit trail:
  `record --session <id>` stores the agent session as actor; `list` shows it.
  Closes the "audit blamed the human" gap (zabta.ai incident).
- **`icmg test-select --risk / --runner`** — per-file LOW/MED/HIGH risk from
  the impact closure (`src/cli/test_risk.hpp`) and `--runner ctest` emits a
  ready `-LE local-llm` regex; git CRLF-warning noise filtered (selective
  verification, SWE-VERIFIER arXiv 2610.30284).
- **`icmg run --txn` (lite)** — git-tree snapshot before the command, then
  changeset review with `--txn-diff`, decide with `--txn-commit` /
  `--txn-abort`; `.icmg` excluded (`src/cli/txn_guard.hpp`).

11 new tests. **2560/2560 ✓.**

## v2.25.4

**Ritual gate no longer blocks innocent parallel sessions.** The sync-ritual
state file was ONE per project (`.icmg/ritual.state`), so every concurrent
agent session in the same folder shared the edit counter: session B with zero
edits got blocked at Stop because session A had edited.

- **Per-session state key** (`src/cli/ritual_gate.hpp`) — the gate state file
  is now keyed per session. Key priority: explicit `--session <id>` flag >
  hook JSON `session_id` > env `ICMG_SESSION_ID`; sanitized to
  `[A-Za-z0-9_-]`, max 64 chars, so it is always a safe file name.
- **Back-compat** — when no session id is known the legacy shared file is
  used, so hooks installed before this fix keep working unchanged.

2 new tests. **2549/2549 ✓.**

## v2.25.3

**`icmg files` no longer dies with system error 1113 on unmappable file
names.** Scanning a tree containing a name Windows cannot map to the ANSI
code page (a Cygwin-mangled `C\uF03AUsers...` file, or any CJK name on a
Latin code page) aborted the whole command: `filename().string()`,
`extension().string()` and `relative().generic_string()` all convert through
the ACP and throw.

- **New shared helper `src/core/path_u8.hpp`** — `core::pathU8()` /
  `pathU8Generic()` convert `fs::path` to UTF-8 and never throw. Replaces the
  two private copies that lived in `find_cmd.cpp` and `maintain_cmd.cpp`, and
  every raw `.string()` call site in `files_cmd.cpp`.
- **Iterator hardening** — the `files` directory walk now advances with
  `increment(ec)` instead of `++it`, so a single unreadable entry skips
  instead of aborting the scan.

3 new tests. **2547/2547 ✓.**

## v2.25.2

**`icmg run` now preserves backslashes and quotes end-to-end.** Arguments
containing `\` or `"` (Windows paths, JSON payloads, regexes) used to arrive
mangled in the child process — backslashes doubled or quotes eaten depending
on which spawn path the command took.

- **MSYS-aware child quoting** (`src/core/msys_quote.hpp`) — commands routed
  through bash get quoted for MSYS argument parsing, not MSVCRT rules.
- **Env-passthrough eval** — the command line travels to bash verbatim in
  `ICMG_BASH_CMD` and is `eval`-ed there, so no quoting layer can corrupt it.
- **`parseArgv` now exactly inverts the quoting** on the direct-spawn path:
  `\\` collapses to `\` only inside double quotes, so round-trips are exact
  while bare UNC paths (`\\server\share`) stay literal.
- **Nested `icmg run icmg run ...` is stripped to one level** — no more
  accidental double-filtering or recursive spawns.
- **Git noise filtered** — CRLF and commit-graph notices no longer crowd out
  the real output in the tier summary.
- **`icmg.exe` keeps its icon** — test builds no longer strip `icmg.rc` from
  the shared build graph, and build/install now refuse an exe without icon +
  version resources.
- **`icmg_test` exit-127 fix** — the test harness no longer aborts when the
  working folder holds a file name Windows cannot map to the ANSI code page.

27 new tests. **2544/2544 ✓.**

## v2.25.1

**Sentinel standby disk-IO loop killed.** Found via Task Manager: two icmg
processes writing ~25 MB/s while the machine was idle. Root cause was a
self-defeating reaction loop: the `disk` check's auto-prune (`backup prune
--keep-hourly 12 --keep-daily 3`) keeps ~15 DB-sized snapshots, so a project
with a large DB can never fall below `disk_mb_max` — the WARN re-fired its
prune + a 2× full mirror sync every scheduled run, forever. On top of that,
several live sessions each ran sentinel within the same minute (no
cross-session gate existed).

- **New per-project guard** (`.icmg/sentinel-guard.json`, pure logic in
  `src/cli/sentinel_guard.hpp`):
  - **Run dedup gate** — a sentinel run is skipped when the previous run in
    the same project was < 300 s ago (`--force` bypasses). Kills the
    multi-session RUN storm.
  - **Ineffective-reaction suppression** — disk / snapshot_age / mirror
    reactions now re-measure after acting; after 2 consecutive reactions that
    did NOT clear the condition, the reaction is suppressed (status still
    reported WARN with a hint) until the check recovers or thresholds change.
- **Flaky bi-temporal tests pinned** — 2 `asof` tests relied on wall-clock
  seconds advancing between store and invalidate (second-resolution
  timestamps); timelines are now pinned via SQL, deterministic on any box.

13 new tests. **2517/2517 ✓.**

## v2.25.0

**Project-scoped daemon pipes — run icmg daemons side by side.** One machine
can now host several `icmg server` daemons (the dev daemon + one per project,
e.g. a game-server memory sidecar) by giving each its own pipe name:

```
icmg server start --pipe icmg-gameserver
icmg server exec  --pipe icmg-gameserver recall "npc reputation" --no-semantic
```

- **`--pipe <name>`** on every `icmg server` action (start/stop/status/exec);
  **`ICMG_SERVER_PIPE`** env as fallback. Precedence: flag > env > the
  `icmg-server` default. Names are validated flat (alnum/`-`/`_`/`.`) so a
  crafted value cannot escape the pipe namespace (Windows named pipes / unix
  sockets).
- Measured through the daemon: ping **81 ms** end-to-end (including client
  spawn — the pipe round-trip itself is sub-ms), `recall --no-semantic`
  **153 ms** vs 4.3 s cold semantic recall. Fast enough for NPC-dialogue-pace
  memory lookups; the per-user auth token still gates every request.

7 new tests. **2504/2504 ✓.**

## v2.24.0

**Landscape pack: grounded memory, honest gaps, real-workload bench, wired
compression.** Seven deterministic, zero-LLM features from the 2026-09 AI/AGI
landscape scan (agent-memory, context-compression, repo-view, MCP-security):

- **`memory-health --grounding`** — flags memories citing files the code
  graph no longer knows (written before a rename/delete); never deletes,
  noise-controlled (arXiv 2609.11060).
- **Evicted-vs-missed gap tags** in `memory-health --gaps` — `[missed]` =
  never held, store it; `[evicted]` = soft-deleted match, `icmg memory
  restore <id>` (arXiv 2609.08279).
- **`bench-recall --replay`** — replays `query_history` against the current
  store: hit-rate, regressed queries, token cost; exits 1 on regressions so
  CI can gate (arXiv 2609.24971).
- **Confidence cue** `[score|high/med/low]` on every auto-recall hit
  (arXiv 2609.24259).
- **`shrink --kind salience --graph-coherence`** — pulls back dropped lines
  citing files graph-adjacent to kept citations; opt-in, capped
  (arXiv 2608.30811).
- **`graph-skeleton --for <task> --focus`** — task-seed + 1-hop view with
  seed boost, so sparse seeds aren't drowned by hub files (arXiv 2609.16936).
- **MCP per-tool call policy** — `ICMG_MCP_DENY` csv + `ICMG_MCP_READONLY=1`
  enforced at `tools/call` time, denied schemas hidden from `tools/list`;
  default-off.

Also: Windows zip pollution fixed at the source (`build.ps1` + `pack-win.ps1`
share one runtime-DLL whitelist, hard zip content gate before upload).

35 new tests. **2497/2497 ✓.**

## v2.23.0

**Token-killer pack: deep-forget, dangling guard, schemas-on-demand.** Three
deterministic features from the 2026-09-07 research pass (arXiv 2609.04875
execution-state unlearning, 2608.04569 referential dangling, 2608.23992
SCOUT tool discovery), all zero-LLM:

- **`icmg forget <id> --deep`** — unlearning propagation. Forgetting
  soft-deletes ONE node, but its content typically leaked into derived
  artifacts (session snapshots, wflog entries, consolidated notes). `--deep`
  scans live nodes for residue by directional *containment* (how much of the
  forgotten token set an artifact holds — symmetric Jaccard under-scores a
  long snapshot holding a verbatim secret). Flag-only, never auto-deletes.
- **Dangling-reference guard** in `shrink --kind salience` — independent
  per-line selection can keep a line *using* an identifier while dropping the
  line *defining* it (34–60% of compressed outputs in the paper's benchmark).
  A post-pass pulls back first-mention lines of entities referenced by kept
  lines (CamelCase/ALL_CAPS/snake_case/scoped ids; capped).
  `--no-dangling-guard` opts out.
- **`icmg_tool_search` MCP meta-tool** — with `ICMG_MCP_PROFILE=core` the
  host sees 11 tools instead of 43 full schemas saturating the context window
  before the first query. The meta-tool ranks ALL registered tools by
  capability query and returns full `inputSchema` per hit: schemas load on
  demand. Hidden tools stay callable via `tools/call`.

15 new tests. **2462/2462 ✓.**

## v2.22.0

**Brain v2.22: the memory learns from its own usage.** Four deterministic
features from the 2026-08-25 research pass (Zep/Graphiti temporal-KG, Mem0,
MemoryOS, coarse-to-fine grounded memory), all zero-LLM:

- **Time-travel recall** (`recall --as-of T`) — point-in-time recall over the
  existing bi-temporal columns: what did we believe at T? Since-superseded
  facts reappear before their `invalidated_at`; facts not yet valid stay
  hidden. Accepts epoch, `7d`/`24h`/`30m` (that long ago), `YYYY-MM-DD` (UTC).
  Side-effect-free: no cache, no frequency bump.
- **Retrieval-failure ledger** (`memory-health --gaps`) — recall queries in
  the last `--days` (7) that returned ≤ `--max-results` (0) results are
  knowledge-gap signals: the agent asked, the brain had nothing. Strongest
  (most-asked) first, noise queries skipped, `--json` for tooling.
- **Quick-note promotion by heat** (`memory-consolidate --promote-quick`) —
  `quick:<epoch>` captures the agent kept recalling (`--min-freq`, default 3)
  get a permanent searchable topic (`hot:<kw1>-<kw2>-<kw3>`); cold ones keep
  aging out via decay. `--dry-run` / `--json`.
- **Coarse-to-fine recall view** — when a recall result set exceeds ~1200
  tokens, the strongest hits stay full-bodied and the tail collapses to
  1-line index rows (`recall --get <id>` fetches detail). `--full` opts out.

Fixed en route: SQLite CASE-expression affinity gotcha (`CAST(? AS INTEGER)`
required or a TEXT-bound param wins every comparison).

23 new tests. **2447/2447 ✓.**

## v2.21.1

**Multi-daemon spam fix.** On busy multi-user servers dozens of idle
`icmg.exe` processes accumulated per user. Root cause: concurrent hook calls
raced `ensureDaemon()`; every spawned rule-daemon created the *same* named
pipe successfully (`PIPE_UNLIMITED_INSTANCES`, no
`FILE_FLAG_FIRST_PIPE_INSTANCE`, no cross-process lock) and then parked in
`ConnectNamedPipe` forever. Fixed belt-and-braces:

- `RuleDaemon::acquireSingleton()` — per-user cross-process lock (Windows:
  named mutex `Local\icmg-rule-daemon-<user>`; POSIX: `flock` on
  `~/.icmg/rule-daemon.lock`). `run()` requires it; the losing daemon exits
  quietly.
- `CreateNamedPipeA` now passes `FILE_FLAG_FIRST_PIPE_INSTANCE`, so a raced
  second daemon can never share the pipe even if the mutex path regresses.

Cleanup on affected servers: `taskkill /F /IM icmg.exe` once, then update.

3 new tests (2419 total).

## v2.21.0

**Brain + token trio.** Three deterministic memory-quality upgrades, no LLM
required:

- **Session-aware recall delta** -- when the session TTL dedup suppresses
  memory nodes you already saw this session, `recall` now emits a single
  stdout line `[N prior memories still apply: #ids]` instead of silently
  dropping them (previously stderr-only). The agent keeps the reference
  without re-paying the tokens for full bodies.
- **Contradiction sentinel** (`memory-health --contradictions`) -- scans the
  memory store for node pairs that overlap heavily (Jaccard >= 0.6 default,
  `--jaccard-min` to tune) yet disagree: a negation marker on one side or a
  conflicting `key=value` fact. Flag-only, never deletes; each hit suggests
  the existing bi-temporal fix (`icmg memory invalidate <old> --by <new>`).
  Strongest-first ordering, capped at `--max` (default 25) so a 31k-node
  store stays readable. Verified live: caught real `icmg_version` and
  `prefix` conflicts at 100% overlap.
- **Adaptive recall depth** (`recall --adaptive`) -- recall limit follows the
  deterministic intent classifier from v2.20 effort-hint: simple task = 3
  results, unknown = 7, complex = 12. An explicit `--limit` always wins.

9 new tests (2416 total).

## v2.20.0

**Model-era capability pack (deep-research 2026-07-22).** As frontier models grew
1M-token windows, extended-thinking budgets, and multi-agent orchestration, the
token lever shifted from *how much* to trim toward *cache-hit rate* and
*reasoning-token* cost. Seven gaps researched; five shipped (two already covered
in-tree, not rebuilt):

- **Cache-aware context assembly** (`pack --cache-aware`) -- prompt caching
  (-90% cost / -85% latency, Anthropic) only pays off with a byte-stable cached
  prefix, but the old whole-blob wrap mutated on line 1 (per-task header) so the
  cache never hit. New `cache_layout` classifies sections (conventions / rules /
  graph / files = stable; task / recall / diff = volatile), orders stable-first,
  wraps ONLY the stable prefix, and reports an FNV-1a `prefix_hash` so drift is
  visible. Verified: two different tasks yield an identical prefix hash.
- **MCP tool annotations** -- every tools/list entry now carries
  `readOnlyHint` / `destructiveHint` / `idempotentHint` / `openWorldHint`,
  derived from each tool's `isMutating()` signal (fetch/ingest/sync are
  open-world). Lets an agent host plan safely (don't retry non-idempotent, warn
  before destructive). 41/41 tools annotated.
- **`icmg_graph_query` MCP tool** -- deterministic multi-hop structural search
  (`blast_radius` | `who_calls` | `path_between`): the cheap traversal a code
  model can't reconstruct from flat grep.
- **`pack --effort-hint`** -- deterministic extended-thinking budget
  recommendation from task intent + graph fan-out (`<icmg-effort>` directive;
  advisory, off by default).
- **`token-ledger stats` / `otel`** -- cache-hit ratio (the dominant 2026 cost
  lever) + honest cost estimate over the existing ledger; `otel` emits
  OpenTelemetry GenAI-style JSON offline.

All deterministic, no-LLM, local-first, TDD. Full suite 2406 tests. Anti-dup:
cross-session resume-brief already covered by `wakeup` + layer0
failed-validation extraction; multi-agent work-claim already shipped as
`agent_leases` + `session claim`.

## v2.19.1

**`icmg run` destructive-op guard: argv-aware, no more false positives.** The
guard that gates `rm -rf`/`Remove-Item`/`DROP TABLE`/etc. used a whole-string
substring scan, so any command that merely *contained* `rm ` + `-f`/`-r`
anywhere -- `grep 'rm -rf' notes.txt`, a path like `src/farm/`, a search pattern
-- was wrongly refused, and a `--yes`/`ICMG_ASSUME_YES=1` bypass set on an
auto-wrapped child command never reached the icmg process so it kept denying.
Now the detection is argv-aware (`isDestructiveArgv` in `run_args.hpp`): it flags
only when the *leading verb* is the destructive tool (skipping `env VAR=val` /
`sudo` prefixes and splitting a single quoted shell line), and a leading
`ICMG_ASSUME_YES=1` / `FORCE=1` env-prefix is honored as explicit bypass intent
(`hasInlineYesPrefix`). SQL statements passed as a db-CLI argument
(`psql -c "DROP TABLE t"`) are still caught; `git rm --cached` (non-destructive)
no longer trips. 10 new tests (`tests/cli/test_run_args.cpp`). TDD.

## v2.19.0

**graphify-parity ingest & graph pack.** Five gaps from the graphify landscape
research, closed: Office ingest (`.docx`/`.xlsx`), audio/video transcription
(faster-whisper), SQL schema graph (`.sql`/`.ddl`), HCL/Terraform graph
(`.tf`/`.hcl`), and one-shot multi-host wiring (`init --all-tools`/`--strict`).
34 new tests; 2364 C++ + 15 Python green.


- **`icmg ingest` now transcribes audio/video (`.mp4` `.mov` `.mkv` `.webm`
  `.mp3` `.wav` `.m4a` `.flac` …).** Closes gap G2 from the graphify research.
  Transcription via faster-whisper (sidecar `extract_media`; CPU int8 `base`
  model by default, overridable with `ICMG_WHISPER_MODEL/DEVICE/COMPUTE`).
  faster-whisper bundles its own audio decoding (PyAV), so ffmpeg is not
  required for common containers. Graceful when the dep is absent: a clear
  "install faster-whisper" message, never a crash. Media nodes are recorded as
  `video`/`audio` in the graph. TDD: sidecar tests skip the heavy run when
  faster-whisper is present and assert the dep-guard shape when it's absent.
- **HCL / Terraform extractor (`.tf` / `.hcl` / `.tfvars`).** Closes gap G4 from
  the graphify research. Top-level blocks (`resource`, `data`, `module`,
  `variable`, `output`, `provider`, `locals`, `terraform`, …) become graph nodes
  as `<type>.<labels>` (in `classes`), each block's local name in `functions`,
  and a `module` block's `source` becomes a `module:<source>` dependency edge
  (in `imports`). Comment-tolerant (`#`, `//`, `/* */`). New `HclExtractor`
  (`src/graph/extractor/hcl_extractor.{hpp,cpp}`), 8 tests. Scanner now maps
  `.tf`/`.hcl`/`.tfvars` → `hcl`. Verified E2E. TDD.
- **`icmg init --all-tools` / `--strict` — one-shot multi-host wiring.** Closes
  gap G6 (graphify's `install --strict` parity). Previously `init --tool <name>`
  handled one host CLI at a time and was hint-only for non-Claude-Code tools.
  Now `--all-tools` detects every supported host present in the project
  (Cursor, Windsurf, Zed, Codex, Copilot, OpenCode, Gemini, Amp) and drops a
  real icmg routing-rule file at each one's config path in a single run;
  `--strict` also wires hosts not yet detected (proactive). Claude Code still
  gets the full native hook setup. New pure, header-only `src/cli/tool_wiring.hpp`
  (`knownTools` / `routingContent` / `isToolPresent` / `writeRouting`), 6 tests
  (`tests/cli/test_tool_wiring.cpp`). Verified end-to-end. TDD.
- **SQL schema extractor (`.sql` / `.ddl`).** Closes gap G3 from the graphify
  research: `.sql` files now feed the code graph instead of only getting a
  generic regex scan. `CREATE TABLE` → table nodes, `CREATE VIEW/FUNCTION/
  PROCEDURE/TRIGGER` → routine nodes, `FOREIGN KEY … REFERENCES` / inline
  `REFERENCES` → `references:<table>` edges (table-to-table). Dialect-tolerant:
  `IF NOT EXISTS`, quoted / backticked / bracketed and schema-qualified names,
  line `--` and `/* */` comments stripped. New `SqlExtractor`
  (`src/graph/extractor/sql_extractor.{hpp,cpp}`), 10 tests
  (`tests/graph/test_sql_extractor.cpp`). Verified end-to-end: `icmg graph
  update` on a `.sql` file emits `[table]` / `[view]` nodes. TDD.
- **`icmg ingest` now reads Office documents (`.docx` / `.xlsx`).** Closes gap
  G1 from the graphify landscape research: graphify ingests office files, icemage
  previously only did PDF + image OCR. `.docx` extracts paragraphs + table cells;
  `.xlsx` extracts every sheet's cells (sheet-titled, tab-joined rows). Routed
  through the ingest sidecar (`multimodal/icmg_ingest.py` → `extract_office`,
  python-docx / openpyxl, graceful when a dep is missing). Office extraction is
  exact, so it skips the OCR confidence-gate / vision-recommendation path and is
  labelled `office` (not `image`) in the summary line. New standalone sidecar
  test suite `multimodal/test_ingest.py` (10 cases, wired into CTest as
  `test_ingest_sidecar`; skips office round-trips gracefully if the Python deps
  are absent). TDD.

## v2.18.0

**Filter-coverage telemetry goes proactive + a stray-`nul` daemon bug fix.** Five changes, all TDD:

- **`icmg savings` now self-diagnoses filter-coverage gaps.** It surfaces the command verbs burning the most raw output while Tkil saves the least — i.e. missing or weak filters. Born from two same-week incidents (`git log` 7-char hash regex miss, `gh api` 0% filtered) that were both found *reactively* only after a human eyeballed `token_ledger`. Now a coverage hole shows up in the dashboard the moment it costs tokens.
- **`icmg learn` turns those gaps into an actionable recommendation** — for each high-waste verb it prints the concrete next step (JSON-minify filter for `gh`/`curl`-style verbs, extend the matching filter for `git`/`docker` dispatchers, or a generic cap/summarise filter otherwise), pointing at the exact `src/tkil/filters/` pattern.
- **`icmg savings --json` now exposes a `filter_gaps` array** so the badge/CI/tooling can flag an uncovered high-waste verb without parsing prose.
- **Fix: stray `nul` file bug.** `RuleDaemonClient::ensureDaemon()` spawned the daemon via `safeExecShell()` with a cmd.exe-specific redirect string (`start /b icmg rule-daemon start >nul 2>nul`). `safeExecShell()` prefers bash whenever `bash.exe` is found — so on any Windows box with Git installed this ran under bash, where `start` is unknown (daemon never spawned) and `nul` is an ordinary filename, so `>nul` created a literal `nul` file in the current directory *on every `icmg` invocation*. Fixed with a plain-argv spawn (`daemonSpawnArgv()`) via `safeExec()` — no shell in the middle.
- **Audit: three more `safeExecShell` sites** (`schedule_helper`, `backup_cmd`, `service_cmd`) carried the same Windows-`nul`-through-bash hazard; all now route through a new bash-safe `core::suppressStderr()` helper (`2>/dev/null`).
- **`icmg doctor` now sweeps leftover `nul` files.** The spawn fixes above stop *new* stray `nul` files, but the ones already created (one per prior `icmg` invocation, scattered across the cwd, `~`, and `~/bin`) remained — and a bare `nul` on `PATH` (`~/bin/nul`) actively breaks tooling. Doctor now finds and removes them (reported under `[nul]`; `--dry-run` lists without deleting). Deletion uses the Win32 extended-length prefix (`\\?\` + `_wremove`) because a plain remove of a final `nul` component is intercepted by Windows' DOS-device mapping and silently targets the NUL *device*, leaving the real file on disk. New `src/core/nul_sweep.hpp` (`isStrayNulName` / `sweepStrayNulFiles` / `removeStrayNul`), 8 tests.
- **Build fix (CI hotfix on top of v2.18.0).** The v2.18.0 tag referenced `tests/core/test_nul_sweep.cpp` from `CMakeLists.txt` but the source (and its `nul_sweep.hpp` header) were never `git add`ed, so the CMake *generate* step failed on the Linux/macOS runners (`Cannot find source file` → `No SOURCES given to target: icmg_test`). Both files are now committed.

**2340/2340 tests ✓** (Windows; +2 POSIX-only remove-path tests on the Linux/macOS runners).

## v2.17.0

**`gh api` JSON output had zero Tkil filter coverage.** Found while investigating why a release/CI-heavy session's "Command filter" savings showed only ~17% (much lower than the 60-99% typical for git/grep/build commands) — `gh api <endpoint>` had no `CmdType` at all, so every call fell through to `CmdType::Default` and passed through raw. Production telemetry: a single `gh api gists/<id>` call emitted 36,741 raw bytes with `filtered_bytes` IDENTICAL to raw (0% saved). New `GhFilter` minifies `gh api`'s default pretty-printed JSON (2-space indent) when it round-trips as valid JSON — a strictly lossless transform (the parsed value is byte-for-byte identical before/after), typically cutting 30-50% of bytes. Non-JSON `gh` output (`gh pr view` tables, plain-text errors) and malformed/truncated JSON both fall through to raw passthrough unchanged — never invents a truncation that could hide real API data. New `CmdType::Gh` + detector patterns for `gh api/pr/issue/release/run/repo/gist/workflow`. TDD: 5 new tests first (`test_gh_filter.cpp`), all green. Verified live against a real `gh api` call. **2309/2309 tests ✓.**

## v2.16.0

**Fix `icmg savings` daily-history bug (user-reported).** The "Daily real-token history" block (console + `--html`) aggregated a DIFFERENT source than the headline "Real API tokens" number — it shelled out to `context-budget --all-sessions`, bucketing by transcript-file MTIME with a TEXT-LENGTH ESTIMATE, while the headline reads `token_ledger` directly. Symptom matched exactly: busy multi-day sessions vanished (only the file's last-mtime day got credited) and shown days were off by 2-1000x. Fixed with `aggregateTokenLedgerByDay()`, a pure function (`token_ledger.hpp`) that buckets `token_ledger` itself by each row's own local-calendar day — now both numbers always reconcile against the same source of truth. Wired into both the console daily list and the `--html` daily table (the HTML table's misleading "Sessions" column, which was actually counting transcript-derived buckets, is now correctly labeled "Turns"). TDD: 5 new tests written first (`test_token_ledger.cpp`), including a regression guard for the exact reported symptom — a busy day with many turns must never be dropped. **2304/2304 tests ✓.**

## v2.15.2

**Search-accuracy hardening part 2: 2 more root-cause fixes (found by continuing the v2.15.1 telemetry investigation), plus a stale-headline-numbers correction.** (1) After fixing the `bash -c` shell-wrapper misclassification in v2.15.1, a sibling project's savings-dashboard baseline still sat at only ~33-40%. Root cause: a companion agent-harness codebase also wraps commands as `powershell -NoProfile -ExecutionPolicy Bypass -File <temp>\run.ps1`, writing the real command into a temp script file rather than the command string itself — `Detector::detect()` never unwrapped this shape either (3511 production invocations, 12.7MB raw, only ~38% filtered). Fixed with a best-effort read of the script's content at classification time (safe: `detect()` runs before execution, so the script is normally still on disk; degrades silently to `Default` if the file is gone). (2) Continuing the same investigation past the wrapper fixes (baseline still ~42%) found `GitFilter`'s commit-hash regex required an 8-40 char hex prefix, but `git log --oneline` — the overwhelmingly common default — prints Git's own 7-char short hash, so the regex never matched and the "cap at 30 entries" truncation was structurally unreachable (a single `git log --oneline` call emitted 76,551 raw bytes with 0% filtered). Fixed with a one-character regex change (`{8,40}` → `{7,40}`). Both `SearchFilter` and `GitFilter` had **zero prior test coverage** — `GitFilter` now has 3 new tests exercising it through the same `Registry<BaseFilter>` lookup path Tkil itself uses. Also: this release corrects a **long-standing stale headline number** unrelated to the above fixes — the README's CLI-commands badge said "95+" while `grep -c ICMG_REGISTER_COMMAND` shows **200** actually registered (drift predates this session; the GitHub repo "About" description was also updated, both are now part of the standing release docs-sync gate going forward). All TDD, deterministic, zero-LLM. **2298/2298 tests ✓.**

## v2.15.1

**Search-accuracy hardening: 5 root-cause fixes found via production telemetry, not speculative research.** (1) Hybrid recall's BM25 normalization used a rank-POSITION fallback (top candidate=1.0, decreasing by list index) instead of the real `bm25_score` magnitude already populated by `Scorer::rank()` — distorted the blend for both near-tied and wildly-different candidates. Fixed via a new pure `Scorer::normalizeMinMax()`. (2) **Entity-linking recall boost** — `extractEntities()` tagged memory `keywords` with url/ip/env/mention tokens at CAPTURE time (since 2026-06-07) but recall never cross-referenced the QUERY's own entities against them; a query naming the same concrete URL/env-var/@mention as a memory now gets a deterministic top-up via `Scorer::entityOverlapScore()`. (3) The documented `--fuzzy` CLI flag ("Fuzzy search fallback") was a literal no-op — the parameter was `bool /*fuzzy*/`, never read. Now wired to a real bounded-Levenshtein fallback (`Scorer::levenshteinCapped`/`fuzzyTokenOverlap`) that only fires when the exact BM25 pass returns empty. (4) Investigating a user-reported savings-dashboard anomaly (one project showing only ~1% average Tkil filtering vs ~99% in a sibling project) found every Tkil filter's truncation logic bounded output by LINE COUNT only, never byte size — a single pathological command (one giant line, no newlines) sailed through 100% unfiltered (472,581,003 raw bytes, 0% saved, confirmed in production telemetry). Fixed with a universal 2 MiB `capRawBytes()` gate inside `splitLines()`, the one function all 19 registered filters call first. (5) Same investigation found commands routed through a shell wrapper (`bash -c "..."`, or the full-path `"...\bash.exe" -c "..."` shape) never matched any classifier pattern (2206 production invocations, only 1.2% filtered) because `Detector::detect()` only prefix-matched the OUTER wrapper string; it now unwraps `bash`/`sh`/`zsh`/`dash -c` wrappers (incl. a leading `export VAR=...;` preamble) before classifying the real inner command. All five fixes are TDD (RED confirmed before each implementation), deterministic, zero-LLM. **2291/2291 tests ✓.**

## v2.15.0

**2026 feature-research backlog: seven deterministic (no-LLM) memory & agent features.** `icmg emit-agents-md` syncs an icmg-first routing block into `AGENTS.md` so non-Claude agents (Cursor, Copilot, Codex, Aider, Gemini CLI) inherit icmg-first behavior. **Bi-temporal fact invalidation** — facts carry `valid_from`/`invalidated_at`; a superseded fact is kept for history but excluded from recall (`icmg memory invalidate`). **Causal-fact retrieval** — typed causal edges + a 1-hop recall expansion over BM25 surface a cause that doesn't lexically match the query (`icmg memory link`, `recall --causal`). **Two-tier recall scheduling** — cheap BM25 by default, escalate to the ~5-6s semantic tier only for hard queries (`recall --auto-tier`). **Pre-flight prompt rewrite** — `icmg agent --rewrite` honesty-gated context compression with the system prompt + task protected verbatim. `icmg compress-prompt` exposes that honesty-gated salience compressor as a first-class op. `icmg skill-bank` distills successful command trajectories into a bounded, reusable skill bank with success-rate attribution. Plus an `ICMG_NO_DAEMON` escape hatch fixing a recall hang on a half-open daemon pipe. **Full suite 2260/2260 pass.**

## v2.14.0

**Token-efficiency arsenal: seven new levers to cut recurring spend.** A cohesive pass at the biggest structural costs of an agent session — noisy command output, transcript re-send, and per-turn tool schemas. (1) **`icmg run --nano`** — symbol-only compression: build/test/lint diagnostics collapse to one dense line each, `file:kind:code:line` (e.g. `src/main.rs:err:E0423:12`), across gcc/clang/rustc + MSVC, with order-preserving dedup. Targets 95%+ savings on repeat builds. (2) **`icmg run --gist`** — a one-line, domain-aware TL;DR of command output (`12 passed, 3 failed. first fail: user.rs:45` / `+42 -15 across 6 file(s)` / `3 commit(s): …`), heuristic and sub-millisecond, no LLM. (3) **`icmg learn`** — cross-session learning: mines the persistent `commands` table (frequency + output-line stats accumulated across every session) to flag commands that are consistently noisy — frequently run, large output, mostly filtered — and recommends a tighter mode per command. (4) **`ICMG_AUTO_ROUTE=1`** — turns that advice into action: `icmg run` auto-applies `--nano`/`--gist` to a command with a learned "noisy" verdict (opt-in; default off = unchanged behaviour). (5) **`icmg transcript cost`** — re-send amplification analysis: an agent re-sends the entire prior transcript every turn, so an entry at position *i* of *N* is paid for *(N−i)* times; this quantifies raw vs true re-send tokens, the amplification factor, and ranks the hotspots to compact first (large *early* entries dominate). (6) **`icmg mcp audit`** — tool-schema diet: measures the per-turn token cost of every registered MCP tool's name + description + schema, totals the fixed budget, and flags disproportionately large tools as trim candidates. (7) **Recall tier tie-breaker** — memory tier (hot/warm/cold) now breaks *near-equal* recall scores in favour of hotter memories (opt-in `ICMG_RECALL_TIER_BOOST`), implemented as a stable tie-breaker rather than a score multiplier so it provably cannot regress well-separated rankings. All pure-logic cores are unit-tested; **+34 tests, ctest 100%, build green (Windows).**

## v2.13.2

**Fix: err126 root cause on Windows Server (clock_cast → icu.dll).** Traced a recurring err126 to `std::chrono::clock_cast` pulling in `icu.dll`, which is absent on stock Windows Server 2019; two call sites (`bundle_cmd`, `graph_cmd`) now use direct epoch arithmetic in `file_time.hpp` instead. Added a throw-site diagnostic (`throw_site.hpp/cpp`) and a `doctor` write-probe for faster future triage. **1331 tests ✓.**

## v2.13.1


**Fix: err126 recurrence on Windows Server despite the v2.13.0 Vulkan gate.** The v2.13.0 headless gate checked only that the registry key `HKLM\...\Khronos\Vulkan\Drivers` had ≥1 value — but each value's *name* is the path of the driver's JSON manifest, and an uninstalled/stale GPU driver commonly leaves the registry value behind after the manifest file is gone. On such hosts the gate false-positived ("ICD present"), `llama_backend_init()` ran, `vkCreateInstance` failed, and the process still crashed with err126. Two-layer fix: (1) **Manifest-on-disk verification** — `vulkanIcdPresent()` now enumerates the registered manifest paths and requires at least one to actually exist on disk (no-throw `fs::exists`); stale entries no longer count as presence. The decision core (`anyIcdManifestPresent`) is pure and unit-tested (stale-only → absent, mixed live+stale → present, empty → absent). (2) **Error boundary around backend init** — the local LLM is an optional subsystem, so `llama_backend_init()` is now wrapped in try/catch in the `LlamaRunner` ctor: any init failure (e.g. `vk::SystemError` from a broken driver) degrades to "LLM unavailable, command continues" instead of killing the whole command. Instant host-side workaround (no upgrade needed): set `ICMG_GGML_NO_VULKAN=1`. **2166/2166 tests (+4 new).**

## v2.13.0

**WASM language extractors + host-caps: teach icmg a new language by dropping a `.wasm`, no rebuild.** Extends the sandboxed WASM skill system (previously filter-only) with a second ABI and a host-call seam. (1) **`extractor-v1` ABI:** a registered `.wasm`/`.wat` module can now act as a language extractor — it receives a source file and returns a JSON `{context, imports, namespaces, classes, functions, tables}` that maps 1:1 to icmg's `ExtractResult` and feeds straight into the code graph. Module exports `icmg_alloc(len)->ptr` + `icmg_extract(ptr,len)->i64` (packed `outPtr<<32|outLen`), mirroring the proven `filter-v1` calling convention; output is parsed defensively (non-string array entries dropped, malformed JSON fails open to an empty result — a broken skill degrades to "no symbols", never a crash). (2) **Auto-applied on scan:** `graph scan`/`graph update` loads registered extractors once per scan and consults them — an extractor fills a language gap (no built-in) or, with `priority > 0`, overrides a built-in. Manifest carries `language`, `extensions`, `priority`, and a `min_icmg` semver floor. (3) **CLI:** `icmg skill wasm add/list` now recognize both filter and extractor manifests by kind; new `icmg skill wasm test <name> --file <src>` runs an extractor over a source file and prints the extracted symbols. (4) **Host-caps enabler:** modules may optionally `(import "icmg" "log" (func (param i32 i32)))` — `icmg.log(ptr,len)` sends a memory slice to the host for observability, defined via a wasmtime linker. Fully backward-compatible: import-less modules instantiate exactly as before, and on an older `wasmtime.dll` lacking the linker symbols host-caps silently disables while core filter/extractor keeps working. This is the seam for future read-only host calls (`icmg.recall`, `icmg.graph_symbol`) — the sandbox stays strict; only explicitly-defined functions are reachable. Build safety-net: `build.ps1` now ensures `wasmtime.dll` + its `libzstd.dll` dependency sit next to the raw build-dir exe. **2162/2162 ctest (Windows), +30 new tests.**

## v2.12.0

**Fix: `icmg find` Unicode crash + build.ps1 auto-installs the live binary.** (1) **Unicode crash fix (issue #221):** `icmg find` crashed with Windows error 1113 ("no mapping for the Unicode character exists in the target code page") when a scanned path contained non-ANSI filenames. Three call sites in `find_cmd.cpp` that passed paths through `.string()` (which lossily narrows to the active code page) now use `pathU8()` for UTF-8-safe handling of user-controlled filenames. (2) **build.ps1 live-bin install:** after a successful build, `build.ps1` now auto-updates the in-use `~/bin/icmg.exe` via a Windows-safe rename→copy→kill→cleanup sequence (rename old to `.old` so the open handle releases the name, copy the fresh exe into the freed slot, terminate any running `icmg.exe`, then delete `.old`). No more manual copy step — and no "file in use" failure. (3) **Embedded migration parity:** migration `0046` (delta-output snapshot columns on the `commands` table) is now embedded in shipped binaries, closing an embedded-drift gap.

## v2.11.2

**Ergonomics: close three RAW=1 escape holes so the model picks icmg instead of shelling out.** Born from a 2026-06-28 audit of 3,353 wrong native-tool instincts (419 genuine RAW=1 bypasses). (1) **`icmg calc "<expr>"`** — an offline arithmetic/stat evaluator (recursive-descent: `+ - * / %`, right-assoc `**`, `sqrt/abs/floor/ceil/round/log/ln/exp/sin/cos/tan`, variadic `min/max/sum/avg`, `pi`/`e`). Closes the ~40× python/node throwaway-compute escape. Pure logic in `calc_eval.hpp`. (2) **`icmg context <file> --head N` / `--tail N`** — first/last N lines, line-numbered and memory-aware, replacing native `head`/`tail` (~47× escape). (3) **Pipe-aware bash redirect** — the 2026-06-28 search audit found 82% of search escapes were grep used as a *pipe filter* (`ls|grep`, `curl|grep`), which is not codebase search and where `icmg find`/graph structurally don't apply. A new pipe-aware classifier (`bash_redirect.hpp`, exposed via `icmg hook bash-advice`) now **exempts** a pipe ending in a self-filter (grep/head/tail/wc/sort/uniq), gives a **correctly-quoted** `icmg run "<pipe>"` redirect for non-filter pipes (the old unquoted advice leaked the tail stage back to native), and per-tool advice for single commands (`sed`→fuzzy-edit, `python`→calc, `tail/head`→context). Two evaluator bugs found + fixed by adversarial review (`-2**2` precedence, malformed `1..2`). **+5 test files, ctest 100%.**

## v2.11.1

**Fix: disable popup-killer auto-start in hooks.** The B:/ MSYS drive-letter popup is now prevented at source via `MSYS_NO_PATHCONV=1` + `MSYS2_ARG_CONV_EXCL=*` in `build.ps1`, so the popup-killer daemon is no longer needed on startup. Two auto-invocations of `icmg popup-killer ensure` (in `SessionStart` and `UserPromptSubmit` hooks) have been commented out. This eliminates the risk of the daemon auto-dismissing legitimate Win32 dialogs (Save As, Print, etc.) from Firefox, Edge, SSMS, and other apps. Manual invocation via `icmg popup-killer run` remains available if ever needed.

## v2.11.0

**Covenant + task store: deterministic cross-session injection.** (1) **`icmg covenant add/list/inject`:** a must-hold rule store that emits ALL active covenants on every SessionStart and post-compact — full enumeration, never BM25-sampled, never silently truncated. `--max-items` cap always emits a visible `[+N more]` marker. Empty store emits nothing. (2) **`icmg task add/list/doing/done/reopen/inject`:** a parked-work-item store that survives across sessions and compaction. `inject` outputs open tasks (`todo`+`doing`) with `doing` listed first; done tasks are silent. (3) **Hook wiring:** `icmg-covenant-task-session.sh` fires on every SessionStart and post-compact. Opt-out via `ICMG_NO_COVENANT_TASK=1`. Migration `0045` adds `covenant` + `task` tables with zone partitioning, priority ordering, and soft-enable/disable. **2027/2027 ctest (Windows + Linux), +17 new tests.**
## v2.10.0

**Graphify parity: a natural-language queryable knowledge graph, markdown/shell extractors, and edge-confidence labels.** (1) **`icmg graph-query query "<NL>"`:** ask the code graph in plain language -- seeds from FTS search, expands a bidirectional BFS subgraph (depth + max-node capped), and answers via the local LLM when available, else prints the raw subgraph (`--no-llm`/`--json`, always offline-safe). **`icmg graph-query explain "<node>"`** describes a node and its 1-hop neighbors. Path and report intentionally reuse the existing `graph-path` / `graph-report` (no duplicate commands). (2) **Markdown + shell symbol extractors:** `.md`/`.markdown`/`.rst`/`.txt` map H1/H2/H3 to symbols and `[text](target)` / `[[wikilink]]` to graph edges; `.sh`/`.bash`/`.zsh`/`.ps1`/`.psm1` map `function foo()` to symbols and `source ./lib.sh` to edges. (3) **Edge-confidence labels:** every `graph_edges` row now carries `EXTRACTED` (direct parse) / `INFERRED` (name-match heuristic) / `AMBIGUOUS` (low-confidence) so the query engine knows how much to trust each link. (4) **Router precision fix:** `icmg suggest` / `map` / `ask` now match curated synonym keywords, so "who calls this function" routes to `graph-callers` (not `graph-callees`). (5) **De-dup:** `graph-clean` is now a thin alias for `graph-prune` (was a byte-for-byte duplicate). Also fixed a latent Phase-1 bug where the edge-confidence migration was mis-placed (global vs project DB + missing from embedded migrations), so the column is now created in shipped binaries. **2010/2010 ctest (Windows + Linux), +12 new tests.**

## v2.9.0

**Graph-traversal find, graph clustering `--project` mode, and Leiden community detection.** (1) **`icmg find --depends-on <file>`:** BFS forward-closure via GraphStore — lists all files that `<file>` transitively depends on. (2) **`icmg find --used-by <file>`:** BFS reverse-closure — lists all files that transitively depend on `<file>`. Both support `--depth N` (default 10). (3) **`icmg graph-cluster --project`:** pulls live edges from GraphStore and runs Leiden clustering, grouping files into communities with `--top-n` and `--json` output. (4) **Tree-sitter C++ extractor:** namespace-qualified symbol names, struct `kind='struct'`, full AST coverage. 5 new TDD tests each. **1983/1983 ctest (Windows + Linux).**

## v2.8.4

**Context versioning, compact handoff, perplexity salience scorer, and full gitignore-style `.icmgignore`.** (1) **`icmg compact`:** synthesizes a compact session-handoff summary from recent memory nodes + `.remember/now.md` / `.remember/recent.md` into `.icmg/compact-handoff.md` (and stdout); saves 60–80% tokens vs re-reading full history on session resume. (2) **`icmg context-commit / context-branch / context-merge`:** Git-style context versioning stored in `.icmg/ctx-vcs/` — snapshot the current context bundle as a timestamped JSON commit, switch to a named branch to isolate a reasoning path, then merge two branch snapshots; inspired by the GCC-paper finding that structured context versioning improves SWE-Bench scores 80%+. (3) **`icmg shrink --scorer=llama`:** LLMLingua-style perplexity salience scoring slot; routes through the local llama backend when available, falls back to heuristic. (4) **`.icmgignore` full glob support:** upgraded from exact-path + `*.ext` only to full gitignore semantics — `**`, `?`, `!negation`, `dir/*` — with last-rule-wins matching, same feature set as `.gitignore`. 10/10 new tests. **1962/1962 ctest (Windows + Linux).**

## v2.8.3

**Seven token-efficiency commands in one batch — read smarter, shrink harder, diff leaner.** (1) **`icmg smart-read <file>`:** auto-picks the read strategy by file size: `>50 KB` → symbols-only list (no body), `10–50 KB` → first 100 lines, `<10 KB` → full — so the right amount of context arrives without tuning. (2) **`icmg batch-read <f1> <f2> …`:** reads N files in a single tool call, separated by `=== <file> ===` dividers (`--limit N` lines per file), collapsing N sequential reads into 1. (3) **`icmg context --symbols-only`:** emits the symbol list only (no body, no memory) — ~80% token savings on large files. (4) **`icmg context --skeleton`:** emits only the first line of each symbol (function signatures without body). (5) **`icmg shrink --aggressive`:** drops comments, collapses blank runs, and abbreviates `std::` tokens; pairs with `--kind salience --scorer=llama` for perplexity-guided line selection. (6) **`icmg diff-summary --compact`:** strips context lines from diff output, keeping only `+`/`-` and `@@` headers — smallest possible diff for AI review. 8/8 new tests. **1952/1952 ctest (Windows + Linux).**

## v2.8.2

**Five new commands — fuzzy patch, time-bounded recall, memory export, context re-read delta, and intent-ranked find.** (1) **`icmg patch <file>`:** applies a unified diff to a file with ws-tolerant matching (same L1/L2/L3 cascade as fuzzy-edit); safer than raw `patch` on AI-generated diffs that drift whitespace. (2) **`icmg recall --since <date>`:** filters recall output to nodes created/touched after a timestamp (`2026-06-01`, `7d`, `yesterday`) — lets you see only what changed recently without wading through the full corpus. (3) **`icmg memory export`:** dumps the full memory store to JSON/CSV for backup, offline search, or migration. (4) **`icmg context <file> --diff`:** pack_delta mode — sends only lines changed since the last context read of this file (60–80% savings on iterative re-reads). (5) **`icmg find` PageRank boost:** intent search now ranks results by Personalized PageRank seeded from the query terms, so the files that actually matter for the task surface first. **1944/1944 ctest (Windows + Linux).**

## v2.8.1

**`icmg fuzzy-edit` — whitespace-tolerant file edits that don't fail on indent drift.** The standard `old_string` / `new_string` edit fails when an AI emits the right code but wrong indentation (2-space vs 4-space, trailing spaces). `icmg fuzzy-edit <file>` runs a three-level cascade: **L1** exact substring (with a line-boundary guard that prevents a 2-space pattern matching inside a 4-space line), **L2** whitespace-normalized per-line match (strips leading/trailing whitespace per line, preserves the file's actual indentation in the replacement), **L3** anchor-line match (first non-empty line of old_string as anchor, replaces N lines). CRLF-transparent; `--dry-run` to preview; Jaccard closest-match hint in error messages. 6/6 TDD tests. **1938/1938 ctest (Windows + Linux).**

## v2.8.0

**Three KV-cache-aware token-saving wins -- icmg now tells you when your prompt stops caching, keeps its tool list stable, and turns spilled output into an actionable pointer.** Grounded in the context-engineering finding that KV-cache hit rate is the #1 cost lever (cached input is billed ~10% of fresh), this release closes the loop measure -> optimize -> measure. (1) **Cache-hit advisor (`icmg savings --cache-advisor`):** the token ledger already showed an aggregate cache-hit rate; the advisor reads it as a **trend**, splitting per-turn samples into a prior vs recent half and comparing mean hit-rate. A meaningful drop flags that **volatile content leaked into the cached prefix** (a per-turn timestamp, a memory-inject that changes every turn) and is busting the cache -- with the concrete fix (move volatile content to the end of the user turn, keep the prefix append-only). Auto-prints on a degrading verdict; on real data (760 turns) it reports `cache-hit stabil di 94%, prefix konsisten`. (2) **Stable tool list (anti KV-cache bust):** `Registry::keys()` iterated an `unordered_map`, so its order was nondeterministic between builds/runs. The MCP server advertises the tool list every connection and those definitions sit in the AI client's **cached prompt prefix** -- a reshuffled order silently busts the client's KV-cache. `keys()` is now sorted once, so every enumeration (incl. `tools/list`) is stable by default; callers that already sorted become harmless no-ops. (3) **Filesystem-as-context -- actionable spill reference:** `capOutput` already spilled over-budget output to a temp file, but the footer was a dead-end (`N bytes spilled to <path>`). It is now a **just-in-time pointer**: it names the path, states the full line count, and tells you exactly how to retrieve it (`Read <path> (use offset/limit to page) -- do NOT re-run the command`), so a large observation lives on disk while the context holds only a cheap, actionable reference. **1925/1925 ctest (Windows + Linux), +11 new tests.**
## v2.6.0

**`icmg compress` now learns, self-seeds, and forgets -- a self-improving compression vocabulary that stays relevant over time (Adaptive Output Gate).** Compression used to rediscover its glossary from scratch on every call, so high-value recurring phrases (paths, long identifiers, boilerplate) that appeared only once in a given input were never substituted. The new Adaptive Output Gate closes that loop end-to-end. (1) **LearnedGlossary** -- a cross-session SQLite vocabulary (`CREATE TABLE IF NOT EXISTS`, no migration) that records which glossary aliases actually recur, accumulating hits + attributed token-savings per phrase; learning survives session boundaries. (2) **Self-seeding:** `compress` loads `LearnedGlossary.suggest(min_hits)` into the compressor's new `seed_phrases` before each run, substituting proven phrases via a distinct `@S<n>` alias namespace **even at per-call frequency 1** -- which per-call discovery (min-freq 5) could never catch. Round-trip stays lossless (`@S` added to the strict expand leftover-check); `--no-seed` opts out; `compress.seed_min_hits` config (default 3, <=0 disables). (3) **Durable, not just bigger:** the glossary was append-only -- `last_seen` was tracked but never ranked, so stale high-savings phrases permanently outranked fresh ones and the table flooded with noise. Now `decayedValue()` applies an exponential half-life (30-day default in the live seed path) so recently-used vocab rises and stale sinks, and `prune()` forgets dead weight (old **AND** below min-hits; high-hit phrases never aged out), self-maintained per run via `compress.seed_prune_days` (default 90). Mirrors the `imem` BM25+recency+importance model. (4) **Compress-before-cap** output gate (`icmg context --gate`) emits a lossless glossary instead of a lossy `truncated` footer when output would exceed the byte cap. Seed count is folded into the tool-call cache key so a changed vocabulary never serves stale output. 1870/1871 ctest (1 pre-existing order-dependent skill-manifest flake, passes isolated).
## v2.5.1

**`icmg verify --help` works from any directory -- no `.icmg/` required.** `VerifyCommand::run()` opened the project SQLite DB before checking for `--help`, so `icmg verify --help` (and any invocation from a directory without a `.icmg/`, e.g. a fresh checkout or `ctest` run from `build/`) failed with `unable to open database file` instead of printing usage. The `--help` early-exit now runs *above* the `core::Db` constructor. Hardened the verify_cmd test with a `VerifyDbGuard` RAII that redirects the project DB to a local `*_test.db` and pre-creates the `verifications` table, so the suite no longer depends on ambient cwd state. 1857/1857 ctest (Windows + Linux).
## v2.5.0

**Memory recall grew up: citable, time-aware, and disclosure-first -- plus a privacy redactor and a store that tags itself.** A batch of recall/memory UX upgrades. (1) **Citable recall:** `icmg recall` prints `[score] #id <icon> topic` by default so any result can be referenced by id, with a typed icon (decision/fix/note) at a glance. (2) **Progressive disclosure:** `recall --index` then `recall --get <id>` lets you skim a compact index and pull a full node only when needed; `recall --timeline` gives a chronological day-grouped view (newest first); `recall --by file` buckets memories by the source file they mention. (3) **Store safeguards:** a `<private>...</private>` redactor strips secrets before persistence, and automatic keyword derivation (stopword-filtered, deduped, capped at 6) kicks in when `--kw` is omitted. (4) **wake-up** gains a typed-icon legend, per-decision icons, and a token-cost footer. (5) **Operability:** `icmg serve` exposes `GET /api/health` (status/uptime/db/counts/version JSON); `icmg install` does smart version caching -- skips a reinstall when running and installed versions match (`--force` / `--status`). (6) **`icmg init` auto-wires grep hook:** generates `.claude/grep-hook.js` + merges `PreToolUse[Grep]` entry into `.claude/settings.json` (idempotent, upgrade-safe). (7) **Graph `--since` mtime fix (Windows):** `file_time_type` uses NTFS epoch (1601-01-01); comparing its duration directly to a unix-epoch cutoff was off by ~116 years, causing `--since` to always include all files. Fixed via `clock_cast` (C++20) or portable `stat()` fallback (C++17). (8) **Graph `--parallel` no longer deadlocks:** previously spawned N subprocesses writing the same SQLite DB -- large change-sets (>32 files) hit `database is locked`; collapsed to a single in-process Scanner that batches all changed files sequentially (no cross-process DB contention). `--force` added to trigger full xref rescan. 1818/1818 ctest (Windows + Linux).
## v2.4.2

**`icmg run` works on plain Windows (no git-bash), plus graph-precision + store-latency fixes.** (1) **non-MSYS `icmg run`:** was fully broken on Windows without git-bash (`CreateProcess failed: 2`) -- relied on CreateProcess PATH-search that misses `System32\WindowsPowerShell\v1.0` + the Store `pwsh` alias. Now resolves the shell to a FULL path (`resolveWinShell`) used verbatim, and the not-found retry falls back through PowerShell for builtins/cmdlets (echo/dir/Get-ChildItem). A whole platform config goes broken -> working. (2) **Graph edge-noise:** a `call:<name>` resolved to an edge for EVERY same-named symbol; common names (run/get/value) fanned out into dozens of false `calls` edges inflating unrelated/third_party PageRank. `filterCallTargets` now leaves a name with > 4 definitions unlinked. (3) **Store latency:** dup-check scanned the whole corpus (O(N) Jaccard) every store; bounded to recent 500 + hoisted the query tokenizer + git-sha now read from `.git/HEAD` (no subprocess). 1763/1763 ctest (Windows + Linux).
## v2.4.1

**`icmg run "<shell line>"` works again -- pipes, `&&`, and redirects no longer break.** Two long-standing bugs in how `icmg run` handled a single quoted command string. (1) A whole-command token like `icmg run "echo hi"` was *re-quoted*, so the underlying `bash -c` saw `"echo hi"` as one word -> `command not found`; fix: a single command token is now a verbatim shell line. (2) A piped command like `icmg run "ls | grep x"` had its `|` split into a literal arg fed to `ls`; fix: new `hasShellOperators()` routes any command with an *unquoted* `|` / `&&` / `;` / `>` / backtick / `$(...)` through the shell instead of argv-exec -- for both the buffered and `--stream` paths. Quoted operators (`grep 'a|b' f`) stay literal on the fast argv-safe path. 1755/1755 ctest (Windows + Linux).
## v2.4.0

**The code graph now ranks by PageRank -- and you can steer it at your task.** (1) **PageRank ranking:** `graph skeleton` and `graph recent` ranked files by 1-hop *degree* (bundled headers dominated); they now rank by **PageRank** -- importance propagates transitively (a symbol referenced by important symbols outranks one referenced by many trivial ones, the aider/RepoGraph ranking) and each edge is **confidence-weighted** (`inherits` > name-based `calls`). Pure power-iteration, no new dependency. (2) **Task-personalized:** `graph skeleton --for "<task>"`, `graph recent --for "<task>"`, and `icmg pack "<task>" --pr` seed a **Personalized PageRank** from the task terms so the most relevant code surfaces first; pack's default path stays fast (no full-graph load). (3) **Clean by default:** vendored/third_party files, sibling projects that leaked in via cross-project edges, and test files are filtered from graph views (`--include-vendored` / `--all-paths` / `--tests` to include), so a skeleton maps *your* production code. 1750/1750 ctest (Windows + Linux).
## v2.3.1

**The B:/ "cannot find drive" popup killed at the source, plus a self-enforcing memory gate that actually fires.** (1) **B:/ popup root fix** -- the modal "insert disk" popup (and its beep) that flashed during `icmg recall`/`context` under git-bash is gone at the *root*: MSYS's path-converter was rewriting cmd.exe flags that look like POSIX paths into drive paths (`/B` -> `B:\`), and the nonexistent B: drive made cmd raise a modal dialog; `icmg` now sets `MSYS_NO_PATHCONV=1` in its own process environment so child shells pass flags verbatim and the popup is never *created* -- not merely dismissed after the fact, which always raced and flashed. (2) **Ritual-gate recorder fix** -- the post-change gate that nudges `store`+`wflog` after a code edit was misfiring every turn because its recorder never ran: a missing newline in the generated Bash hook (`fi` and `out=` fused into `fiout=`) syntax-errored the whole hook, and even when it ran it inspected only the first token of a command starting literally with `icmg `, so `RAW=1 icmg store` (env prefix) and `icmg store && icmg wflog` (chained) were never recorded. Both fixed with a pure, unit-tested command-line parser that strips env-var prefixes and scans every `&&`/`||`/`;`/`|` segment, plus a new `icmg ritual saw-line` action. 1726/1726 ctest (Windows + Linux).
## v2.3.0

**Four more languages with real symbol extraction, plus ground-truth observability.** (1) **Kotlin, Swift, Ruby, and Scala** now get first-class *symbol* extraction (classes/objects/traits/interfaces/enums/functions + their base types), not just import edges — via lean **regex** extractors in the proven csharp/sql style, so there is **zero grammar bloat** (the Kotlin tree-sitter grammar alone is 22-34 MB; Swift ships no committed parser.c at all). (2) **`icmg whereami`** prints one authoritative snapshot — the running binary + version, the config file actually in use, and the project/global/persona DB paths — so a stale binary or a wrong-path guess is caught in one command instead of a debugging detour. (3) **Config path fix:** `icmg config set/get` write to the platform global dir (`%APPDATA%/icmg` on Windows) but `unset`/`edit`/`zone`/`list` had hardcoded `~/.icmg`; they now agree, and **`icmg config path`** shows exactly where config lives. 1718/1718 ctest (Windows + Linux).
