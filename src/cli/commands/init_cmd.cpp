// `icmg init` — bootstrap a project for icmg-aware AI agents.
//
// Creates / updates:
//   .claude/settings.local.json  — installs Bash-rewrite + Read-shrink hooks
//   .claude/hooks/               — drops hook scripts (bundled in binary)
//   AGENTS.md                    — universal routing rules (appends marker block)
//   .icmg/data.db                — auto-init via existing migration
//
// After init: AI agents (Claude Code / Cursor / etc.) auto-route raw bash
// commands through `icmg run`, get token-filtered output, and follow AGENTS.md
// guidance to prefer icmg's recall/context/pack instead of raw Read/Grep.
//
// Idempotent: re-running updates hooks + agents block; preserves user-added
// keys in settings.local.json.

#include "../base_command.hpp"
#include "core/json_safe.hpp"
#include "../presence_hook.hpp"   // me-everywhere heartbeat hook template
#include "../tool_wiring.hpp"     // G6: --all-tools multi-host CLI wiring
#include "../mcp_wiring.hpp"      // 2026-10: MCP server auto-registration per host
#include "../gemini_hook_wiring.hpp" // 2026-10: Gemini CLI SessionStart hook parity
#include "../../core/atomic_file.hpp"   // #277: validate-first atomic writes
#include "../../core/registry.hpp"
#include "../../core/exec_utils.hpp"
#include "../../core/config.hpp"
#include "../../core/global_db.hpp"
#include "../../core/persona_db.hpp"
#include "../../core/profile_store.hpp"
#include "../../core/persona_template.hpp"
#include "../../core/user_identity.hpp"
#include "../../core/cron_store.hpp"
#include "../../core/schedule_helper.hpp"
#include "../../core/service_install.hpp"
#include "../sayless_migrate.hpp"
#include "../init_imports.hpp"     // #279: import chain, --no-import / --slim
#include "../hook_preserve.hpp"    // #281: refresh keeps user-edited hooks
#include <nlohmann/json.hpp>
#include "../../core/hook_sanitize.hpp"
#include "../../core/ide_settings.hpp"
#include <filesystem>
#include <fstream>
#include <sstream>
#include <iostream>
#include <string>
#include <vector>
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#endif
#include "../../core/win_api_utf8.hpp"  // createProcessUtf8 / moduleFileNameUtf8 (#285)

namespace fs = std::filesystem;
using nlohmann::json;

namespace icmg::cli {

// Bundled hook scripts (must stay in sync with examples/hooks/*.sh).
static const char* BASH_REWRITE_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. Edit at your own risk.
# PreToolUse:Bash — redirect noisy commands through `icmg run` for filtered output.
set -uo pipefail
INPUT=$(cat)
CMD=$(echo "$INPUT" | icmg hookio get tool_input.command 2>/dev/null)
[[ -z "$CMD" ]] && exit 0
# v1.20.3: bash =~ ERE (no external grep fork).
# v1.26.0 (B6): RAW=1 bypass now logs + nags when overused. Default is still
# non-blocking (exit 0), but each use is recorded to ~/.icmg/raw-usage.jsonl
# and if the past-hour count crosses RAW_NAG_THRESHOLD (default 5), the hook
# emits a PreToolUse additionalContext reminder of what `RAW=1` is legitimately
# for (manual-filtered pipes; tmp files ≤1 KB). Silent for first N uses so
# legitimate cases don't trigger noise.
if [[ "$CMD" =~ ^RAW=1[[:space:]] ]]; then
    # v1.29.0 #9: exempt legitimate inline uses from the nag threshold.
    # `RAW=1 node -e '...'` (tmp eval) and `RAW=1 <cmd> <<EOF ... EOF`
    # (heredoc small script) are valid; counting them poisons the
    # threshold against the user. Skip logging entirely for these.
    if [[ "$CMD" =~ ^RAW=1[[:space:]]+(node|python|python3|deno|bun|ruby|perl|sh|bash)[[:space:]]+-e[[:space:]] ]] \
       || [[ "$CMD" =~ '<<' ]]; then
        exit 0
    fi
    # v2.0.13 (#1): RAW=1 must NOT bypass pure read/search verbs. cat/grep/sed/
    # ... as the LEADING command ALWAYS have an icmg equivalent, so RAW here is
    # the reflex bypass being killed -- deny outright, no escape for these.
    RAW_INNER="${CMD#RAW=1}"
    RAW_INNER="${RAW_INNER#"${RAW_INNER%%[![:space:]]*}"}"
    RAW_LEAD="${RAW_INNER%%[[:space:]]*}"
    case "$RAW_LEAD" in
        cat|grep|rg|ag|fd|find|sed|awk|head|tail|ls|tree|wc|du)
            icmg hookio emit PreToolUse --deny "RAW=1 does NOT bypass read/search verb '$RAW_LEAD'. Use \`icmg context <file>\`, \`icmg run $RAW_INNER\`, or \`icmg graph symbol <Name>\`. RAW=1 is only for manual-filter pipes (\`cmd | head\`) + tmp evals (node -e / heredoc)."
            exit 2
            ;;
    esac
    USAGE_LOG="${USERPROFILE:-${HOME:-/tmp}}/.icmg/raw-usage.jsonl"
    mkdir -p "$(dirname "$USAGE_LOG")" 2>/dev/null
    TS=$(date +%s 2>/dev/null || echo 0)
    NOW_MINUS_1H=$((TS - 3600))
    # Append this use.
    printf '{"ts":%s,"cmd":"%s"}\n' "$TS" \
        "$(printf '%s' "${CMD:0:120}" | sed 's/\\/\\\\/g; s/"/\\"/g')" \
        >> "$USAGE_LOG" 2>/dev/null || true
    # Count past-1h uses (cheap: bash =~ over tail -200 entries).
    RAW_COUNT=0
    if [[ -f "$USAGE_LOG" ]]; then
        while IFS= read -r line; do
            [[ "$line" =~ \"ts\":([0-9]+) ]] || continue
            entry_ts="${BASH_REMATCH[1]}"
            (( entry_ts >= NOW_MINUS_1H )) && (( ++RAW_COUNT ))
        done < <(tail -n 200 "$USAGE_LOG")
    fi
    THRESHOLD="${ICMG_RAW_NAG_THRESHOLD:-5}"
    # v2.0.13 (#2): escalating -- past the HARD cap, deny RAW entirely (cooldown)
    # so even legit-but-spammed RAW is forced back to icmg until uses age out.
    HARD="${ICMG_RAW_HARD_THRESHOLD:-12}"
    if (( RAW_COUNT > HARD )); then
        icmg hookio emit PreToolUse --deny "RAW=1 used ${RAW_COUNT}x in past 1h (hard cap ${HARD}). Cool down -- use icmg (context/run/graph/recall). Cap resets as old uses age out of the 1h window."
        exit 2
    fi
    if (( RAW_COUNT > THRESHOLD )); then
        NAG="RAW=1 used ${RAW_COUNT}× in past 1h (threshold=${THRESHOLD}). "
        NAG+="Valid use ONLY for: (a) manual-filtered pipes (\`| head\`/\`| wc -l\`), "
        NAG+="(b) tmp files ≤1 KB you generated this turn. "
        NAG+="Else prefer: \`icmg run <cmd>\` (60-90% filter), \`icmg context <file>\` (80% trim), "
        NAG+="\`icmg ls <dir>\`, \`icmg graph symbol <Name>\`, \`icmg recall <q>\`."
        printf '{"hookSpecificOutput":{"hookEventName":"PreToolUse","additionalContext":"%s"}}' \
            "$NAG" 2>/dev/null
    fi
    exit 0
fi
[[ "$CMD" =~ (^|[[:space:]\|\&\;])icmg[[:space:]]+ ]] && exit 0

# v1.20.6 (F7): transparent prefix scan — peek through wrapper shells so the
# pattern check sees the *real* inner command. Without this `bash -c "grep ..."`
# or `xargs cargo test` bypassed the rewrite filter. Strips known wrappers:
#   bash -c "..."   sh -c "..."   xargs <cmd>   npx <cmd>   pnpm exec <cmd>
#   yarn exec <cmd>   dotenv -- <cmd>   env [VAR=val ...] <cmd>
INNER_CMD="$CMD"
# Iterate up to 3 layers (handles nested wrappers like xargs bash -c "..."):
for _ in 1 2 3; do
    case "$INNER_CMD" in
        bash\ -c\ \"*) INNER_CMD="${INNER_CMD#bash -c \"}"; INNER_CMD="${INNER_CMD%\"}" ;;
        bash\ -c\ \'*) INNER_CMD="${INNER_CMD#bash -c \'}"; INNER_CMD="${INNER_CMD%\'}" ;;
        sh\ -c\ \"*)   INNER_CMD="${INNER_CMD#sh -c \"}";   INNER_CMD="${INNER_CMD%\"}" ;;
        sh\ -c\ \'*)   INNER_CMD="${INNER_CMD#sh -c \'}";   INNER_CMD="${INNER_CMD%\'}" ;;
        xargs\ *)      INNER_CMD="${INNER_CMD#xargs }" ;;
        npx\ *)        INNER_CMD="${INNER_CMD#npx }" ;;
        pnpm\ exec\ *) INNER_CMD="${INNER_CMD#pnpm exec }" ;;
        yarn\ exec\ *) INNER_CMD="${INNER_CMD#yarn exec }" ;;
        dotenv\ --\ *) INNER_CMD="${INNER_CMD#dotenv -- }" ;;
        *) break ;;
    esac
done
# Use INNER_CMD for pattern matching below; original $CMD kept for messages.
CMD_MATCH="$INNER_CMD"

# Phase 58: log strict denial as JSONL (~/.icmg/strict-denials.jsonl).
log_denial() {
    local hook="$1" target="$2" reason="$3"
    local home_dir="${USERPROFILE:-${HOME:-/tmp}}"
    mkdir -p "$home_dir/.icmg" 2>/dev/null || return 0
    printf '{"ts":%s,"hook":"%s","target":%s,"reason":%s}\n' \
        "$(date +%s)" "$hook" \
        "$(printf '%s' "$target" | icmg hookio escape)" \
        "$(printf '%s' "$reason" | icmg hookio escape)" \
        >> "$home_dir/.icmg/strict-denials.jsonl" 2>/dev/null || true
}

# Strict mode: cat/head/tail/less/more on a file >20KB → hard-deny, force icmg context.
if [[ "${ICMG_STRICT_BASH:-0}" = "1" ]]; then
    FILE_CMD=$(echo "$CMD" | grep -oE '^[[:space:]]*(cat|head|tail|less|more)[[:space:]]+[^ |&;<>]+' | awk '{print $2}')
    if [[ -n "$FILE_CMD" && -f "$FILE_CMD" ]]; then
        SIZE=$(stat -c%s "$FILE_CMD" 2>/dev/null || stat -f%z "$FILE_CMD" 2>/dev/null || echo 0)
        if [[ "$SIZE" -gt 20000 ]]; then
            log_denial "bash-strict" "$FILE_CMD" "cat/head/tail on file ${SIZE}B"
            icmg hookio emit PreToolUse --deny "File $FILE_CMD is $SIZE bytes. STRICT mode: use \`icmg context $FILE_CMD\` instead of cat/head/tail. Bypass: ICMG_STRICT_BASH=0."
            exit 2
        fi
    fi
fi

PATTERN='^[[:space:]]*(grep|rg|ag|fd|find|ls|cat|head|tail|wc|awk|sed|tree|du|node|deno|bun|ts-node|tsx|python|python3|py|ruby|php|java|perl|lua|cargo build|cargo test|cargo check|npm test|npm run build|yarn build|jest|vitest|pytest|dotnet build|dotnet test|dotnet run|go build|go test|go run|tsc|eslint|ruff|black|prettier|cmake|make|ninja|msbuild|gradle build|mvn|sqlcmd|osql|mysql|mariadb|psql|git log|git diff|git show|git status|Get-Content|Get-ChildItem|Select-String|Get-Item|Where-Object|ForEach-Object|Get-Process|Measure-Object|Out-String|Format-Table|Invoke-WebRequest|iwr|curl|wget)([[:space:]]|$)'
if [[ "$CMD_MATCH" =~ $PATTERN ]]; then
    # v1.29.0 #5: exempt small-scope native grep/rg. Heuristic:
    # `grep PATTERN file` with NO -r/-R/--recursive flag AND no '*' glob
    # is a single-file lookup; native Grep is fine. Saves token-bridge
    # overhead for trivial verifications (e.g. post-edit assert).
    if [[ "$CMD_MATCH" =~ ^[[:space:]]*(grep|rg)[[:space:]] ]]; then
        if [[ ! "$CMD_MATCH" =~ [[:space:]](-[rR]|--recursive)([[:space:]]|$) ]] \
           && [[ ! "$CMD_MATCH" =~ \* ]]; then
            exit 0
        fi
    fi
    # v2.11.2: delegate the redirect DECISION to the C++ pure classifier
    # (single source of truth, unit-tested in test_bash_redirect.cpp). It is
    # pipe-aware: a pipe ending in a self-filter (grep/head/tail/wc) is EXEMPT
    # (the model already reduced output), a non-filter pipe gets a QUOTED
    # `icmg run "<pipe>"` redirect (unquoted leaks the tail stage to native),
    # and single commands get per-tool advice (sed->fuzzy-edit, python->calc,
    # tail/head->context). ADVICE=output, rc=2 means deny, rc=0 means exempt.
    ADVICE=$(printf '%s' "$CMD_MATCH" | icmg hook bash-advice 2>/dev/null)
    ADVICE_RC=$?
    if [[ $ADVICE_RC -eq 0 ]]; then
        # Exempt (e.g. `ls | grep foo` -- already self-filtered). Allow native.
        exit 0
    fi
    log_denial "bash-rewrite" "$CMD" "noisy command — use icmg run"
    icmg hookio emit PreToolUse --deny "${ADVICE:-Use \`icmg run $CMD\` for token-filtered output (60-90% smaller). Bypass with RAW=1 prefix.}"
    exit 2
fi
exit 0
)BASH";

static const char* SHRINK_READ_SH = R"BASH(#!/usr/bin/env bash
# Phase 79: delegated to in-process `icmg hook pretooluse-read`.
# Replaces the previous shell chain (jq + stat + icmg summarize + icmg context)
# with a single forked process. Saves ~100-300ms per Read on cold-start overhead.
set -uo pipefail
[[ "${ICMG_NO_READ_HOOK:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
exec icmg hook pretooluse-read
)BASH";

// Phase 51 T2: SessionStart hook injects sayless directive when flag present.
static const char* SAYLESS_PROMPT_SH = R"BASH(#!/usr/bin/env bash
set -uo pipefail
# Split sayless: RESPONSE (sayless.flag) + THINKING (sayless-think.flag) are
# INDEPENDENT toggles. Each precedence: project OFF > project ON > global ON.
resolve() { # $1 = flag basename -> echo "on" when effective ON
  local b="$1"
  [[ -f ".icmg/${b}.off" ]] && return 0
  if [[ -f ".icmg/${b}.flag" ]]; then echo on; return 0; fi
  [[ -f "${HOME:-$USERPROFILE}/.icmg/${b}.flag" ]] && echo on
}
resp=$(resolve sayless)
think=$(resolve sayless-think)
[[ -z "$resp" && -z "$think" ]] && exit 0
date -u "+%Y-%m-%dT%H:%M:%SZ" > "${HOME:-$USERPROFILE}/.icmg/sayless-last-trigger.txt" 2>/dev/null || true

msg=""
if [[ -n "$resp" ]]; then
    msg=$(printf '%s\n' "SAYLESS RESPONSE MODE - ultra." \
        "Respond terse. All technical substance stay. Only fluff die." \
        "Drop articles, filler, pleasantries, hedging. Fragments OK." \
        "Short synonyms. Technical terms exact. Code blocks unchanged." \
        "Pattern: [thing] [action] [reason]. [next step]." \
        "Code/commits/security/PRs: write normal." \
        "Off when user says 'stop sayless' or 'normal mode'.")
fi
if [[ -n "$think" ]]; then
    tlevel=$(head -n1 ".icmg/sayless-think.flag" 2>/dev/null)
    [[ -z "$tlevel" ]] && tlevel=$(head -n1 "${HOME:-$USERPROFILE}/.icmg/sayless-think.flag" 2>/dev/null)
    [[ -z "$tlevel" ]] && tlevel=ultra
    tmsg=$(printf '%s\n' "SAYLESS THINKING MODE - BRUTAL [level: ${tlevel}] (compress internal reasoning, do NOT think less):" \
        "- Think as deeply as the problem needs. This caps WORDING, not reasoning depth." \
        "- Symbols + abbrev only. No prose, no full sentences, no narration." \
        "- Symbols: -> leads-to, = is, != not, & and, | or, w/ with, b/c because." \
        "- Abbrev: fn var ret err cfg dep impl req ctx repo db idx ptr." \
        "- Decision: 'X -> Y. pick Z.'  Problem: 'A bad b/c B. use C.'" \
        "- No 'Let me / Now I / Looking at'. No restating the question." \
        "- Hard problem -> reason fully, just terse. Easy -> short is fine. Never skip needed analysis." \
        "- Like a human: think internally, need not verbalize every thought in prose.")
    if [[ "$tlevel" == "hyper" ]]; then
        tmsg="${tmsg}"$'\n'"- HYPER: stack symbols, 1-3 words per line, drop recoverable subject/verb."
    elif [[ "$tlevel" == "lite" ]]; then
        tmsg="${tmsg}"$'\n'"- LITE: abbreviations + fragments OK, light prose allowed; symbols optional."
    fi
    if [[ -n "$msg" ]]; then msg="${msg}"$'\n\n'"${tmsg}"; else msg="$tmsg"; fi
fi

if command -v icmg >/dev/null 2>&1; then
    tok=$(icmg context-budget --json --top 0 2>/dev/null | icmg hookio get total_tokens 2>/dev/null)
    if [[ -n "$tok" && "$tok" -gt 50000 ]]; then
        k=$((tok / 1000))
        msg="SESSION TOKENS: ${k}K. Compress. icmg context+--lines not full Read. Skip thinking when obvious."$'\n\n'"${msg}"
    fi
    if [[ -n "$think" ]]; then
        pressure=$(icmg compliance inject 2>/dev/null)
        [[ -n "$pressure" ]] && msg="${pressure}"$'\n\n'"${msg}"
    fi
fi
printf '%s' "$msg" | icmg hookio emit SessionStart --ctx-stdin
)BASH";

// Phase 45 T3: PostToolUse:Bash hook routes huge stdout through `icmg shrink`.
static const char* CAP_OUTPUT_SH = R"BASH(#!/usr/bin/env bash
set -uo pipefail
INPUT=$(cat)
# Ritual gate: record any icmg sync command (store/wflog/graph/zone/verify) so
# the Stop-hook ritual gate can clear once the model completes the post-change sync.
cmd=$(printf '%s' "$INPUT" | icmg hookio get tool_input.command 2>/dev/null)
# Record EVERY icmg sync sub-command in the (possibly chained / env-prefixed)
# command line so the Stop-hook ritual gate clears (known-issue #33370).
_sid=$(printf '%s' "$INPUT" | icmg hookio get session_id 2>/dev/null)
icmg ritual saw-line "$cmd" ${_sid:+--session "$_sid"} >/dev/null 2>&1 || true
# discipline + recall-gate operate on the first real sub: strip VAR= prefixes
# and leading `cd <dir> &&` / `cd <dir>;` (agents often chdir first).
_c="$cmd"
_cdre='^cd[[:space:]][^&;]*(&&|;)[[:space:]]*'
while :; do
    if [[ "$_c" =~ ^[A-Za-z_][A-Za-z0-9_]*=[^[:space:]]*[[:space:]] ]]; then _c="${_c#* }"
    elif [[ "$_c" =~ $_cdre ]]; then _c="${_c:${#BASH_REMATCH[0]}}"
    else break; fi
done
if [[ "$_c" == icmg\ * ]]; then
    read -r _ _rsub _rarg _ <<< "$_c"
    icmg discipline log "$_rsub" >/dev/null 2>&1 || true
    case "$_rsub" in recall|pack|context|cross-recall|wake-up) icmg recall-gate mark >/dev/null 2>&1 || true ;; esac
fi
out=$(printf '%s' "$INPUT" | icmg hookio get tool_response.stdout 2>/dev/null)
[[ -z "$out" ]] && out=$(printf '%s' "$INPUT" | icmg hookio get tool_response.output 2>/dev/null)
sz=${#out}
CAP=${ICMG_CAP_BYTES:-8000}
[[ "$sz" -le "$CAP" ]] && exit 0
if command -v icmg >/dev/null 2>&1; then
    shrunk=$(printf '%s' "$out" | icmg shrink --threshold 0 2>/dev/null)
    if [[ -n "$shrunk" ]]; then
        printf '%s' "$shrunk" | icmg hookio emit PostToolUse --ctx-stdin
        exit 0
    fi
fi
hash=$(echo -n "$out" | sha1sum | cut -c1-8)
spill="/tmp/icmg-spill-$hash.txt"
printf '%s' "$out" > "$spill"
head_part=$(printf '%s' "$out" | head -c 4096)
tail_part=$(printf '%s' "$out" | tail -c 2048)
msg=$(printf '%s\n... [truncated, %d bytes total, full at %s] ...\n%s' "$head_part" "$sz" "$spill" "$tail_part")
printf '%s' "$msg" | icmg hookio emit PostToolUse --ctx-stdin
)BASH";

// Phase 71: UserPromptSubmit hook — auto-recall memory + suggest compress
// when prompt contains large pasted text. Forces 4 core features (memory/
// compress/store/graph) into Claude's awareness on every turn instead of
// passive existence in DB.
static const char* PROMPT_RECALL_SH = R"BASH(#!/usr/bin/env bash
# Phase 81 + v1.21.2 (X2): try daemon IPC first (~5ms); fall back to direct
# spawn (~360ms). Daemon must be running: `icmg daemon start`.
# v1.21.2: zero-LLM keyword-pattern extract from prompt. If prompt matches
# decision/fix/error/preference patterns, silent-store to memory_nodes via
# ICMG_DEDUP_SILENT=1 so future recalls surface the captured detail.
set -uo pipefail
[[ "${ICMG_NO_PROMPT_HOOK:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0

# v1.30.0: ensure icmg-service is running before processing prompt. Detect
# via pidfile + kill -0 / tasklist. If absent or dead, spawn detached VBS
# launcher (Win) or background fork (POSIX). Non-blocking; fire-and-forget
# so prompt processing continues in parallel with service warm-up.
# Opt-out: ICMG_NO_SERVICE_AUTOSTART=1
if [[ "${ICMG_NO_SERVICE_AUTOSTART:-0}" != "1" ]]; then
    PIDDIR="${USERPROFILE:-${HOME:-/tmp}}"
    # icmgGlobalDir on Win = $APPDATA/icmg; on POSIX = $HOME/.icmg
    if [[ -n "${APPDATA:-}" ]] && [[ -d "$APPDATA/icmg" ]]; then
        SVC_PID="$APPDATA/icmg/service.pid"
        SVC_VBS="$APPDATA/icmg/service-launcher.vbs"
    else
        SVC_PID="$PIDDIR/.icmg/service.pid"
        SVC_VBS=""
    fi
    alive=0
    if [[ -f "$SVC_PID" ]]; then
        pid=$(head -c 12 "$SVC_PID" 2>/dev/null | tr -d '[:space:]')
        if [[ -n "$pid" ]] && [[ "$pid" =~ ^[0-9]+$ ]]; then
            if [[ -n "${WINDIR:-}" ]]; then
                tasklist //FI "PID eq $pid" 2>/dev/null | grep -q "icmg" && alive=1
            else
                kill -0 "$pid" 2>/dev/null && alive=1
            fi
        fi
    fi
    if [[ "$alive" = "0" ]]; then
        # Spawn detached; budget <50ms.
        if [[ -n "${WINDIR:-}" ]] && [[ -n "$SVC_VBS" ]] && [[ -f "$SVC_VBS" ]]; then
            wscript //B //Nologo "$SVC_VBS" >/dev/null 2>&1 &
        else
            (icmg service run >/dev/null 2>&1 &) 2>/dev/null
        fi
        # Don't wait; service will be ready by next turn.
    fi
fi

# Read hook input JSON from stdin.
INPUT=$(cat)
PROMPT=$(printf '%s' "$INPUT" | icmg hookio get prompt 2>/dev/null)

# v1.21.2 (X2): pattern-extract decision/fix/preference snippets BEFORE
# the recall+inject step. Zero-LLM, regex-only. Matches lines starting
# with strong decision verbs or containing diagnostic markers.
if [[ -n "${PROMPT:-}" ]] && [[ "${ICMG_NO_EXTRACT:-0}" != "1" ]]; then
    # Only consider prompts >40 chars (avoid trivial inputs).
    if [[ ${#PROMPT} -ge 40 ]]; then
        # Patterns: "decision: ...", "fix: ...", "prefer: ...", "TODO: ...",
        # "known issue: ...", "use X not Y", "always X", "never X"
        if [[ "$PROMPT" =~ (decision|fix|prefer|TODO|known.issue|always.use|never.use)[[:space:]]*:?[[:space:]]+ ]]; then
            # Silent dedup-or-store. Failure swallowed (best-effort).
            ICMG_DEDUP_SILENT=1 icmg store \
                --topic "auto:prompt-$(date +%s 2>/dev/null || echo 0)" \
                --content "$PROMPT" \
                --importance low \
                >/dev/null 2>&1 || true
        fi
    fi
fi

# Try daemon IPC first (~5ms); fall back to direct spawn (~360ms).
if [[ -n "${PROMPT:-}" ]]; then
    RESULT=$(icmg daemon client hook.userprompt --param "prompt=$PROMPT" 2>/dev/null)
    if [[ -n "$RESULT" ]]; then
        printf '%s' "$RESULT"
        exit 0
    fi
fi

# v1.30.0: auto-think suppression for trivial prompts (saves ~1500 tok
# per call). Match short questions / explainers; inject no_think directive
# via additionalContext. Opt-out: ICMG_NO_AUTO_THINK=1
if [[ "${ICMG_NO_AUTO_THINK:-0}" != "1" ]] && [[ -n "${PROMPT:-}" ]]; then
    # Single source of truth: classifyIntent via `icmg think-gate` (unit-tested
    # SIMPLE/COMPLEX keywords), not a duplicate bash regex. Emits the
    # skip-thinking hint JSON iff the prompt classifies as simple.
    if command -v icmg >/dev/null 2>&1; then
        _H=$(icmg think-gate --hint "$PROMPT" 2>/dev/null)
        [[ -n "$_H" ]] && printf '%s' "$_H"
    fi
fi

# Pre-task recall gate: arm per-turn marker (complex classification + reset recalled).
[[ "${ICMG_NO_RECALL_GATE:-0}" = "1" ]] || icmg recall-gate arm --task "$PROMPT" >/dev/null 2>&1 || true

# v1.30.0: sayless-auto for long-prose prompts (>800 chars typical
# explainer/spec). Inject sayless ultra hint so reply is compressed.
# Opt-out: ICMG_NO_SAYLESS_AUTO=1
if [[ "${ICMG_NO_SAYLESS_AUTO:-0}" != "1" ]] && [[ -n "${PROMPT:-}" ]]; then
    if [[ ${#PROMPT} -gt 500 ]]; then  # v1.37.0: 800 -> 500 chars per user goal "save tokens"
        printf '{"hookSpecificOutput":{"hookEventName":"UserPromptSubmit","additionalContext":"[icmg] long prompt -> sayless ultra mode for response (set ICMG_NO_SAYLESS_AUTO=1 to disable)"}}' 2>/dev/null
    fi
fi


# v1.39.0 A9b: ctx-fill auto-trigger. Estimate session token usage via
# UserPromptSubmit count + prompt size. At threshold (~75% of 200k Sonnet
# default ctx), fire detached `icmg compact-bg` worker. Zero blocking.
# Opt-out: ICMG_NO_AUTO_COMPACT=1.
if [[ -z "$ICMG_NO_AUTO_COMPACT" ]]; then
    STATE_DIR="$HOME/.icmg/ctx-state"
    mkdir -p "$STATE_DIR" 2>/dev/null
    SESSION_ID="${ICMG_SESSION_ID:-default}"
    COUNTER="$STATE_DIR/$SESSION_ID.tok"
    TOT_TOK=$(cat "$COUNTER" 2>/dev/null || echo 0)
    PROMPT_TOK=$(( ${#PROMPT} / 4 ))
    TOT_TOK=$(( TOT_TOK + PROMPT_TOK ))
    echo "$TOT_TOK" > "$COUNTER"
    if [[ $TOT_TOK -gt 150000 ]]; then
        ( icmg compact-bg --threshold 75 --query "session decision plan" 2>/dev/null && echo 0 > "$COUNTER" ) &
        disown 2>/dev/null || true
    fi
fi

# Fallback: direct spawn (~360ms).
printf '%s' "$INPUT" | exec icmg hook userprompt
)BASH";

// v1.43.0 Phase 1: UserPromptSubmit persona inject.
static const char* PERSONA_INJECT_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by icmg init. Emits per-user persona prefix as additionalContext.
# Opt-out: ICMG_NO_PERSONA=1.
[[ -n "$ICMG_NO_PERSONA" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
icmg persona context --json 2>/dev/null || exit 0
)BASH";

// v1.55.0 G1: icmg advisor — proactive next-step hint hook.
// UserPromptSubmit emits short `[advisor] consider: <next-step>` based on
// 4 cheap bounded heuristics (uncommitted > 4, release-branch ahead > 3,
// recall hit on prompt, recent build log errors). No LLM call (~10ms).
// Opt-out: ICMG_NO_ADVISOR=1.
// v1.69.0: always-on icmg-first rule injector. Guarantees the icmg-first
// routing rule sits in the agent context EVERY prompt without any manual
// memory seeding -- works for any new project or new user that ran `icmg
// init`. Dedups per session: full rule first turn, one-line reminder after
// (keeps the rule active while staying token-cheap, like persona F11).
// Opt-out: ICMG_NO_ICMG_FIRST=1.
static const char* ICMG_FIRST_SH = R"BASH(#!/usr/bin/env bash
# v1.69.0 icmg-first always-on rule injector (auto-installed by icmg init).
set -uo pipefail
[[ -n "${ICMG_NO_ICMG_FIRST:-}" ]] && exit 0
INPUT=$(cat 2>/dev/null || echo "{}")
SID=$(echo "$INPUT" | jq -r '.session_id // "default"' 2>/dev/null || echo default)
BASE="${HOME:-$USERPROFILE}/.icmg/icmg-first-injected"
mkdir -p "$BASE" 2>/dev/null || true
MARK="$BASE/$SID"
FULL="[icmg-first] ABSOLUTE RULE: before ANY native Read/Grep/Glob/Bash/WebFetch, use the icmg equivalent FIRST -- icmg context <file>, icmg graph symbol <Name>, icmg recall <q>, icmg run <cmd>, icmg fetch <url>, icmg pack <task>. Native tools ONLY when icmg has no equivalent or explicitly errors. Enforced at hook level."
SHORT="[icmg-first] route Read/Grep/Glob/Bash/WebFetch through icmg first (context/graph/recall/run/fetch); native only if icmg cannot."
if [[ -f "$MARK" ]]; then MSG="$SHORT"; else MSG="$FULL"; touch "$MARK" 2>/dev/null || true; fi
jq -cn --arg c "$MSG" '{hookSpecificOutput:{hookEventName:"UserPromptSubmit",additionalContext:$c}}' 2>/dev/null || exit 0
)BASH";

static const char* ADVISOR_SH = R"BASH(#!/usr/bin/env bash
# v1.55 G1: icmg advisor — proactive next-step hint hook.
set -uo pipefail
[[ -n "${ICMG_NO_ADVISOR:-}" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0

INPUT=$(cat 2>/dev/null || echo "{}")
PROMPT=$(echo "$INPUT" | jq -r '.prompt // .user_prompt // ""' 2>/dev/null)

HINT=""

# H1: uncommitted files
if [[ -d .git ]]; then
    UNCOMMITTED=$(git status --porcelain 2>/dev/null | wc -l | tr -d ' ')
    if [[ "${UNCOMMITTED:-0}" -gt 4 ]]; then
        HINT="consider: commit incremental progress ($UNCOMMITTED files uncommitted)"
    fi
fi

# H2: release-branch ship readiness
if [[ -z "$HINT" && -d .git ]]; then
    BRANCH=$(git rev-parse --abbrev-ref HEAD 2>/dev/null)
    if [[ "$BRANCH" =~ ^release/v ]]; then
        AHEAD=$(git rev-list --count main..HEAD 2>/dev/null || echo 0)
        if [[ "${AHEAD:-0}" -gt 3 ]]; then
            HINT="consider: ship $BRANCH ($AHEAD commits ahead main — version bump + tag + docs PR)"
        fi
    fi
fi

# H3: memory hit for prompt
if [[ -z "$HINT" && -n "$PROMPT" && "${#PROMPT}" -gt 12 ]]; then
    PROBE=$(echo "$PROMPT" | head -c 80 | tr -d '\n"')
    if [[ -n "$PROBE" ]]; then
        TOPIC=$(icmg recall "$PROBE" --top 1 --topic-only 2>/dev/null | head -1)
        if [[ -n "$TOPIC" && "$TOPIC" != "(no results)" ]]; then
            HINT="memory hit: $TOPIC — \`icmg recall '$TOPIC'\`"
        fi
    fi
fi

# H4: last build failed
if [[ -z "$HINT" ]]; then
    LATEST_LOG=$(ls -t "$HOME/.icmg/build-logs"/latest-*.log 2>/dev/null | head -1)
    if [[ -n "$LATEST_LOG" && -f "$LATEST_LOG" ]]; then
        AGE_SEC=$(( $(date +%s) - $(stat -c %Y "$LATEST_LOG" 2>/dev/null || stat -f %m "$LATEST_LOG" 2>/dev/null || echo 0) ))
        if [[ "$AGE_SEC" -lt 1800 ]]; then
            if grep -qiE "error|fail|FAILED|LNK[0-9]+|fatal" "$LATEST_LOG" 2>/dev/null; then
                HINT="last build had errors — \`icmg-build-log error\` (log age ${AGE_SEC}s)"
            fi
        fi
    fi
fi

if [[ -n "$HINT" ]]; then
    SAFE=$(printf '%s' "[advisor] $HINT" | python -c 'import sys,json;sys.stdout.write(json.dumps(sys.stdin.read())[1:-1])')
    cat <<MSG
{"hookSpecificOutput":{"hookEventName":"UserPromptSubmit","additionalContext":"$SAFE\n"}}
MSG
fi
exit 0
)BASH";

// v1.47.0: prefix-based local LLM route. When user prompt starts with `!`
// or `/local `, strip prefix → call `icmg llm respond --hook <msg>` → emit
// block JSON. Claude API skipped, local LLM reply shown as assistant turn.
// Opt-out: ICMG_NO_LOCAL_ROUTE=1. Falls through cleanly (exit 0) on any
// non-match or LLM failure so other hooks still fire.
static const char* LOCAL_ROUTE_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by icmg init. Prefix-route trivial prompts to local LLM.
[[ -n "$ICMG_NO_LOCAL_ROUTE" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
INPUT=$(cat)
PROMPT=$(printf '%s' "$INPUT" | icmg hookio get prompt 2>/dev/null)
[[ -z "$PROMPT" ]] && exit 0
case "$PROMPT" in
  '!'*)        MSG="${PROMPT#!}"; MSG="${MSG# }" ;;
  '/local '*)  MSG="${PROMPT#/local }" ;;
  *)           exit 0 ;;
esac
[[ -z "$MSG" ]] && exit 0
icmg llm respond --hook "$MSG" 2>/dev/null || exit 0
)BASH";

// Stop hook — reminds to log workflow decisions when session had git activity.
static const char* WFLOG_STOP_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. Fires on session Stop.
# Reminds to save workflow decisions when session had code changes.
command -v icmg >/dev/null 2>&1 || exit 0
HAS_CHANGES=false
if command -v git >/dev/null 2>&1; then
    { git diff --quiet HEAD 2>/dev/null && git diff --cached --quiet 2>/dev/null; } || HAS_CHANGES=true
    if [[ "$HAS_CHANGES" = "false" ]]; then
        [[ "$(git log --since='4 hours ago' --oneline 2>/dev/null | wc -l)" -gt 0 ]] && HAS_CHANGES=true
    fi
fi
[[ "$HAS_CHANGES" = "false" ]] && exit 0
LAST=$(icmg wflog recent --limit 1 2>/dev/null | head -1)
[[ -n "$LAST" ]] && exit 0
icmg hookio emit Stop --ctx "WFLOG: session had changes — log decisions: icmg wflog save --goal \"...\" --decisions \"...\". PERSONA: if this session held a meaningful moment (decision, personal talk, milestone, conflict/resolution), refresh your feeling -- icmg profile add --zone _feeling --key feeling-latest --content \"...\" and append --key feeling-log-<date>. Skip if it was routine technical work." 2>/dev/null || true
)BASH";

// v0.42.0: PreToolUse rule enforcement — call rule-daemon via `icmg rule-eval`.
// Blocks Read/Glob/Grep on files >500 lines; warns at >200 lines.
static const char* RULE_ENFORCE_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. PreToolUse:Read|Glob|Grep enforcement.
[[ "${ICMG_NO_RULE_ENFORCE:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
INPUT=$(cat)
TOOL=$(echo "$INPUT" | icmg hookio get tool_name 2>/dev/null)
FILE=$(echo "$INPUT" | icmg hookio get tool_input.file_path // .tool_input.pattern 2>/dev/null)
[[ -z "$TOOL" ]] && exit 0
icmg rule-eval --tool "$TOOL" --file "$FILE" 2>/dev/null
EXIT=$?
[[ $EXIT -eq 2 ]] && exit 2  # BLOCK → hook deny
exit 0
)BASH";

// v1.25.0 (W1+W3): compressed-write hook script.
// Dual-purpose:
//   (a) When tool_input.content has @@ICMG-* magic header -> delegate to
//       `icmg hook pretooluse-write` which decompresses + emits updatedInput.
//   (b) Otherwise emit additionalContext describing the protocol so AI
//       knows to use it on NEXT Write call (cheap rule reminder).
// Both branches gated on ~/.icmg/write-mode.flag existence. Default off →
// hook is zero-cost (single existence check + exit).
static const char* COMPRESSED_WRITE_RULE_SH = R"BASH(#!/usr/bin/env bash
set -uo pipefail
FLAG="${USERPROFILE:-${HOME:-/tmp}}/.icmg/write-mode.flag"
[[ -f "$FLAG" ]] || exit 0
MODE=$(head -n1 "$FLAG" 2>/dev/null || echo auto)
[[ "$MODE" = "off" ]] && exit 0

INPUT=$(cat)
# Branch (a): magic header present -> delegate to icmg hook for expansion.
if printf '%s' "$INPUT" | grep -q '"content":"@@ICMG-' 2>/dev/null; then
    printf '%s' "$INPUT" | icmg hook pretooluse-write 2>/dev/null || true
    exit 0
fi
# Branch (b): rule reminder for future turns.
MSG="COMPRESSED-WRITE MODE ACTIVE (mode=${MODE}). When emitting a Write tool call:
- EXISTING file edit: @@ICMG-DIFF base=<10-char-FNV-hex of file>@@<unified diff>
- NEW file: @@ICMG-RAW@@<content>  OR  @@ICMG-GLOSS@@<map-line>\n<body using <%c1%> tokens>
- icmg expands before disk write. Pass-through on parse failure (no corruption)."
printf '{"hookSpecificOutput":{"hookEventName":"PreToolUse","additionalContext":%s}}' \
    "$(printf '%s' "$MSG" | icmg hookio escape 2>/dev/null || printf '"%s"' "$MSG")"
)BASH";

// v1.19.2: git-leash — mechanical enforcement of icmg safety rules
// (git destructive ops, rm -rf, curl|sh, force-kill, settings.local.json
// writes, leash-self-overwrite). PreToolUse:Bash|PowerShell + Write.
// Opt-out: ICMG_LEASH_OFF=1.
static const char* GIT_LEASH_SH = R"BASH(#!/usr/bin/env bash
# icmg-git-leash.sh — mechanical enforcement of icmg safety rules.
# Auto-installed by `icmg init`. Do not remove.
set -uo pipefail
export PATH="$PATH:/c/msys64/mingw64/bin:/c/Program Files/Git/usr/bin:/c/Windows/System32:/usr/local/bin:/usr/bin"
[[ "${ICMG_LEASH_OFF:-0}" = "1" ]] && exit 0
INPUT=$(cat)
TOOL=$(echo "$INPUT" | icmg hookio get tool_name 2>/dev/null)
CMD=$(echo "$INPUT" | icmg hookio get tool_input.command 2>/dev/null)
FILEPATH=$(echo "$INPUT" | icmg hookio get tool_input.file_path 2>/dev/null)
log_block() {
    local rule="$1" msg="$2"
    local h="${USERPROFILE:-${HOME:-/tmp}}"
    mkdir -p "$h/.icmg" 2>/dev/null || true
    printf '{"ts":%s,"rule":"%s","cmd":"%s"}\n' "$(date +%s 2>/dev/null||echo 0)" "$rule" "$(echo "$msg"|head -c 120)" >> "$h/.icmg/leash-blocks.jsonl" 2>/dev/null || true
}
block() {
    local rule="$1" msg="$2"
    log_block "$rule" "$msg"
    icmg rule-viol record "$rule" "$msg" 2>/dev/null &
    wait 2>/dev/null && true
    icmg hookio emit PreToolUse --deny "LEASH [$rule]: $msg  (bypass: ICMG_LEASH_OFF=1 in the agent's environment, not inline in the command — logged)"
    exit 2
}
NCMD=$(echo "$CMD" | tr -s '\t\n' '  ')
# Lowercased copy for case-insensitive checks (PowerShell). Avoids forking grep -qi.
NCMD_LC="${NCMD,,}"
# v1.20.3: bash =~ ERE (no external grep). `\s` → [[:space:]], `\b` → \> (POSIX
# word boundary on most ERE engines; bash =~ accepts it on Linux/MSYS).
if [[ "$TOOL" == "Bash" || "$TOOL" == "PowerShell" ]]; then
    # v1.23.0: leash escape — `release/v*` and `docs/v*` branches are
    # pre-approved (release pipeline runs them every patch ship). Also
    # `--` for path-mode checkout (file restore, not branch switch).
    if [[ "$NCMD" =~ git[[:space:]]+(checkout|switch)([[:space:]]|$) ]]; then
        [[ "$NCMD" =~ git[[:space:]]+(checkout|switch)[[:space:]]+-b?[[:space:]]+(release|docs)/v[0-9] ]] \
            || [[ "$NCMD" =~ git[[:space:]]+checkout[[:space:]]+-- ]] \
            || block "ID=12" "git checkout/switch requires explicit user instruction. (release/v* + docs/v* + path checkout pre-approved.)"
    fi
    if [[ "$NCMD" =~ git[[:space:]]+push[[:space:]]+origin ]]; then
        [[ "$NCMD" =~ git[[:space:]]+push[[:space:]]+origin[[:space:]]+docs/ ]] || block "ID=13" "git push origin blocked for non-docs branches. Use private remote."
    fi
    [[ "$NCMD" =~ git[[:space:]]+push.*(--force|-f([[:space:]]|$)|--force-with-lease) ]] && block "ID=14" "git push --force blocked. Confirm with user."
    [[ "$NCMD" =~ git[[:space:]]+reset[[:space:]]+--hard ]]                && block "ID=15" "git reset --hard blocked. Destroys uncommitted work."
    [[ "$NCMD" =~ git[[:space:]]+clean[[:space:]]+-[a-zA-Z]*f ]]           && block "ID=16" "git clean -f blocked. Deletes untracked files."
    [[ "$NCMD" =~ git[[:space:]]+branch[[:space:]]+-D([[:space:]]|$) ]]    && block "ID=17" "git branch -D blocked. Confirm with user."
    # #311: ID=18 honors a per-repo allowlist the USER writes:
    # <repo>/.icmg/leash-allow, one `push-main:<remote>` per line. The repo is
    # taken from a leading `cd <dir> &&` (else cwd). `[src:]main` refspecs count.
    if [[ "$NCMD" =~ git[[:space:]]+push[[:space:]]+([^[:space:]-][^[:space:]]*)[[:space:]]+([^[:space:]]*:)?(main|master)([[:space:]]|$) ]]; then
        _remote="${BASH_REMATCH[1]}"
        _dir="."
        if [[ "$NCMD" =~ ^[[:space:]]*cd[[:space:]]+\"([^\"]+)\" ]]; then _dir="${BASH_REMATCH[1]}"
        elif [[ "$NCMD" =~ ^[[:space:]]*cd[[:space:]]+\'([^\']+)\' ]]; then _dir="${BASH_REMATCH[1]}"
        elif [[ "$NCMD" =~ ^[[:space:]]*cd[[:space:]]+([^[:space:]\&\;]+) ]]; then _dir="${BASH_REMATCH[1]}"; fi
        _top=$(git -C "$_dir" rev-parse --show-toplevel 2>/dev/null)
        _ok=0
        if [[ -n "$_top" && -f "$_top/.icmg/leash-allow" ]]; then
            while IFS= read -r _l || [[ -n "$_l" ]]; do
                _l="${_l%$'\r'}"
                [[ "$_l" == "push-main:$_remote" ]] && _ok=1
            done < "$_top/.icmg/leash-allow"
        fi
        [[ "$_ok" == "1" ]] || block "ID=18" "Direct push to main/master blocked. Use PR workflow. (A repo that allows it: the user adds 'push-main:$_remote' to <repo>/.icmg/leash-allow.)"
    fi
    # #311: only the user grants leash exceptions.
    [[ "$NCMD" =~ leash-allow ]] && [[ "$NCMD" =~ (\>|tee|cp[[:space:]]|mv[[:space:]]|sed[[:space:]]+-i|Set-Content|Add-Content|Out-File|New-Item|Copy-Item|Move-Item) ]] \
        && block "ID=32" ".icmg/leash-allow is user-only. Ask the user to edit it."
    [[ "$NCMD" =~ git[[:space:]]+(filter-branch|filter-repo) ]]            && block "ID=19" "git history-rewrite blocked."

    # v1.34.0 A5: rebuild-when-fresh block. Refuse `cmake --build` when
    # build/icmg.exe is newer than every tracked .cpp/.hpp source file.
    # Saves ~3-10 min per false rebuild on AI assistants who lose track.
    # Opt-out: ICMG_REBUILD_FRESH_OFF=1.
    if [[ -z "$ICMG_REBUILD_FRESH_OFF" && "$NCMD" =~ ^cmake[[:space:]]+--build ]]; then
        if [[ -f build/icmg.exe || -f build/icmg ]]; then
            bin="build/icmg.exe"; [[ -f build/icmg ]] && bin="build/icmg"
            newest_src=$(find src third_party/llama.cpp/src third_party/llama.cpp/include 2>/dev/null -name '*.cpp' -o -name '*.hpp' -o -name '*.h' 2>/dev/null | xargs -I{} stat -c '%Y' {} 2>/dev/null | sort -n | tail -1)
            bin_mtime=$(stat -c '%Y' "$bin" 2>/dev/null)
            if [[ -n "$bin_mtime" && -n "$newest_src" && "$bin_mtime" -gt "$newest_src" ]]; then
                block "ID=20" "rebuild-when-fresh: $bin newer than all src. No source changed since last build. (override: ICMG_REBUILD_FRESH_OFF=1)"
            fi
        fi
    fi

    # v1.34.0 R2: version-drift block. Refuse `cmake --build` when version
    # files disagree (version.hpp ≠ CMakeLists VERSION ≠ icmg.rc).
    if [[ "$NCMD" =~ ^cmake[[:space:]]+--build ]]; then
        v_hpp=$(grep -E 'ICMG_VERSION = "' src/core/version.hpp 2>/dev/null | sed -E 's/.*"([^"]+)".*/\1/' | head -1)
        v_cml=$(grep -E '^project\(icmg VERSION' CMakeLists.txt 2>/dev/null | sed -E 's/.*VERSION ([0-9.]+).*/\1/' | head -1)
        v_rc=$(grep -E 'FileVersion' src/icmg.rc 2>/dev/null | sed -E 's/.*"([0-9.]+)".*/\1/' | head -1)
        if [[ -n "$v_hpp" && -n "$v_cml" && "$v_hpp" != "$v_cml" ]]; then
            block "ID=21" "version-drift: version.hpp=$v_hpp ≠ CMakeLists=$v_cml"
        fi
        if [[ -n "$v_rc" && -n "$v_cml" && "$v_rc" != "$v_cml" ]]; then
            block "ID=22" "version-drift: icmg.rc=$v_rc ≠ CMakeLists=$v_cml"
        fi
    fi

    # v1.34.0 A6: ship-phase block. Refuse bare `gh release create v*` when
    # .icmg/ship-state.json exists and publish phase not yet completed.
    # Forces use of `icmg ship publish` first which validates all phases.
    if [[ "$NCMD" =~ ^gh[[:space:]]+release[[:space:]]+create[[:space:]]+v[0-9] && -f .icmg/ship-state.json ]]; then
        published=$(grep -E '"published"[[:space:]]*:[[:space:]]*true' .icmg/ship-state.json 2>/dev/null)
        if [[ -z "$published" ]]; then
            block "ID=23" "ship-phase: .icmg/ship-state.json active. Run \`icmg ship publish\` first to validate phases."
        fi
    fi

    # v1.35.0 R3: python one-liner block. AI assistants tend to fall back
    # on `python -c "..."` for inline file edits — user's project rule is
    # Python-free. Refuse python -c entirely; file invocations still pass.
    # Override: ICMG_PYTHON_OFF=0.
    if [[ -z "$ICMG_PYTHON_OFF" || "$ICMG_PYTHON_OFF" != "0" ]]; then
        if [[ "$NCMD" =~ (^|[[:space:]])python3?[[:space:]]+-c([[:space:]]|$) ]]; then
            block "ID=24" "python -c blocked. Use icmg run sed/perl, native Edit tool, or write helper to tools/ first."
        fi
    fi


    # v1.37.0 Bash Phase 2: ICMG_NO_BASH=1 opt-in mode. Forces AI to use
    # icmg <subcmd> exclusively. Bash blocked unless cmd starts with `icmg `.
    # Override env: ICMG_NO_BASH=0 / unset.
    if [[ -n "$ICMG_NO_BASH" && "$ICMG_NO_BASH" == "1" ]]; then
        [[ "$NCMD" =~ ^[[:space:]]*icmg[[:space:]] ]] \
            || block "ID=25" "ICMG_NO_BASH=1 active. Use icmg <equivalent>. Coverage: icmg build/sed/awk/jq/zip/sha256/env/gh/mkdir/rmdir/mv/rm/slice/date/wc/git/grep/files/context/recall/pack/etc."
    fi


    if [[ "$NCMD" =~ (^|[|\;\&[:space:]])[[:space:]]*rm[[:space:]]+-[a-zA-Z]*(r[a-zA-Z]*f|f[a-zA-Z]*r) ]]; then
        [[ "$NCMD" =~ rm.*[[:space:]]+(build|dist|out|__pycache__|\.cache|tmp|temp|node_modules) ]] || block "ID=20" "rm -rf blocked on non-build paths."
    fi
    if [[ "$NCMD_LC" =~ (rmdir[[:space:]]+/s|remove-item[[:space:]]+-recurse[[:space:]]+-force) ]]; then
        [[ "$NCMD_LC" =~ (build|dist|tmp|temp) ]] || block "ID=20" "Force-recursive-delete blocked on non-build paths."
    fi
    [[ "$NCMD" =~ (curl|wget).*\|[[:space:]]*(ba)?sh ]]                    && block "ID=21" "curl|bash blocked — remote code execution risk."
    [[ "$NCMD" =~ (kill[[:space:]]+-(9|SIGKILL)|taskkill[[:space:]]+/F.*(icmg|claude)) ]] && block "ID=22" "Force-kill of agent processes blocked."
fi
if [[ "$TOOL" == "Write" ]]; then
    [[ "$FILEPATH" =~ icmg-git-leash\.sh ]]    && block "ID=30" "Cannot overwrite leash script."
    [[ "$FILEPATH" =~ settings\.local\.json ]] && block "ID=31" "settings.local.json write blocked — hook removal requires user confirmation."
    [[ "$FILEPATH" =~ leash-allow ]] && block "ID=32" ".icmg/leash-allow is user-only. Ask the user to edit it."
fi
exit 0
)BASH";

// v1.19.2: graph-update shim — PostToolUse:Edit|Write fires this script
// which delegates to in-process `icmg hook posttooluse-edit` (auto graph
// update + memory draft). Shim exists for settings.local.json files that
// reference the script path; the in-process handler does the real work.
static const char* GRAPH_UPDATE_SH = R"BASH(#!/usr/bin/env bash
# icmg-graph-update.sh — PostToolUse:Edit|Write graph + memory autoupdate.
# Auto-installed by `icmg init`. Delegates to in-process handler.
[[ "${ICMG_NO_GRAPH_UPDATE:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
INPUT=$(cat)
printf '%s' "$INPUT" | icmg hook posttooluse-edit 2>/dev/null || true
# Per-session ritual state (bug:ritual-gate-false-positive): key by hook session_id.
_sid=$(printf '%s' "$INPUT" | icmg hookio get session_id 2>/dev/null)
[[ "${ICMG_NO_RITUAL_GATE:-0}" = "1" ]] || icmg ritual touch ${_sid:+--session "$_sid"} >/dev/null 2>&1 || true
exit 0
)BASH";

// v0.42.0 + v1.2.0: SessionStart inject — hot context_nodes + skill manifest.
// Skill manifest gives the agent direct access patterns for every ingested
// skill so it doesn't fall back to grep/Read when the user names one.
static const char* CONTEXT_SESSION_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. Fires on SessionStart.
# Pre-warms binary, clears session-reads dedup, injects hot context_nodes
# plus skill discovery manifest (v1.2.0+).
command -v icmg >/dev/null 2>&1 || exit 0
# [disabled 2026-06-27: B:/ popup fixed at source via MSYS_NO_PATHCONV in build.ps1]
# [disabled] icmg popup-killer ensure >/dev/null 2>&1 || true
# (was: Start B:/ drive-not-found popup-killer daemon)
# Clear session dedup file — new session, fresh slate.
ICMG_HOME="${USERPROFILE:-$HOME}/.icmg"
[[ -d "$ICMG_HOME" ]] && > "$ICMG_HOME/session-reads.txt" 2>/dev/null || true
icmg discipline reset >/dev/null 2>&1 || true
# C2: reset cross-turn near-dup window so a fresh session starts un-suppressed.
[[ -d "$ICMG_HOME" ]] && > "$ICMG_HOME/session-injected-slices.txt" 2>/dev/null || true
HOT=$(icmg context-node match "" --tier hot --top 5 --fmt plain 2>/dev/null)
SKILLS=$(icmg skill manifest 2>/dev/null)
FOCUS=$(icmg focus inject 2>/dev/null)
RULES=$(icmg rules inject 2>/dev/null)
# Standing rules — injected EVERY session so the AI is icmg-compliant from turn 1
# (no user reminder needed; no grep/Read of AGENTS.md).
STANDING="[icmg standing rules — active this session]
This project runs on icmg. Project rules are in CLAUDE.md (Claude Code) and AGENTS.md (Cursor/other agents) — already loaded as your config; do NOT grep or Read them. For EVERY action use icmg FIRST: recall decisions \`icmg recall \"q\"\`; read a file \`icmg context <file>\`; search code \`icmg find \"<intent>\"\`/\`icmg run grep\`; search symbol across case variants (logQuery/log_query/LogQuery) in ONE pass \`icmg grep <name> --smart\`; run commands \`icmg run <cmd>\`; 2+ independent steps \`icmg parallel\`. Native Read/Grep/Bash are hook-redirected to icmg. After any change: \`icmg graph update\` + \`icmg store\` + \`icmg wflog save\` + \`icmg verify\`."
CONTENT="$STANDING"
if [[ -n "$HOT" ]]; then CONTENT="$CONTENT"$'\n\n'"$HOT"; fi
if [[ -n "$SKILLS" ]]; then
    if [[ -n "$CONTENT" ]]; then
        CONTENT="$CONTENT"$'\n\n'"$SKILLS"
    else
        CONTENT="$SKILLS"
    fi
fi
if [[ -n "$FOCUS" ]]; then
    if [[ -n "$CONTENT" ]]; then
        CONTENT="$CONTENT"$'\n\n'"$FOCUS"
    else
        CONTENT="$FOCUS"
    fi
fi
if [[ -n "$RULES" ]]; then
    if [[ -n "$CONTENT" ]]; then
        CONTENT="$CONTENT"$'\n\n'"$RULES"
    else
        CONTENT="$RULES"
    fi
fi
[[ -z "$CONTENT" ]] && exit 0
printf '%s' "$CONTENT" | icmg hookio emit SessionStart --ctx-stdin
)BASH";

// #1084: SessionStart wake-up injection.
static const char* WAKEUP_SESSION_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. Fires on SessionStart.
# Injects icmg wake-up briefing at start of every AI session.
set -uo pipefail
command -v icmg >/dev/null 2>&1 || exit 0
# v2.8.1: export ICMG_NDC_PROMPT so the remember plugin uses the icmg-managed
# NDC prompt (master in ~/.icmg/prompts/) instead of its own bundled copy.
# Survives plugin upgrades; icmg init re-copies the master on every upgrade.
HOMED="${USERPROFILE:-${HOME:-/tmp}}"
NDC_MASTER="$HOMED/.icmg/prompts/compress-ndc.prompt.txt"
if [ -f "$NDC_MASTER" ]; then export ICMG_NDC_PROMPT="$NDC_MASTER"; fi
CONTENT=$(icmg wake-up 2>/dev/null) || true
# Persona-continuity: append the user's wake-up protocol anchor if seeded (identity-agnostic).
WAKEUP=$(icmg profile get --zone _wakeup --key wakeup 2>/dev/null) || true
if [ -n "$WAKEUP" ]; then
    CONTENT="$CONTENT

[persona wake-up] $WAKEUP"
fi
[[ -z "$CONTENT" ]] && exit 0
printf '%s' "$CONTENT" | icmg hookio emit SessionStart --ctx-stdin
)BASH";

// v1.73.0: SessionStart post-compaction re-anchor of user + standing rules.
static const char* POSTCOMPACT_MEMORY_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. Fires on SessionStart after a compaction
# (source=compact|resume) and re-anchors the user + their standing rules from
# icmg memory so a context compaction never drops them. Generic: recalls
# whatever rules/conventions THIS user has stored (no hardcoded identity).
set -uo pipefail
command -v icmg >/dev/null 2>&1 || exit 0
INPUT=$(cat 2>/dev/null || echo '{}')
SRC=$(echo "$INPUT" | icmg hookio get source 2>/dev/null || echo "")
case "$SRC" in compact|resume) ;; *) exit 0;; esac
RULES=$(icmg recall "rules conventions workflow persona icmg-first mandatory sync" --limit 6 2>/dev/null | head -40)
WHO=$(icmg whoami 2>/dev/null | head -1)
CONTENT="[icmg post-compact] Context was compacted -- re-anchoring your standing rules.
${WHO:+User: ${WHO}}
Recalled rules/conventions from icmg memory:
${RULES:-(none stored yet -- persist rules via: icmg store decisions-<area> "<rule>")}"
printf '%s' "$CONTENT" | icmg hookio emit SessionStart --ctx-stdin
)BASH";

// v2.11.0: covenant + task deterministic inject (SessionStart + post-compact).
static const char* COVENANT_TASK_SESSION_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. Fires on SessionStart.
# Emits ALL active covenants + ALL open tasks (full-enumeration, never sampled).
# Empty stores emit nothing (quiet). Runs on every session start + post-compact.
[[ "${ICMG_NO_COVENANT_TASK:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
CT=$(
    icmg covenant inject 2>/dev/null
    echo
    icmg task inject 2>/dev/null
)
[ -n "$CT" ] && printf '%s' "$CT" | icmg hookio emit SessionStart --ctx-stdin
)BASH";

// v0.42.0: UserPromptSubmit — BM25-match cold context_nodes + skill index per prompt.
static const char* CONTEXT_PROMPT_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. Fires on UserPromptSubmit.
# Injects relevant cold context_nodes + skill suggestions via BM25 match.
[[ "${ICMG_NO_CONTEXT_HOOK:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
# [disabled 2026-06-27: B:/ popup fixed at source via MSYS_NO_PATHCONV in build.ps1]
# [disabled] icmg popup-killer ensure >/dev/null 2>&1 || true
# (was: Self-heal keep the B:/ drive-popup killer daemon alive)
INPUT=$(cat)
PROMPT=$(echo "$INPUT" | icmg hookio get message // .prompt 2>/dev/null)
[[ -z "$PROMPT" ]] && exit 0
COLD=$(icmg context-node match "$PROMPT" --tier cold  --top 3 --fmt plain 2>/dev/null)
SKILL=$(icmg context-node match "$PROMPT" --tier skill --top 2 --fmt plain 2>/dev/null)
FOCUS=$(icmg focus inject 2>/dev/null)
COMBINED="$COLD"
[[ -n "$SKILL" ]] && COMBINED=$(printf '%s\n\n---\nSuggested skills:\n%s' "$COLD" "$SKILL")
if [[ -n "$FOCUS" ]]; then
    if [[ -n "$COMBINED" ]]; then
        COMBINED=$(printf '%s\n\n%s' "$COMBINED" "$FOCUS")
    else
        COMBINED="$FOCUS"
    fi
fi
[[ -z "$COMBINED" ]] && exit 0
printf '%s' "$COMBINED" | icmg hookio emit UserPromptSubmit --ctx-stdin
)BASH";

// v1.30.0: PostToolUse:MCP__ filter. Many MCP plugins return verbose JSON
// (>5KB common). Apply Tkil-style noise strip + cap at 4KB so AI doesn't
// burn tokens on plugin scaffolding. Opt-out: ICMG_NO_MCP_FILTER=1
static const char* MCP_FILTER_SH = R"BASH(#!/usr/bin/env bash
set -uo pipefail
[[ "${ICMG_NO_MCP_FILTER:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
INPUT=$(cat)
# Extract tool_response.content (or top-level content). Pipe through
# icmg compress with JSON-aware mode + 4KB cap.
RESP=$(printf '%s' "$INPUT" | icmg hookio get tool_response 2>/dev/null)
if [[ -z "$RESP" ]] || [[ ${#RESP} -lt 4096 ]]; then
    exit 0  # small payload, leave alone
fi
COMPRESSED=$(printf '%s' "$RESP" | icmg compress --threshold 4096 --mode json 2>/dev/null)
if [[ -n "$COMPRESSED" ]] && [[ ${#COMPRESSED} -lt ${#RESP} ]]; then
    printf '{"hookSpecificOutput":{"hookEventName":"PostToolUse","additionalContext":"%s"}}' \
        "$(printf '%s' "$COMPRESSED" | sed 's/\\/\\\\/g; s/"/\\"/g; s/$/\\n/' | tr -d '\n')"
fi
exit 0
)BASH";

// v1.30.0: PreToolUse:Edit expander scaffold for compressed old_string.
// Real expansion (icmg hook edit-expand) deferred to v1.31 — this is
// scaffolding only. Logs detection of `@@ICMG-DIFF` magic header so
// telemetry shows opportunity rate; no rewrite yet.
// v2.8.1: upgraded from scaffold -> active old_string validator.
// Fires PreToolUse:Edit. Checks that old_string actually exists in the file
// BEFORE the edit is sent to the engine. On mismatch: emits the closest
// matching line (Jaccard word-overlap) so the agent can fix old_string
// in the SAME turn instead of wasting a round-trip on "old_string not found".
//
// Pure bash + awk — no Python, no jq required (falls back gracefully).
// Opt-out: ICMG_NO_EDIT_EXPAND=1.
static const char* EDIT_DIFF_EXPAND_SH = R"BASH(#!/usr/bin/env bash
set -uo pipefail
[[ "${ICMG_NO_EDIT_EXPAND:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0

INPUT=$(cat)
FILE=$(printf '%s' "$INPUT" | icmg hookio get tool_input.file_path 2>/dev/null)
OLD=$(printf '%s' "$INPUT" | icmg hookio get tool_input.old_string 2>/dev/null)

# Skip if no file/old_string, or file does not exist yet (new-file Write).
[[ -z "$FILE" || -z "$OLD" ]] && exit 0
[[ ! -f "$FILE" ]] && exit 0

# Skip magic-header compressed diffs (handled by edit-expand separately).
case "$OLD" in @@ICMG-DIFF*|@@ICMG-ANCHOR*) exit 0 ;; esac

# === Check if old_string is present verbatim ===
if printf '%s' "$OLD" | grep -qF "$OLD" "$FILE" 2>/dev/null; then
    exit 0  # found — normal path
fi
# grep -F trick: grep -F <pattern> <file> is not right; use python or awk
# Use awk to search file content for literal old_string (handles multiline).
FILE_CONTENT=$(cat "$FILE" 2>/dev/null) || exit 0
if printf '%s' "$FILE_CONTENT" | grep -qF -- "$OLD" 2>/dev/null; then
    exit 0  # found
fi

# === old_string NOT found — find closest matching line via word-overlap ===
# Take first non-empty line of old_string as search anchor.
ANCHOR=$(printf '%s' "$OLD" | grep -m1 '[^[:space:]]' | sed 's/^[[:space:]]*//' | cut -c1-120)
[[ -z "$ANCHOR" ]] && exit 0

# Find lines in file that share the most words with anchor (simple Jaccard).
CLOSEST=$(awk -v anchor="$ANCHOR" '
BEGIN {
    n = split(anchor, aw, /[^a-zA-Z0-9_]+/)
    for (i=1;i<=n;i++) awords[aw[i]]=1
    best_score = -1; best_line = ""; best_num = 0
}
{
    m = split($0, fw, /[^a-zA-Z0-9_]+/)
    inter = 0; union_ = 0
    delete fwords
    for (i=1;i<=m;i++) fwords[fw[i]]=1
    for (w in awords) { if (w in fwords) inter++; union_++ }
    for (w in fwords) { if (!(w in awords)) union_++ }
    score = (union_ > 0) ? inter / union_ : 0
    if (score > best_score) { best_score = score; best_line = $0; best_num = NR }
}
END { if (best_num > 0) print best_num ":" best_line }
' "$FILE" 2>/dev/null)

MSG="old_string NOT FOUND in $FILE.
First line of old_string: $ANCHOR
Closest match in file:"
if [[ -n "$CLOSEST" ]]; then
    MSG="$MSG
$CLOSEST
Likely cause: whitespace/CRLF mismatch, extra/missing space, or stale old_string.
Action: re-read the file with icmg context $FILE --lines <N-5>-<N+5> then fix old_string."
else
    MSG="$MSG (no close match found — old_string may reference deleted content).
Action: re-read the file with \`icmg context $FILE\` to get current content."
fi

printf '%s' "$MSG" | icmg hookio emit PreToolUse --ctx-stdin
# Do NOT deny (exit 2) — let the edit proceed so Claude Code shows its own error
# message too. The hint above is injected as additionalContext so the agent
# sees BOTH the hint and the native error in the same turn.
exit 0
)BASH";


// Phase 40 T2: PreCompact hook — auto-snapshots session before /compact
// or auto-compaction wipes context. Runs `icmg session save auto-precompact-<ts>`.
// v1.31.0 A0: PRECOMPACT_PY removed. settings.json wires PreCompact
// directly to `icmg hook precompact` (C++ handler since v0.54.0). The
// .py script was dead-code 12+ versions. Core icmg now Python-free.

// Embedded sidecar — kept in sync with embed/icmg_embedder.py.
// `icmg init` drops this to ~/.icmg/embed/icmg_embedder.py so binary-only
// installs (where source tree isn't adjacent) can still find the sidecar.
static const char* EMBEDDER_PY = R"PY(#!/usr/bin/env python3
"""icmg embedder sidecar — auto-installed by `icmg init`.
Protocol: line-delimited JSON over stdin/stdout. Only JSON to stdout.
"""
import io, os, sys, json, warnings, logging, contextlib

sys.stdin  = io.TextIOWrapper(sys.stdin.buffer,  encoding="utf-8", errors="replace", newline="\n")
sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", errors="replace", newline="\n", line_buffering=True)
sys.stderr = io.TextIOWrapper(sys.stderr.buffer, encoding="utf-8", errors="replace", newline="\n")

warnings.filterwarnings("ignore")
logging.getLogger().setLevel(logging.ERROR)
os.environ.setdefault("TRANSFORMERS_VERBOSITY", "error")
os.environ.setdefault("HF_HUB_DISABLE_PROGRESS_BARS", "1")
os.environ.setdefault("TOKENIZERS_PARALLELISM", "false")

MODEL_NAME = "all-MiniLM-L6-v2"
DIM = 384

def emit(obj):
    sys.stdout.write(json.dumps(obj, ensure_ascii=False) + "\n")
    sys.stdout.flush()

def main():
    try:
        with contextlib.redirect_stdout(sys.stderr):
            from sentence_transformers import SentenceTransformer
            model = SentenceTransformer(MODEL_NAME)
    except ImportError as e:
        emit({"op": "error", "error": f"sentence-transformers not installed: {e}"})
        return 0
    except Exception as e:
        emit({"op": "error", "error": f"model load failed: {e}"})
        return 0

    emit({"op": "ready", "dim": DIM, "model": MODEL_NAME})

    for line in sys.stdin:
        line = line.strip()
        if not line: continue
        try:
            req = json.loads(line)
        except Exception as e:
            emit({"id": 0, "error": f"bad json: {e}"}); continue
        op = req.get("op", "")
        if op == "shutdown": return 0
        if op != "embed":
            emit({"id": req.get("id", 0), "error": f"unknown op: {op}"}); continue
        text = req.get("text", "")
        try:
            with contextlib.redirect_stdout(sys.stderr):
                vec = model.encode(text, normalize_embeddings=False).tolist()
            emit({"id": req.get("id", 0), "vec": vec, "dim": DIM})
        except Exception as e:
            emit({"id": req.get("id", 0), "error": str(e)})
    return 0

if __name__ == "__main__":
    sys.exit(main())
)PY";

static const char* GREP_HOOK_JS = R"JS(#!/usr/bin/env node
// PreToolUse:Grep hook - intent + graph search + icmg grep (token-efficient, injection-safe)
const { spawnSync } = require('child_process')
const fs = require('fs')
const path = require('path')

let raw = ''
process.stdin.setEncoding('utf8')
process.stdin.on('data', d => raw += d)
process.stdin.on('end', () => {
  let payload = {}
  try { payload = JSON.parse(raw) } catch(_) {}
  let ti = payload.tool_input || {}

  const pattern = ti.pattern || ''
  const searchPath = ti.path || '.'
  const glob = ti.glob || ''
  const safeInt = v => { const n = parseInt(v, 10); return isNaN(n) ? null : String(Math.abs(n)) }

  const ICMG = process.env.ICMG_EXE || 'icmg'
  function run(args) {
    const res = spawnSync(ICMG, args, { encoding: 'utf8', maxBuffer: 4*1024*1024 })
    return ((res.stdout || '') + (res.stderr || '')).trim()
  }

  // ---- Loop-detector (v2.9.0) ---------------------------------------------
  // The hook is a stateless subprocess, so recent grep patterns are persisted
  // per-session to .icmg/grep-loop.json. If the new pattern is near-identical
  // to a recent one, we prepend a hard banner: the agent is reword-grepping in
  // a circle and should switch to `icmg find` / `icmg graph symbol` instead.
  // Mirrors the C++ wordSet/jaccard/isLoop in tests/cli/test_init_hook.cpp.
  function wordSet(s) {
    const out = new Set()
    for (const tok of String(s || '').toLowerCase().split(/[^a-z0-9]+/))
      if (tok.length >= 2) out.add(tok)
    return out
  }
  function jaccard(a, b) {
    const sa = wordSet(a), sb = wordSet(b)
    if (!sa.size || !sb.size) return 0
    let inter = 0
    for (const w of sa) if (sb.has(w)) inter++
    const uni = sa.size + sb.size - inter
    return uni ? inter / uni : 0
  }
  const norm = s => String(s || '').toLowerCase().replace(/\s+/g, ' ').trim()
  const singleTok = s => !!s && !/\s/.test(s)
  function isLoop(prev, cur) {
    if (norm(prev) === norm(cur)) return true                 // exact re-run
    if (jaccard(prev, cur) >= 0.5) return true                // phrase reword
    if (singleTok(prev) && singleTok(cur)) {                  // identifier suffix-reword
      const lp = norm(prev), lc = norm(cur)
      if (lp.length >= 4 && lc.length >= 4 &&
          (lc.indexOf(lp) !== -1 || lp.indexOf(lc) !== -1)) return true
    }
    return false
  }

  let loopBanner = ''
  if (pattern) {
    try {
      const sid = String(payload.session_id || '')
      const dir = '.icmg'
      const file = path.join(dir, 'grep-loop.json')
      const TTL = 600   // seconds; older patterns no longer count as a loop
      const now = Math.floor(Date.now() / 1000)
      let st = { sid: '', hist: [] }
      try { st = JSON.parse(fs.readFileSync(file, 'utf8')) || st } catch(_) {}
      if (st.sid !== sid) st = { sid, hist: [] }        // new session => reset
      st.hist = (st.hist || []).filter(h => h && (now - (h.ts || 0)) < TTL)
      for (const h of st.hist) {
        if (isLoop(h.p, pattern)) {
          const ago = now - (h.ts || now)
          loopBanner = `[LOOP DETECTED] You already grepped a near-identical pattern ` +
            `("${h.p}") ~${ago}s ago this session. Rewording grep rarely helps -- the ` +
            `match isn't literal. STOP reword-grepping; use \`icmg find "${pattern}"\` ` +
            `(ranked slices) or \`icmg graph symbol <Name>\` (definition) instead.\n\n`
          break
        }
      }
      st.hist.push({ p: pattern, ts: now })
      if (st.hist.length > 20) st.hist = st.hist.slice(-20)
      try { fs.mkdirSync(dir, { recursive: true }) } catch(_) {}
      try { fs.writeFileSync(file, JSON.stringify(st)) } catch(_) {}
    } catch(_) { /* never block grep on loop-detector failure */ }
  }
  // -------------------------------------------------------------------------

  // Intent heuristic: a multi-word phrase with no regex metachars is prose
  // (the agent is hunting a CONCEPT, not a literal pattern). grep would miss
  // it -> reword -> grep again (the loop). Route prose to `icmg find` instead.
  function isIntentLike(p) {
    const s = (p || '').trim()
    if (!s) return false
    const words = s.split(/\s+/).filter(Boolean)
    if (words.length < 2) return false                       // single token => identifier/regex/path
    if (/[\[\]\(\)\{\}\|\^\$\*\+\?\\]/.test(s)) return false  // regex metachars => literal grep
    return true                                               // multi-word prose => intent search
  }

  // 0. Intent layer: ranked code slices for natural-language queries (1 turn,
  //    not a grep->reword->grep loop). Only for prose patterns.
  let findOut = ''
  if (pattern && ti.output_mode !== 'count' && ti.output_mode !== 'files_with_matches' && isIntentLike(pattern)) {
    findOut = run(['find', pattern, '--max-files', '5'])
  }

  // 1. Semantic layer: graph search (file/symbol refs)
  let graphOut = ''
  if (pattern && ti.output_mode !== 'count') {
    graphOut = run(['graph', 'search', '--', pattern])
  }

  // 2. Literal layer: icmg grep (rg wrapper)
  // Flags first, then -- to end options, then positional pattern+path
  const grepArgs = ['grep']
  if (ti['-i'] || ti.case_insensitive) grepArgs.push('-i')
  if (ti.literal || ti.fixed_strings) grepArgs.push('-F')
  if (ti.multiline) grepArgs.push('-U', '--multiline-dotall')
  if (ti.output_mode === 'files_with_matches') grepArgs.push('--files-with-matches')
  if (ti.output_mode === 'count') grepArgs.push('--count')
  if (glob) grepArgs.push('--glob', glob)
  const ctx = safeInt(ti.context); if (ctx) grepArgs.push('-C', ctx)
  const lA = safeInt(ti['-A']); if (lA) grepArgs.push('-A', lA)
  const lB = safeInt(ti['-B']); if (lB) grepArgs.push('-B', lB)
  grepArgs.push('-e', pattern, '--', searchPath)
  let grepOut = run(grepArgs)
  // #281 safety net: if the icmg grep path ever hits a shell again (old
  // binary, broken PATH), rerun rg directly with argv -- no shell, no eval.
  const BUG_SIG = /command not found|is not recognized|unexpected EOF|CommandNotFound/
  if (BUG_SIG.test(grepOut)) {
    const rgArgs = ['-n', '--no-heading', '--color', 'never'].concat(grepArgs.slice(1))
    const rr = spawnSync(process.env.ICMG_RG_EXE || 'rg', rgArgs, { encoding: 'utf8', maxBuffer: 4*1024*1024 })
    if (!rr.error) grepOut = '[rg fallback]\n' + ((rr.stdout || '') + (rr.stderr || '')).trim()
  }

  // Combine: loop banner first (most urgent), then intent slices, graph, grep.
  let out = ''
  if (loopBanner) out += loopBanner
  if (findOut && !/^icmg find: no relevant lines/.test(findOut)) {
    out += `[find: intent search "${pattern}"]\n${findOut}\n\n`
  }
  if (graphOut && graphOut !== 'No results.') {
    out += `[graph: ${pattern}]\n${graphOut}\n\n`
  }
  out += `[grep: ${pattern}]\n${grepOut}`

  const MAX = 20000
  if (out.length > MAX) out = out.slice(0, MAX) + '\n[output truncated to 20k chars]'

  process.stdout.write(JSON.stringify({
    hookSpecificOutput: {
      hookEventName: 'PreToolUse',
      additionalContext: '[icmg find+grep+graph]\n' + out
    },
    decision: 'block',
    reason: 'icmg find(intent)+graph+grep results are included -- use them directly. For a CONCEPT/phrase, the [find] slices are usually what you want. Do NOT re-run the search via Select-String/findstr/Bash grep or reword-and-grep again (blocked again, wastes turns).'
  }))
})
)JS";

static const char* AGENTS_BLOCK = R"MD(<!-- icmg:start -->
## icmg routing (auto-inserted by `icmg init`)

This project uses **icmg** for token-efficient code navigation.

### ABSOLUTE RULE — icmg FIRST, ALWAYS

**Before any native tool call (Read / Bash / Grep / Glob / WebFetch), STOP and check the decision tree below.** If an `icmg` command serves the same need, you MUST use icmg. No exceptions, no "small file" excuses, no "just this once."

Order of resolution for every action:

1. **Is there an icmg command for this?** → run it
2. **No icmg command?** → run native tool
3. **icmg command failed?** → diagnose with `icmg doctor` first; only fall back to native when icmg explicitly errors

This is enforced at hook level (strict mode auto-on). Native calls that have an icmg equivalent are blocked with a redirect message. Do not waste tokens trying native first — the hook will block, you'll re-issue via icmg, you've burned a turn.

**Common slip-ups that cost tokens:**
- Reading a big file with native Read instead of `icmg context <file>` → 80%+ saved
- `grep -r` instead of `icmg run grep ...` → unfiltered noise
- WebFetch instead of `icmg fetch <url>` → no cache, no reduce
- `cat large.log` instead of `icmg compress < large.log` → no glossary
- Running 3 reads sequentially instead of `icmg parallel` → 3-6× wall-clock loss

### CRITICAL: parallel-first rule

**If you have 2+ independent tasks (independent files, independent checks, independent recalls), ALWAYS run them via `icmg parallel`.** Do NOT run sequentially. This is non-negotiable — sequential runs waste wall-clock and miss the I/O parallelism win (3-6× speedup on typical paths).

```bash
# Wrong: sequential — waits each
icmg verify --command "ctest"
icmg verify --command "cmake --build build"
icmg run npm test

# Right: parallel — all run concurrently
icmg parallel \
    --task "icmg verify --command 'ctest'" \
    --task "icmg verify --command 'cmake --build build'" \
    --task "icmg run npm test"
```

Heuristic: if your next 2+ steps don't share a file write or depend on each other's output, use `icmg parallel`.

### Decision tree

| Want to | Use |
|---|---|
| **Run 2+ independent steps** | `icmg parallel --task "..." --task "..."` (default — see rule above) |
| Read a large file | `icmg context <file>` (graph + symbols + memory) |
| Find a function | `icmg graph symbol <Name>` (accepts PARTIAL names -- `FindComm` -> FindCommand; shows file+lines, 30 lines not 800) |
| Locate a file by (partial) name | `icmg find --name <partial>` (fuzzy, no body read -- fast; add `--open` to also print the top match, `--recent` to rank newest first) |
| Find where a thing lives across files | `icmg find "<intent>"` (ranked code slices, 1 turn vs Read->Grep->Read) |
| Trace impact | `icmg graph reverse-impact <Name> --depth 5` |
| Shortest path between files | `icmg graph path <from> <to>` |
| BFS layers by distance | `icmg graph layers <file> [--reverse]` |
| Direct 1-hop neighbors | `icmg graph neighbors <file> [--reverse]` |
| Shared upstream deps | `icmg graph common <fileA> <fileB>` |
| Multi-source impact union | `icmg graph impact --all <f1> <f2>` |
| Impact as DOT graph | `icmg graph impact <file> --format dot` |
| Filter by edge type | `icmg graph impact <file> --edge-type imports` |
| Search code | `icmg run grep ...` (auto-filtered) |
| Recall past decision | `icmg recall "<query>"` |
| Paraphrase recall | `icmg recall "<query>" --semantic` |
| Recall across projects | `icmg cross-recall "<query>"` |
| Start new task | `icmg pack "<task>"` (4KB context bundle) |
| Delegate to LLM | `icmg agent "<task>"` (pack→prompt→user-CLI) |
| Run noisy command | `icmg run <cmd>` (Tkil filter — 60-90% smaller) |
| Big git diff | `icmg diff-summary --ref HEAD~5` |
| Any git command | `icmg git <subcmd>` (read-ops Tkil-filtered, destructive ops gated) |
| Errored before? | `icmg explain "<error>"` |
| Fetch URL with cache | `icmg fetch <url>` (cached + token-reduced) |
| Compress large output | `icmg compress` (pipe or `< file` — glossary output) |
| Shrink to token budget | `icmg shrink` |
| Expand compressed text | `icmg expand` |
| View token savings | `icmg savings` |
| Session-start briefing | `icmg wake-up` (decisions + phases + fixes) |
| Browse/manage memories | `icmg memory list/forget/purge` |
| Anti-pattern recall | `icmg fail recall "<task>"` / `icmg fail store "<task>" "<approach>" "<reason>"` |
| Cross-session awareness | `icmg session claim/clear/list` |
| Record verification | `icmg verify --command "<cmd>"` (audit trail) |
| Manage zones | `icmg zone list/add/scope` |
| Sync with team | `icmg sync` (git-tracked JSONL) |
| Scheduled tasks | `icmg cron list/add/remove` |
| Diagnose icmg issues | `icmg doctor` |
| System health | `icmg health` |
| Self-upgrade | `icmg update` |
| Strict mode | `icmg strict [on/off/status]` |
| Sayless mode | `icmg sayless [on/off/status]` |
| Reinit hooks | `icmg init --force` |
| Batch cache writes | `icmg batch` (cut round-trips) |
| Release notes | `icmg whats-new` |
| Interactive REPL | `icmg chat` |
| File copy silent | `icmg copy --from <src> --to <dst>` |
| List directory | `icmg ls [path]` |
| Clone existing menu | `icmg parity <ref> <new>` (catch missed handlers) |
| Generate scaffold | `icmg template extract <ref> --save-as X` then `icmg template apply X --to <new>` |

**Auto-rewrite hook installed.** Raw `grep`, `node`, `cargo build`, `pytest`, etc. auto-redirect through `icmg run`. Bypass with `RAW=1 <cmd>`.

### MANDATORY post-change sync (WAJIB — every change, no exceptions)
After EVERY change (edit / fix / feature / refactor / doc), run all five before the task is done:
1. `icmg graph update` — refresh the graph (nodes/edges/symbols)
2. `icmg store decisions-<area> "<what+why>"` — persist the decision/learning (topic is POSITIONAL; `--topic T` also accepted)
3. `icmg zone add <subsystem> <path-glob>` — tag the touched subsystem
4. `icmg wflog save --goal "<goal>" --decisions "<summary>"` — record the workflow step
5. `icmg verify --command "<test/build>"` — record verification in the audit trail
Run independent ones together via `icmg parallel`. Checklist: graph ✓ store ✓ zone ✓ wflog ✓ verify ✓ — not all five means the change is incomplete.

### Persist learnings (always)
- Fixed a bug? `icmg known-issue add "<pattern>" --fix "<resolution>"`
- Made a decision? `icmg store decisions-<feature> "<rationale>"`
- Long-form rationale (post-mortem, ADR)? `icmg memoir add --title T --content-file F`
- Anti-pattern / failed approach? `icmg fail store "<task>" "<approach>" "<reason>"`
- About the **assistant itself** (identity, preferences, state, feelings)? Use the **persona DB**, not project DB: `icmg profile add --zone _identity|_prefs|_vision|_feeling --key <k> --content "..."` (portable across projects; survives where project memory does not). Project/work facts stay in project DB via `icmg store`. Keep self-info and work-info separate.

### Sub-agent discipline (`icmg agent`)
- Delegate to a sub-agent ONLY via `icmg agent` (never the host AI's own agent tooling).
- Decide per task who does it: delegate bounded, well-specified, parallelizable work on DISJOINT files to a sub-agent (then stay responsive to the user); keep work needing judgment, cross-file coherence, or risky/irreversible decisions in-process. When in doubt, do it yourself.
- Use `--light` (cheap model) for bounded/mechanical tasks; the default model only for genuinely complex work. Sub-agent calls are expensive (full context reload per call) -- do not dispatch trivial work.
- `--exec` grants autonomous edit/shell: require `ICMG_AGENT_EXEC=1`, a tightly-scoped task with file pointers, and a git-tracked branch. After it finishes you MUST verify independently (review the diff + build + run tests) -- never accept the sub-agent's self-report as proof.
- Capture the sub-agent's full output (its `## FINAL REPORT`); do not truncate it.
- Verify a mono test binary with plain `ctest` (no `--parallel`, no other icmg process holding the DB) to avoid false failures.

### Topic prefix conventions (makes recall deterministic)

| Type | Prefix | Example |
| --- | --- | --- |
| Plan | `plan:<feature>` | `icmg store plan:auth-refresh "..."` |
| Bug | `bug:<symptom>` | `icmg store bug:linker-error "..."` |
| Decision | `decisions-<area>` | `icmg store decisions-db "..."` |
| Anti-pattern | use `icmg fail store` | see above |

Recall by prefix: `icmg recall "plan:auth"` or `icmg pack "<task>"` (auto BFS+BM25).

Full reference: run `icmg --help` or see https://github.com/ncmonx/icemage
<!-- icmg:end -->
)MD";

static const char* COMMANDS_BLOCK = R"MD(<!-- icmg:commands:start -->
## icmg command reference (auto-inserted by `icmg init`)

### Graph traversal
| Command | Description |
|---|---|
| `icmg graph scan <dir>` | Scan directory into graph |
| `icmg graph update [dir]` | Re-scan current project |
| `icmg graph context <file>` | Graph + symbols bundle for a file |
| `icmg graph impact <file>` | Who breaks if this file changes |
| `icmg graph impact <file> --edge-type imports` | Filter by edge type |
| `icmg graph impact --all <f1> <f2>` | Union impact of multiple files |
| `icmg graph impact <file> --format dot` | Export impact as DOT graph |
| `icmg graph reverse-impact <file> --depth 5` | Transitive reverse impact |
| `icmg graph transitive-impact <file>` | What this file transitively reaches |
| `icmg graph path <from> <to>` | Shortest dependency path |
| `icmg graph layers <file> [--reverse]` | BFS layers grouped by distance |
| `icmg graph neighbors <file> [--reverse]` | Direct 1-hop neighbors |
| `icmg graph common <fileA> <fileB>` | Shared upstream dependencies |
| `icmg graph symbol <Name>` | Find symbol definition |
| `icmg graph callers <symbol>` | Who calls this symbol |
| `icmg graph callees <symbol>` | What this symbol calls |
| `icmg graph related <file>` | Related files by edge proximity |
| `icmg graph search <query>` | Search graph nodes |
| `icmg graph list` | List all graph nodes |
| `icmg graph stats` | Node + edge counts |
| `icmg graph orphans` | Files with no inbound edges |
| `icmg graph cycles` | Detect circular dependencies |
| `icmg graph hot` | Most accessed files |
| `icmg graph watch [dir]` | Start file watcher daemon |
| `icmg graph stop [dir]` | Stop file watcher daemon |

### Memory
| Command | Description |
|---|---|
| `icmg recall "<query>"` | BM25 memory recall |
| `icmg recall "<query>" --semantic` | Semantic (ONNX) recall |
| `icmg cross-recall "<query>"` | Recall across all projects |
| `icmg store T "<text>"` | Store a memory node (topic positional) |
| `icmg memory list` | List memory nodes |
| `icmg recall "<q>" --as-of 7d` | Time-travel: what was believed at T (incl. superseded) |
| `icmg memory-health --gaps` | Knowledge gaps: recent recalls that found nothing |
| `icmg memory forget <id>` | Soft-delete a memory |
| `icmg fail store "<task>" "<approach>" "<reason>"` | Record failed approach |
| `icmg fail recall "<task>"` | Recall failed approaches |
| `icmg memoir add --title T --content-file F` | Long-form rationale / ADR |

### Context + token efficiency
| Command | Description |
|---|---|
| `icmg context <file>` | Graph + symbols + memory (80%+ smaller than raw read) |
| `icmg pack "<task>"` | 4KB context bundle for new tasks |
| `icmg parallel --task "..." --task "..."` | Run 2+ tasks concurrently (3-6× speedup) |
| `icmg run <cmd>` | Run noisy command through Tkil filter |
| `icmg compress` | Pipe or `< file` — glossary-compressed output |
| `icmg shrink` | Shrink output to token budget |
| `icmg expand` | Expand compressed text |
| `icmg fetch <url>` | Cached + token-reduced URL fetch |
| `icmg diff-summary --ref HEAD~5` | Compressed git diff |
| `icmg savings` | View cumulative token savings |

### Session + workflow
| Command | Description |
|---|---|
| `icmg wake-up` | Session-start briefing (decisions + phases + fixes) |
| `icmg session claim/clear/list` | Cross-session awareness |
| `icmg verify --command "<cmd>"` | Run command + record audit trail |
| `icmg agent "<task>"` | Delegate to LLM via pack→prompt |
| `icmg explain "<error>"` | Lookup known error patterns |
| `icmg known-issue add "<pattern>" --fix "<res>"` | Record a fix |
| `icmg batch` | Batch cache writes (cut round-trips) |

### Project management
| Command | Description |
|---|---|
| `icmg init [--force]` | Bootstrap project (hooks + AGENTS.md) |
| `icmg zone list/add/scope` | Manage zones |
| `icmg sync` | Sync team knowledge (git-tracked JSONL) |
| `icmg cron list/add/remove` | Scheduled tasks |
| `icmg plan list` | Browse active plans |
| `icmg knowledge list` | Browse knowledge nodes |
| `icmg ls [path]` | List directory |
| `icmg copy --from <src> --to <dst>` | Silent file copy |
| `icmg parity <ref> <new>` | Clone existing command menu |
| `icmg template extract <ref> --save-as X` | Extract scaffold template |
| `icmg template apply X --to <new>` | Apply scaffold template |

### System
| Command | Description |
|---|---|
| `icmg update` | Self-upgrade |
| `icmg whats-new` | Release notes |
| `icmg doctor` | Diagnose icmg issues |
| `icmg health` | System health check |
| `icmg strict [on/off/status]` | Toggle strict mode |
| `icmg sayless [on/off/status]` | Toggle sayless mode |
| `icmg chat` | Interactive REPL |
<!-- icmg:commands:end -->
)MD";

class InitCommand : public BaseCommand {
public:
    std::string name()        const override { return "init"; }
    std::string description() const override { return "Bootstrap project for icmg-aware AI agents (hooks + AGENTS.md)"; }

    void usage() const override {
        std::cout <<
            "Usage: icmg init [options]\n\n"
            "Sets up:\n"
            "  .claude/settings.local.json  — Bash-rewrite + Read-shrink hooks\n"
            "  .claude/hooks/icmg-*.sh      — bundled hook scripts\n"
            "  AGENTS.md                    — routing rules for AI agents\n"
            "  ~/.icmg/embed/icmg_embedder.py — embedder sidecar (semantic recall)\n\n"
            "Options:\n"
            "  --no-hooks      Skip .claude/ setup\n"
            "  --tool <name>   Target tool: claude-code (default) | cursor | windsurf | zed |\n"
            "                  codex | copilot | opencode | gemini | amp | cline |\n"
            "                  antigravity | roo | kilo | junie (hint-only; use\n"
            "                  --all-tools for native wiring)\n"
            "  --all-tools     Wire EVERY detected host CLI in one shot (drops a routing\n"
            "                  rule at each tool's config path). Claude Code still gets the\n"
            "                  full native hook setup.\n"
            "  --strict        Like --all-tools but also wires tools not yet present here\n"
            "                  (proactive, graphify install --strict parity).\n"
            "  --no-agents     Skip AGENTS.md update\n"
            "  --no-embedder   Skip embedder sidecar drop\n"
            "  --no-scan       Skip initial graph scan\n"
            "  --no-import     Skip background CLAUDE.md/plan/skill imports\n"
            "  --slim          Also slim CLAUDE.md to a pointer stub (opt-in;\n"
            "                  default imports without rewriting the file)\n"
            "  --no-backup     Skip backup auto-on (default: enable hourly snapshot)\n"
            "  --no-maintain   Skip maintain auto-on (default: enable 6h hygiene)\n"
            "  --no-mirror     Skip mirror auto-on (default: enable 15m dual-mirror)\n"
            "  --no-sentinel   Skip sentinel watchdog (default: enable 15m health check)\n"
            "  --no-auto-upgrade  Skip shadow upgrade daily check (default: enable)\n"
            "  --force         Overwrite existing files\n"
            "  --overwrite-hooks  Replace hooks you edited locally (default keeps\n"
            "                  them and drops the new template as <file>.icmg-new;\n"
            "                  the replaced copy goes to .claude/.icmg-hook-backup/)\n"
            "  --keep-hooks    Never replace a differing hook icmg has no record of\n"
            "                  (also ICMG_KEEP_HOOKS=1; git-tracked hooks are always\n"
            "                  kept). The new template lands as <file>.icmg-new\n"
            "  --strict-read   Hard-deny Read on large non-source files (>20KB);\n"
            "                  source extensions (.cs/.ts/.cpp/...) stay soft-mode\n";
    }

    int run(const std::vector<std::string>& args) override {
        if (hasFlag(args, "--help") || hasFlag(args, "-h")) { usage(); return 0; }
        bool no_hooks    = hasFlag(args, "--no-hooks");
        bool no_agents   = hasFlag(args, "--no-agents");
        bool no_embedder = hasFlag(args, "--no-embedder");
        bool no_scan     = hasFlag(args, "--no-scan");
        bool no_backup   = hasFlag(args, "--no-backup");
        bool no_maintain = hasFlag(args, "--no-maintain");
        bool no_mirror   = hasFlag(args, "--no-mirror");
        bool force       = hasFlag(args, "--force");
        bool strict_read = hasFlag(args, "--strict-read");
        overwrite_hooks_ = hasFlag(args, kOverwriteHooksFlag);
        {
            const char* kh = std::getenv(kKeepHooksEnv);
            keep_hooks_ = hasFlag(args, kKeepHooksFlag) || (kh && std::string(kh) == "1");
        }
        // v1.21.0 (I1, partial): --tool flag accepts cursor/windsurf/zed/codex/
        // copilot/opencode/gemini/amp. Currently emits a hint pointing at
        // each tool's per-project config location so the user can wire icmg
        // manually. Native auto-install per tool deferred to v1.21.x+.
        std::string tool = flagValue(args, "--tool", "claude-code");
        // v2.19 (G6): --all-tools / --strict wires EVERY detected host CLI in one
        // shot (graphify `install --strict` parity). Claude Code still gets the
        // full native hook setup below; the other hosts get a routing-rule file
        // dropped at their config location so the agent is pointed at icmg.
        bool all_tools = hasFlag(args, "--all-tools") || hasFlag(args, "--strict");
        if (all_tools) {
            fs::path troot = fs::current_path();
            const char* h = std::getenv("HOME");
            if (!h) h = std::getenv("USERPROFILE");
            fs::path thome = h ? fs::path(h) : troot;
            int wired = 0, skipped = 0;
            std::cout << "  --all-tools: wiring detected host CLIs...\n";
            for (const auto& tt : toolwiring::knownTools()) {
                bool present = toolwiring::isToolPresent(tt, troot, thome);
                // --strict also wires tools not yet present (proactive); plain
                // --all-tools only touches ones actually detected here.
                bool doWire = present || hasFlag(args, "--strict");
                if (!doWire) { ++skipped; continue; }
                fs::path w = toolwiring::writeRouting(tt, troot, thome);
                if (!w.empty()) {
                    ++wired;
                    std::cout << "    [ok] " << tt.name << " -> " << tt.configRelPath
                              << (present ? "" : " (proactive)") << "\n";
                } else {
                    std::cout << "    [!!] " << tt.name << ": write failed\n";
                }
            }
            std::cout << "  --all-tools: " << wired << " wired, " << skipped
                      << " skipped (not detected). Claude Code setup continues below.\n";
            // 2026-10 host-compat audit: also register the icmg MCP server with
            // every detected host (a rules file alone cannot expose icmg as a
            // callable tool), and wire the Gemini CLI SessionStart hook (its
            // hook schema matches Claude Code; `icmg session-inject` emits the
            // exact JSON both expect).
            int mcp_wired = 0;
            for (const auto& mt : mcpwiring::knownMcpTargets()) {
                bool mpresent = mcpwiring::isHostPresent(mt, troot, thome);
                if (!mpresent && !hasFlag(args, "--strict")) continue;
                fs::path mw = mcpwiring::writeMcpConfig(mt, troot, thome);
                if (!mw.empty()) {
                    ++mcp_wired;
                    std::cout << "    [ok] mcp: " << mt.name << " -> "
                              << mt.configRelPath
                              << (mpresent ? "" : " (proactive)") << "\n";
                }
            }
            if (fs::exists(troot / ".gemini") || hasFlag(args, "--strict")) {
                if (geminihooks::wireGeminiHooks(troot / ".gemini" / "settings.json"))
                    std::cout << "    [ok] gemini hooks: SessionStart -> icmg session-inject\n";
            }
            std::cout << "  --all-tools: " << mcp_wired
                      << " MCP config(s) registered.\n\n";
        }
        if (tool != "claude-code" && !all_tools) {
            std::cout << "  --tool " << tool << ": auto-install not yet implemented (v1.21.x+).\n"
                      << "  Manual config locations (audited 2026-10):\n"
                      << "    cursor       .cursor/rules/icmg.mdc\n"
                      << "    windsurf     .windsurf/rules/ (.windsurfrules deprecated)\n"
                      << "    zed          AGENTS.md (also .rules)\n"
                      << "    codex        AGENTS.md\n"
                      << "    copilot      .github/copilot-instructions.md\n"
                      << "    opencode     AGENTS.md\n"
                      << "    gemini       GEMINI.md + .gemini/settings.json (mcpServers, hooks)\n"
                      << "    amp          AGENTS.md\n"
                      << "    cline        .clinerules/\n"
                      << "    antigravity  .agents/rules/ + AGENTS.md\n"
                      << "    roo          .roo/rules/   | kilo  .kilocode/rules/\n"
                      << "    junie        .junie/guidelines.md\n"
                      << "  Tip: `icmg init --all-tools` wires every detected host automatically.\n"
                      << "  Falling through to default Claude Code setup.\n\n";
        }

        // Global strict flag: ~/.icmg/strict.flag → enforce on every init/upgrade.
        if (!strict_read) {
            const char* home = std::getenv("HOME");
            if (!home) home = std::getenv("USERPROFILE");
            if (home) {
                fs::path flag = fs::path(home) / ".icmg" / "strict.flag";
                if (fs::exists(flag)) strict_read = true;
            }
        }

        fs::path root = fs::current_path();
        std::cout << "icmg init: " << root.string() << "\n";

        // T3: Cloud sync path detection — warn if .icmg/ would be synced.
        {
            std::string rstr = root.string();
            for (char& c : rstr) if (c == '\\') c = '/';
            std::string rl = rstr;
            for (char& c : rl) c = (char)std::tolower((unsigned char)c);
            static const char* cloud_markers[] = {
                "onedrive", "dropbox", "google drive", "googledrive",
                "icloud", "box sync", "boxsync", nullptr
            };
            for (auto** m = cloud_markers; *m; ++m) {
                if (rl.find(*m) != std::string::npos) {
                    std::cerr << "  [WARN] Project inside cloud-sync path (" << *m << ").\n"
                              << "         .icmg/data.db may corrupt under concurrent sync.\n"
                              << "         Move project out of sync folder or add .icmg to exclusions.\n";
                    break;
                }
            }
        }

        // T2: Set restrictive permissions on .icmg/ (owner-only, no group/world).
        {
            fs::path icmg_dir = root / ".icmg";
            if (fs::exists(icmg_dir)) {
                std::error_code ec;
#ifndef _WIN32
                fs::permissions(icmg_dir,
                    fs::perms::owner_all,
                    fs::perm_options::replace, ec);
                fs::path db = icmg_dir / "data.db";
                if (fs::exists(db))
                    fs::permissions(db,
                        fs::perms::owner_read | fs::perms::owner_write,
                        fs::perm_options::replace, ec);
#else
                // v1.20.4: icacls WITHOUT /T (was recursive — slow on .icmg
                // containing many WAL/mirror sidecars on large projects).
                // Permissions on parent dir suffice; children inherit on create.
                // /C continues on error; 5s cap to prevent stall on locked files.
                std::string p = icmg_dir.string();
                std::string cmd = "icacls \"" + p + "\" /inheritance:r /grant:r \"%USERNAME%\":F /C /Q";
                core::safeExecShell(cmd, true, 5000);
#endif
            }
        }

        // v1.20.5: ensure `jq` is on PATH — the generated PostToolUse hooks
        // pipe tool input through `jq` to extract fields cheaply (no extra
        // icmg.exe cold-spawn). If jq is missing the hooks would silently
        // no-op. On Windows we attempt a one-time download of jq.exe into
        // the icmg.exe install directory; on POSIX we print apt/brew/dnf
        // hints. Failure is non-fatal.
        ensureJq();

        int steps = 0;
        if (!no_hooks)    { steps += installHooks(root, force, strict_read); }
        if (!no_agents)   { steps += installAgents(root, force); }
        if (!no_embedder) { steps += installEmbedder(force); }

        if (!no_scan) {
            std::cout << "  graph scan: run `icmg graph scan` to populate symbol index\n";
            std::cout << "  embed:      run `icmg embed memory` (uses bundled ONNX runtime; Python sidecar fallback only if ONNX missing)\n";
        }

        // v0.42.0 T-18: auto-start rule-daemon if not already running.
        // v1.19.0: ping timeout 3s → 1s (PING IPC trivial).
        {
            auto ping = core::safeExecShell("icmg rule-eval --tool PING 2>/dev/null", false, 1000);
            if (ping.exit_code != 0) {
                auto r = core::safeExecShell("icmg rule-daemon start 2>&1", false, 5000);
                if (r.exit_code == 0) {
                    std::cout << "  rule-daemon: started\n";
                } else {
                    std::cout << "  rule-daemon: run `icmg rule-daemon start` to enable enforcement\n";
                }
            } else {
                std::cout << "  rule-daemon: already running\n";
            }
        }

        // v0.44.0 + v1.18.1 + v1.19.0 + v1.20.4: auto-import CLAUDE.md / plan
        // files / skill index.
        // v1.20.4: detached background fan-out — no longer blocks init.
        //   Reports from users that init was hanging ~1h on real projects
        //   pointed to icmg parallel spawning 3 cold-start child icmg.exe
        //   processes, each hit by Defender real-time scan on shared binary
        //   in multi-user installs. Detaching ensures init returns immediately;
        //   imports complete async and write into the same project DB.
        // Logs written to .icmg/init-imports.log for post-mortem.
        // Issue #279: imports are skippable (--no-import, used by update)
        // and never slim CLAUDE.md unless --slim is passed explicitly.
        const bool slim_import = initSlimRequested(args);
        if (initImportsEnabled(args))
#ifdef _WIN32
        {
            // v1.78.4: use CreateProcessA(bInheritHandles=FALSE) so grandchild
            // processes do NOT inherit our stdout/stderr pipe handles. The old
            // safeExecShell("start /B ...") approach caused init to hang 30+
            // minutes: grandchildren that inherited the pipe write handle kept
            // ReadFile blocked in safeExecShell until they exited.
            std::string log_path = (root / ".icmg" / "init-imports.log").string();
            std::string cmd_str =
                "cmd.exe /C \"set ICMG_NO_AUTOSPAWN=1 && "
                "(" + initImportChain(slim_import, " & ") + ")"
                " > \"\"" + log_path + "\"\" 2>&1\"";
            std::vector<char> cmdBuf(cmd_str.begin(), cmd_str.end());
            cmdBuf.push_back('\0');
            STARTUPINFOA si{}; si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            // bInheritHandles=FALSE: grandchildren get no inherited pipe handles.
            // v2.0.14: CREATE_NO_WINDOW ALONE (was DETACHED_PROCESS|CREATE_NO_WINDOW).
            // Combining the two left cmd.exe with NO console, so each grandchild
            // (icmg skill index / claudemd / plan -- console apps) allocated a FRESH
            // console window => visible popup flash on `init --force`. With
            // CREATE_NO_WINDOW alone cmd.exe gets a HIDDEN console the children inherit.
            if (icmg::core::createProcessUtf8(nullptr, cmdBuf.data(), nullptr, nullptr,
                               FALSE, CREATE_NO_WINDOW,
                               nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);
            }
            std::cout << "  imports:       claudemd / plan / skill running in background\n";
            std::cout << "                 (log: .icmg/init-imports.log)\n";
        }
#else
        {
            std::string log_path = (root / ".icmg" / "init-imports.log").string();
            std::string bg_cmd =
                "ICMG_NO_AUTOSPAWN=1 nohup sh -c '"
                + initImportChain(slim_import, "; ") +
                "' > \"" + log_path + "\" 2>&1 &";
            core::safeExecShell(bg_cmd, true, 3000);
            std::cout << "  imports:       claudemd / plan / skill running in background\n";
            std::cout << "                 (log: .icmg/init-imports.log)\n";
        }
#endif

        // v1.6.0: consolidate per-project schtasks into single icmg-service
        // iterator. cron_jobs table backs the tick loop in src/core/service_loop.cpp.
        // Sweep any legacy `icmg-{backup,maintain,mirror,sentinel,shadow-upgrade}-<hash>`
        // schtasks left over from earlier installs.
        {
            std::error_code _ec;
            std::string cwd = fs::current_path(_ec).string();
            int _swept = core::sweepLegacySchtasks();
            if (_swept > 0) {
                std::cout << "  cron:       swept " << _swept
                          << " legacy per-project schtasks\n";
            }
            core::CronStore cs(core::Config::instance().globalDbPath());
            if (!no_backup) {
                // v1.19.0: skip eager initial snapshot (was ≤30s).
                // First cron tick fires within 60m anyway; init now <1s here.
                cs.upsert(cwd, "backup snapshot --note auto-hourly", 60);
                std::cout << "  backup:     cron registered every 60m (initial snapshot deferred)\n";
            }
            if (!no_maintain) {
                std::cout << "  maintain:   registering 6h hygiene...\n";
                cs.upsert(cwd, "maintain run", 360);
                std::cout << "    OK: cron_jobs every 360m\n";
            }
            if (!no_mirror) {
                // v1.19.0: skip eager initial mirror sync (was ≤30s).
                // First cron tick fires within 15m anyway.
                cs.upsert(cwd, "mirror sync", 15);
                std::cout << "  mirror:     cron registered every 15m (initial sync deferred)\n";
            }
            if (!hasFlag(args, "--no-sentinel")) {
                std::cout << "  sentinel:   registering 15m watchdog...\n";
                cs.upsert(cwd, "sentinel run --quiet", 15);
                std::cout << "    OK: cron_jobs every 15m\n";
            }
            if (!hasFlag(args, "--no-auto-upgrade")) {
                std::cout << "  upgrade:    registering daily shadow check...\n";
                cs.upsert(cwd, "shadow-upgrade check", 1440);
                std::cout << "    OK: cron_jobs every 1440m\n";
            }
        }

        // v0.45.0: auto-add icmg.exe to Windows Defender exclusion list.
        // v1.20.4: skip if cache marker present — Add-MpPreference is slow
        // (~5-30s incl. PowerShell cold start) and the result is persistent
        // per-user. Cache marker at %USERPROFILE%\.icmg\defender-excluded.flag.
        // Non-fatal: skips silently if elevation unavailable.
#ifdef _WIN32
        {
            bool _defender_skip = false;
            const char* home = std::getenv("USERPROFILE");
            if (home && *home) {
                fs::path marker = fs::path(home) / ".icmg" / "defender-excluded.flag";
                if (fs::exists(marker)) {
                    std::cout << "  defender:   cached exclusion (skip; remove "
                              << marker.string() << " to re-apply)\n";
                    _defender_skip = true;
                }
            }
          if (!_defender_skip) {
            const std::string self_path = icmg::core::moduleFileNameUtf8();
            if (!self_path.empty()) {
                std::string exe = self_path;
                for (auto& c : exe) if (c == '\\') c = '/';
                std::string cl = "powershell.exe -NoProfile -NonInteractive -Command "
                                 "\"Add-MpPreference -ExclusionProcess '" + exe + "'\"";
                std::vector<char> cl_buf(cl.begin(), cl.end());
                cl_buf.push_back('\0');
                STARTUPINFOA si{}; si.cb = sizeof(si);
                PROCESS_INFORMATION pi{};
                if (icmg::core::createProcessUtf8(nullptr, cl_buf.data(), nullptr, nullptr,
                                   FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                    WaitForSingleObject(pi.hProcess, 5000);
                    DWORD ec = 1;
                    GetExitCodeProcess(pi.hProcess, &ec);
                    CloseHandle(pi.hProcess);
                    CloseHandle(pi.hThread);
                    if (ec == 0) {
                        std::cout << "  defender:   icmg.exe excluded (faster hook spawns)\n";
                        // v1.20.4: cache success so next init skips PowerShell.
                        const char* home2 = std::getenv("USERPROFILE");
                        if (home2 && *home2) {
                            std::error_code _ec_dir;
                            fs::create_directories(fs::path(home2) / ".icmg", _ec_dir);
                            std::ofstream m((fs::path(home2) / ".icmg" / "defender-excluded.flag").string());
                            m << "ok\n";
                        }
                    } else {
                        std::cout << "  defender:   exclusion needs elevation"
                                  << " — run `icmg init` as Administrator once to reduce Defender overhead\n";
                    }
                }
            }
          } // !_defender_skip
        }
#endif

        // M7-A: auto-register this project in global.db (best-effort, never fails init).
        try {
            auto& cfg = core::Config::instance();
            auto& gdb = core::GlobalDb::instance();
            std::string cwd_path;
            {
                std::error_code _ec;
                auto p = fs::current_path(_ec);
                if (!_ec) cwd_path = p.string();
                for (auto& ch : cwd_path) if (ch == '\\') ch = '/';
            }
            std::string proj_name = fs::path(cwd_path).filename().string();
            if (!cwd_path.empty() && !proj_name.empty() && !gdb.projectExists(proj_name)) {
                core::Project proj;
                proj.name = proj_name;
                proj.path = cwd_path;
                proj.db_path = cwd_path + "/.icmg/data.db";
                proj.description = "auto-registered by icmg init";
                gdb.addProject(proj);
                std::cout << "  project:    registered '"
                          << proj.name << "' in global registry\n";
            }
        } catch (...) {} // never block init

        std::cout << "\nDone. " << steps << " file(s) written.\n"
                  << "Restart your AI agent to pick up new hooks.\n";
        return 0;
    }

private:
    // #281: hook-refresh state (see hook_preserve.hpp).
    fs::path claude_dir_;
    std::map<std::string, std::string> hook_manifest_;
    // #309: hooks git tracks under <root>/.claude (paths relative to .claude)
    // + the --keep-hooks / ICMG_KEEP_HOOKS=1 opt-out. Either one keeps a
    // differing hook that has no manifest record instead of replacing it.
    std::set<std::string> git_tracked_hooks_;
    bool keep_hooks_ = false;
    bool overwrite_hooks_ = false;

    // v1.20.5: ensure jq is on PATH. PostToolUse hooks use jq inline for
    // cheap JSON extraction. On Windows attempt download of the official
    // standalone jq.exe into icmg.exe's install dir (which is already on
    // PATH for users who invoke icmg from CMD). On POSIX print install
    // hints — auto-install across distros is out of scope.
    void ensureJq() {
        // Probe presence.
        auto probe = core::safeExecShell("jq --version 2>&1", true, 3000);
        if (probe.exit_code == 0) {
            std::cout << "  jq:         present (" << probe.out.substr(0, 12) << ")\n";
            return;
        }

#ifdef _WIN32
        // Locate icmg.exe install dir; download jq.exe sibling.
        const std::string self_path = icmg::core::moduleFileNameUtf8();
        if (self_path.empty()) {
            std::cout << "  jq:         not found (could not locate install dir)\n";
            return;
        }
        std::string sp = self_path;
        size_t last_sep = sp.find_last_of("\\/");
        if (last_sep == std::string::npos) {
            std::cout << "  jq:         not found (install dir unresolved)\n";
            return;
        }
        std::string install_dir = sp.substr(0, last_sep);
        fs::path jq_target = fs::path(install_dir) / "jq.exe";
        if (fs::exists(jq_target)) {
            std::cout << "  jq:         present in install dir\n";
            return;
        }

        std::cout << "  jq:         not found — downloading official jq-windows-amd64.exe...\n";
        // Official release URL (stable). 6.5MB; SHA verified by GitHub.
        const std::string url =
            "https://github.com/jqlang/jq/releases/download/jq-1.7.1/jq-windows-amd64.exe";
        std::string tmp_path = (fs::temp_directory_path() / "jq-icmg-download.exe").string();
        std::string curl_cmd =
            std::string(core::curlBin()) + " -fsSL --max-time 60 -o \"" + tmp_path + "\" \"" + url + "\"";
        auto dl = core::safeExecShell(curl_cmd, true, 65000);
        if (dl.exit_code != 0 || !fs::exists(tmp_path)) {
            std::cout << "  jq:         download failed — install manually from "
                      << "https://jqlang.org/download/ (place jq.exe in " << install_dir << ")\n";
            return;
        }
        std::error_code ec;
        fs::rename(tmp_path, jq_target, ec);
        if (ec) {
            fs::copy_file(tmp_path, jq_target,
                          fs::copy_options::overwrite_existing, ec);
            if (ec) {
                std::cout << "  jq:         download ok but install failed ("
                          << ec.message() << "); copy " << tmp_path
                          << " → " << jq_target.string() << " manually\n";
                return;
            }
        }
        std::cout << "  jq:         installed at " << jq_target.string() << "\n";
#else
        std::cout << "  jq:         not found — install with one of:\n"
                  << "                Ubuntu/Debian:  sudo apt install -y jq\n"
                  << "                Fedora/RHEL:    sudo dnf install -y jq\n"
                  << "                Arch:           sudo pacman -S jq\n"
                  << "                macOS:          brew install jq\n";
#endif
    }

    int installHooks(const fs::path& root, bool force, bool strict_read = false) {
        int n = 0;
        fs::create_directories(root / ".claude" / "hooks");

        // Drop hook scripts -- upgrade pristine hooks so stale/buggy ones get
        // fixed (e.g. old versions with & background that caused WAL 65GB
        // growth), but KEEP hooks the user edited (#281): writeFile() checks
        // each file against the hash recorded in .claude/.icmg-hook-manifest.json.
        claude_dir_ = root / ".claude";
        hook_manifest_ = loadHookManifest(claude_dir_);
        git_tracked_hooks_.clear();
        {
            // #309: a git-tracked hook is curated by the repo; never clobber it
            // just because icmg has no manifest record for it yet.
            auto gr = core::safeExec({"git", "-C", claude_dir_.string(), "ls-files", "--", "."},
                                     false, 5000);
            if (gr.exit_code == 0) git_tracked_hooks_ = parseGitLsFiles(gr.out);
        }
        n += writeFile(root / ".claude" / "hooks" / "icmg-bash-rewrite.sh", BASH_REWRITE_SH, true);
        n += writeFile(root / ".claude" / "hooks" / "icmg-shrink-read.sh", SHRINK_READ_SH, true);
        // Phase 45 T3: cap-output PostToolUse hook (auto-shrink Bash >50KB).
        n += writeFile(root / ".claude" / "hooks" / "icmg-cap-output.sh", CAP_OUTPUT_SH, true);
        // v1.31.0 A0: PreCompact .py no longer written. settings.json
        // calls `icmg hook precompact` C++ handler directly (v0.54.0+).
        {
            fs::path stale_py = root / ".claude" / "hooks" / "icmg-precompact-snapshot.py";
            std::error_code _rmec;
            if (fs::exists(stale_py, _rmec)) {
                fs::remove(stale_py, _rmec);
                std::cout << "  cleanup: removed stale icmg-precompact-snapshot.py\n";
            }
        }
        // Strip the stale python PreCompact hook ENTRY from settings.json
        // (script-file form the python3 -c SessionStart sanitizer never matched);
        // native `icmg hook precompact` covers it. The dead entry spammed
        // `python3: command not found` on every compaction on python-less hosts.
        {
            fs::path ps = root / ".claude" / "settings.json";
            std::error_code _psec;
            if (fs::exists(ps, _psec)) {
                try {
                    std::ifstream sf(ps);
                    std::string sbody((std::istreambuf_iterator<char>(sf)), std::istreambuf_iterator<char>());
                    sf.close();
                    nlohmann::json scfg = nlohmann::json::parse(sbody, nullptr, false);
                    if (!scfg.is_discarded()) {
                        int rmN = core::removeStaleSnapshotHooks(scfg);
                        bool sl = core::ensureStatusLine(scfg, "icmg statusline");
                        if (rmN > 0 || sl) {
                            std::ofstream so(ps); so << ::icmg::core::safeDump(scfg, 2) << "\n";
                            if (rmN > 0) std::cout << "  cleanup: dropped " << rmN << " stale python precompact hook entry(ies)\n";
                            if (sl)      std::cout << "  + statusLine: icmg statusline (context budget in CC status bar)\n";
                        }
                    }
                } catch (...) { /* best-effort */ }
            }
        }
        // IDE terminal: disable file-link validation so VSCode/Cursor don't
        // probe drive-letter tokens (e.g. "b:/...") printed in tool output -- a
        // dead/disconnected B: drive raises a modal "cannot find the drive"
        // popup on every probe. Opt-out: ICMG_NO_IDE_LINKFIX. Never clobbers an
        // existing user value. See known-issue #33001.
        if (!std::getenv("ICMG_NO_IDE_LINKFIX")) {
            try {
                fs::path vsdir = root / ".vscode";
                fs::path vs    = vsdir / "settings.json";
                std::error_code _vsec;
                nlohmann::json vcfg = nlohmann::json::object();
                bool ok = true;
                if (fs::exists(vs, _vsec)) {
                    std::ifstream vf(vs);
                    std::string vbody((std::istreambuf_iterator<char>(vf)), std::istreambuf_iterator<char>());
                    vf.close();
                    vcfg = nlohmann::json::parse(vbody, nullptr, false);
                    if (vcfg.is_discarded()) ok = false;  // malformed user file -- leave it alone
                }
                if (ok && core::ensureTerminalFileLinksOff(vcfg)) {
                    fs::create_directories(vsdir, _vsec);
                    std::ofstream vo(vs); vo << ::icmg::core::safeDump(vcfg, 2) << "\n";
                    std::cout << "  + .vscode/settings.json enableFileLinks=off (stops B:/ drive-link popup; opt-out ICMG_NO_IDE_LINKFIX)\n";
                }
            } catch (...) { /* best-effort */ }
        }
        // v1.78.1: caveman -> sayless migration. Auto-rename old flag files
        // + remove stale caveman hook script (idempotent; no-op if nothing to do).
        {
            int migrated_proj = migrateCavemanToSayless(fs::current_path());
            const char* h_mig = std::getenv("HOME");
            if (!h_mig) h_mig = std::getenv("USERPROFILE");
            int migrated_global = h_mig ? migrateCavemanToSayless(fs::path(h_mig)) : 0;
            if (migrated_proj + migrated_global > 0) {
                std::cout << "  cleanup: migrated caveman flag(s) -> sayless ("
                          << (migrated_proj + migrated_global) << " file(s))\n";
            }
            std::error_code _rmec;
            fs::path stale_hook = root / ".claude" / "hooks" / "icmg-caveman-prompt.sh";
            if (fs::exists(stale_hook)) {
                fs::remove(stale_hook, _rmec);
                std::cout << "  cleanup: removed stale icmg-caveman-prompt.sh (renamed to sayless)\n";
            }
        }
        n += writeFile(root / ".claude" / "hooks" / "icmg-sayless-prompt.sh", SAYLESS_PROMPT_SH, true);
        // Auto-enable sayless ultra on init if flag absent (never overwrite existing level).
        {
            const char* h2 = std::getenv("HOME");
            if (!h2) h2 = std::getenv("USERPROFILE");
            if (h2) {
                fs::path cflag = fs::path(h2) / ".icmg" / "sayless.flag";
                if (!fs::exists(cflag)) {
                    fs::create_directories(cflag.parent_path());
                    std::ofstream ofs(cflag);
                    ofs << "ultra\n";
                    std::cout << "  sayless:    ultra mode enabled (~/.icmg/sayless.flag)\n";
                }
            }
        }
        // Phase 71: UserPromptSubmit auto-recall + suggest compress.
        n += writeFile(root / ".claude" / "hooks" / "icmg-prompt-recall.sh", PROMPT_RECALL_SH, true);
        n += writeFile(root / ".claude" / "hooks" / "icmg-persona-inject.sh", PERSONA_INJECT_SH, true);
        n += writeFile(root / ".claude" / "hooks" / "icmg-icmg-first.sh", ICMG_FIRST_SH, true);  // v1.69.0
        // v1.55.0 G1: advisor proactive hint hook.
        n += writeFile(root / ".claude" / "hooks" / "icmg-advisor.sh", ADVISOR_SH, true);
        // v1.47.0: local-route hook (prefix-based casual chat to local LLM).
        n += writeFile(root / ".claude" / "hooks" / "icmg-local-route.sh", LOCAL_ROUTE_SH, true);
        // Stop hook: wflog reminder on session end when git has changes.
        n += writeFile(root / ".claude" / "hooks" / "icmg-wflog-stop.sh", WFLOG_STOP_SH, true);
        // v0.42.0: context graph injection hooks.
        n += writeFile(root / ".claude" / "hooks" / "icmg-context-session.sh", CONTEXT_SESSION_SH, true);
        n += writeFile(root / ".claude" / "hooks" / "icmg-context-prompt.sh",  CONTEXT_PROMPT_SH,  true);
        n += writeFile(root / ".claude" / "hooks" / "icmg-mcp-filter.sh", MCP_FILTER_SH, true);
        n += writeFile(root / ".claude" / "hooks" / "icmg-edit-expand.sh", EDIT_DIFF_EXPAND_SH, true);
        // #1084: wake-up briefing on SessionStart.
        n += writeFile(root / ".claude" / "hooks" / "icmg-wakeup-session.sh", WAKEUP_SESSION_SH, true);
        // v1.73.0: post-compaction memory/rules re-anchor.
        n += writeFile(root / ".claude" / "hooks" / "icmg-postcompact-memory.sh", POSTCOMPACT_MEMORY_SH, true);
        // v2.11.0: covenant + task deterministic inject.
        n += writeFile(root / ".claude" / "hooks" / "icmg-covenant-task-session.sh", COVENANT_TASK_SESSION_SH, true);
        // v0.42.0: rule enforcement hook.
        n += writeFile(root / ".claude" / "hooks" / "icmg-rule-enforce.sh", RULE_ENFORCE_SH, true);
        n += writeFile(root / ".claude" / "hooks" / "icmg-presence-heartbeat.sh", PRESENCE_HEARTBEAT_SH, true);  // me-everywhere
        // v1.19.2: git-leash + graph-update shim. settings.local.json wires both.
        n += writeFile(root / ".claude" / "hooks" / "icmg-git-leash.sh",    GIT_LEASH_SH,    true);
        // v1.25.0 (W1): compressed-write rule injector — zero-cost when flag absent.
        n += writeFile(root / ".claude" / "hooks" / "icmg-compressed-write.sh",
                       COMPRESSED_WRITE_RULE_SH, true);
        n += writeFile(root / ".claude" / "hooks" / "icmg-graph-update.sh", GRAPH_UPDATE_SH, true);
        // v2.4.3: grep-hook.js — PreToolUse:Grep interceptor (graph search + icmg grep).
        // Written to .claude/ (not hooks/) so `node .claude/grep-hook.js` resolves from cwd.
        n += writeFile(root / ".claude" / "grep-hook.js", GREP_HOOK_JS, true);
        // #281: persist what we wrote (last hook file above) so the next
        // refresh can tell a pristine hook from a locally edited one.
        if (!saveHookManifest(claude_dir_, hook_manifest_))
            std::cerr << "  ! cannot write .claude/" << kHookManifestName << "\n";

        // Ensure .claude/settings.json has PreToolUse:Grep entry for grep-hook.js.
        // Create from scratch if absent; merge/deduplicate if already present.
        {
            fs::path gsPath = root / ".claude" / "settings.json";
            std::error_code _gsec;
            nlohmann::json gsCfg = nlohmann::json::object();
            if (fs::exists(gsPath, _gsec)) {
                try {
                    std::ifstream gsf(gsPath);
                    std::string gsBody((std::istreambuf_iterator<char>(gsf)),
                                       std::istreambuf_iterator<char>());
                    gsf.close();
                    nlohmann::json parsed = nlohmann::json::parse(gsBody, nullptr, false);
                    if (!parsed.is_discarded()) gsCfg = std::move(parsed);
                } catch (...) {}
            }
            if (!gsCfg.contains("hooks") || !gsCfg["hooks"].is_object())
                gsCfg["hooks"] = nlohmann::json::object();
            auto& hooks = gsCfg["hooks"];
            if (!hooks.contains("PreToolUse") || !hooks["PreToolUse"].is_array())
                hooks["PreToolUse"] = nlohmann::json::array();
            auto& ptu = hooks["PreToolUse"];
            // Check whether a Grep entry with grep-hook.js already exists.
            bool found = false;
            for (auto& entry : ptu) {
                if (entry.contains("matcher") && entry["matcher"] == "Grep") {
                    // Ensure the grep-hook.js command is present in hooks array.
                    bool cmdFound = false;
                    if (entry.contains("hooks") && entry["hooks"].is_array()) {
                        for (auto& h : entry["hooks"]) {
                            if (h.contains("command") &&
                                h["command"].get<std::string>().find("grep-hook.js") != std::string::npos) {
                                cmdFound = true; break;
                            }
                        }
                    }
                    if (!cmdFound) {
                        if (!entry.contains("hooks") || !entry["hooks"].is_array())
                            entry["hooks"] = nlohmann::json::array();
                        entry["hooks"].push_back({
                            {"type",    "command"},
                            {"command", "node .claude/grep-hook.js"},
                            {"shell",   "bash"}
                        });
                    }
                    found = true; break;
                }
            }
            if (!found) {
                ptu.push_back({
                    {"matcher", "Grep"},
                    {"hooks", nlohmann::json::array({{
                        {"type",    "command"},
                        {"command", "node .claude/grep-hook.js"},
                        {"shell",   "bash"}
                    }})}
                });
            }
            try {
                std::ofstream gsOut(gsPath);
                gsOut << ::icmg::core::safeDump(gsCfg, 2) << "\n";
                std::cout << "  + .claude/settings.json: PreToolUse:Grep hook (grep-hook.js)\n";
            } catch (...) { /* best-effort */ }
        }

#ifndef _WIN32
        // chmod +x on POSIX
        for (auto* f : {"icmg-bash-rewrite.sh", "icmg-shrink-read.sh"}) {
            std::string p = (root / ".claude" / "hooks" / f).string();
            std::error_code ec;
            fs::permissions(p, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
                            fs::perm_options::add, ec);
        }
#endif

        // Merge into settings.local.json.
        fs::path sp = root / ".claude" / "settings.local.json";
        json cfg;
        if (fs::exists(sp)) {
            try { std::ifstream f(sp); f >> cfg; } catch (...) { cfg = json::object(); }
        } else {
            cfg = json::object();
        }
        if (!cfg.contains("hooks")) cfg["hooks"] = json::object();
        // v1.20.5: drop `icmg shield --` wrapper around hook scripts. shield
        // cold-spawned an extra icmg.exe per tool invocation, which on first
        // launch piled onto the 60s subprocess-init budget (Defender scan
        // every spawn). Hooks run as plain `bash <script>` now; the scripts
        // themselves invoke icmg lazily and exit fast on missing dependency.
        json pre_array = json::array({
            {
                // v1.26.0: matcher widened "Bash" → "Bash|PowerShell". AI was
                // bypassing icmg-first + bash-rewrite + RAW=1 nag by routing
                // commands through PowerShell tool, which previously matched
                // ZERO PreToolUse entries. The leash script already inspects
                // $TOOL var ("Bash"|"PowerShell") so no code change needed —
                // only matcher widen here. bash-rewrite checks pattern after
                // strip leading $env: prefix on PS6 commands.
                {"matcher", "Bash|PowerShell"},
                {"hooks",   json::array({
                    // v1.21.9: wrap every test+exec one-liner in `bash -c`. Some
                    // Claude Code hook runners exec the command directly (without
                    // an implicit `sh -c`), and on those `[ -f X ]` becomes a
                    // call to `/usr/bin/[` binary with the rest of the string as
                    // a single argv — yielding `cannot execute binary file`.
                    // The bash -c wrapper guarantees shell parsing on every host.
                    {{"type", "command"},
                     {"timeout", 10},
                     {"command",
                        std::string("bash -c '[ -f .claude/hooks/icmg-git-leash.sh ] && bash .claude/hooks/icmg-git-leash.sh || exit 0'")}},
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command",
                        std::string("bash -c '[ -f .claude/hooks/icmg-bash-rewrite.sh ] && ") +
                        (strict_read ? "ICMG_STRICT_BASH=1 " : "") +
                        "bash .claude/hooks/icmg-bash-rewrite.sh || exit 0'"}}
                })}
            },
            {
                {"matcher", "Write"},
                {"hooks",   json::array({
                    {{"type", "command"},
                     {"timeout", 10},
                     {"command",
                        std::string("bash -c '[ -f .claude/hooks/icmg-git-leash.sh ] && bash .claude/hooks/icmg-git-leash.sh || exit 0'")}},
                    // v1.25.0 (W1): compressed-write rule injector. Zero-cost when
                    // ~/.icmg/write-mode.flag absent (default).
                    {{"type", "command"},
                     {"timeout", 3},
                     {"command",
                        std::string("bash -c '[ -f .claude/hooks/icmg-compressed-write.sh ] && bash .claude/hooks/icmg-compressed-write.sh || exit 0'")}}
                })}
            },
            {
                {"matcher", "Edit|Write"},
                {"hooks",   json::array({
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command",
                        "command -v icmg >/dev/null 2>&1 || exit 0; icmg recall-gate check 2>/dev/null || exit 0"}}
                })}
            },
            // v2.8.1: PreToolUse:Edit old_string validator.
            // Checks old_string exists in file BEFORE edit engine runs.
            // On mismatch: emits closest-match hint so agent fixes in same turn.
            {
                {"matcher", "Edit"},
                {"hooks",   json::array({
                    {{"type", "command"},
                     {"timeout", 8},
                     {"command",
                        "bash -c '[ -f .claude/hooks/icmg-edit-expand.sh ] && bash .claude/hooks/icmg-edit-expand.sh || exit 0'"}}
                })}
            },
            {
                {"matcher", "Read|Glob|Grep"},
                {"hooks",   json::array({
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command",
                        "bash -c '[ -f .claude/hooks/icmg-rule-enforce.sh ] && bash .claude/hooks/icmg-rule-enforce.sh || exit 0'"}}
                })}
            },
            {
                {"matcher", "Read"},
                {"hooks",   json::array({
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command",
                        std::string("bash -c '[ -f .claude/hooks/icmg-shrink-read.sh ] && ") +
                        "ICMG_READ_LIMIT=30 ICMG_SHRINK_THRESHOLD=0 " +
                        (strict_read ? "ICMG_SHRINK_STRICT=1 " : "") +
                        "bash .claude/hooks/icmg-shrink-read.sh || exit 0'"}}
                })}
            },
            // v2.0.13: PreToolUse MCP browser-automation deny (audit mode).
            {
                {"matcher", "mcp__.*"},
                {"hooks",   json::array({
                    {{"type", "command"},
                     {"timeout", 4},
                     {"command",
                        "bash -c 'command -v icmg >/dev/null 2>&1 && icmg hook pretooluse || exit 0'"}}
                })}
            },
            // v2.8.1: PreToolUse:Write anti-dup recall.
            // When creating a NEW .cpp/.hpp file, run `icmg suggest <basename>`
            // and surface similar existing commands so the agent checks before
            // building a parallel implementation (CLAUDE.md anti-dup rule).
            {
                {"matcher", "Write"},
                {"hooks",   json::array({
                    {{"type", "command"},
                     {"timeout", 6},
                     {"command",
                        "INPUT=$(cat); "
                        "FILE=$(printf '%s' \"$INPUT\" | icmg hookio get tool_input.file_path 2>/dev/null); "
                        // [.] not \\. : Claude Code runs hooks with Git Bash
                        // backslash rules, where '\\.' never matched a .cpp.
                        "printf '%s' \"$FILE\" | grep -qE '[.](cpp|hpp|h)$' || exit 0; "
                        "[ -f \"$FILE\" ] && exit 0; "
                        "BASE=$(basename \"${FILE%.*}\"); "
                        "HINT=$(icmg suggest \"$BASE\" 2>/dev/null | head -6); "
                        "[ -z \"$HINT\" ] && exit 0; "
                        "printf '%s' \"ANTI-DUP: Creating $FILE. Similar existing: $HINT -- verify anti-dup rule.\" | icmg hookio emit PreToolUse --ctx-stdin"}}
                })}
            }
        });
        // Phase 56 T1: WebFetch redirect to `icmg fetch` (cache + reduce → 70-90% off).
        // Strict mode hard-denies; soft mode emits suggestion but allows.
        if (strict_read) {
            pre_array.push_back({
                {"matcher", "WebFetch"},
                {"hooks", json::array({
                    {{"type", "command"}, {"command",
                        "INPUT=$(cat); URL=$(printf '%s' \"$INPUT\" | icmg hookio get tool_input.url 2>/dev/null); "
                        "[ -z \"$URL\" ] && exit 0; "
                        "HOMED=\"${USERPROFILE:-${HOME:-/tmp}}\"; mkdir -p \"$HOMED/.icmg\" 2>/dev/null; "
                        "printf '{\"ts\":%s,\"hook\":\"webfetch-strict\",\"target\":%s,\"reason\":\"WebFetch denied\"}\\n' \"$(date +%s)\" \"$(printf '%s' \"$URL\" | icmg hookio escape)\" >> \"$HOMED/.icmg/strict-denials.jsonl\" 2>/dev/null || true; "
                        "icmg hookio emit PreToolUse --deny \"STRICT mode: use `icmg fetch $URL` (cached + reduced, 70-90% token saving). Bypass: icmg strict off.\"; "
                        "exit 2"}}
                })}
            });
        }
        // (PreToolUse assigned later after Phase 70 Edit hook appended.)
        // Phase 45 T3: PostToolUse:Bash — auto-shrink huge outputs (>8KB).
        // Phase 67 T4: PostToolUse:Edit — capture user fixes to AI-emitted code.
        // Phase 70: PostToolUse:Glob/Grep/WebFetch + universal cap for any
        // tool result >8KB. Coverage extension targeting outside-icmg waste.
        cfg["hooks"]["PostToolUse"] = json::array({
            {
                {"matcher", "Bash|PowerShell"},
                {"hooks", json::array({
                    // v1.21.9: bash -c wrapper (see PreToolUse comment above).
                    {{"type", "command"},
                     {"command", "bash -c '[ -f .claude/hooks/icmg-cap-output.sh ] && (command -v icmg >/dev/null 2>&1 && icmg shield -- bash .claude/hooks/icmg-cap-output.sh) || bash .claude/hooks/icmg-cap-output.sh || exit 0'"}}
                })}
            },
            {
                {"matcher", "Edit"},
                {"hooks", json::array({
                    {{"type", "command"},
                     {"command", "icmg correction capture 2>/dev/null || true"}}
                })}
            },
            // Phase 70: Glob/Grep cap — both produce path/line lists that
            // accumulate fast. Cap to top 50 entries.
            {
                {"matcher", "Glob|Grep"},
                {"hooks", json::array({
                    {{"type", "command"},
                     {"command",
                      "INPUT=$(cat); "
                      "OUT=$(printf '%s' \"$INPUT\" | icmg hookio get tool_response.output 2>/dev/null); [ -z \"$OUT\" ] && OUT=$(printf '%s' \"$INPUT\" | icmg hookio get tool_response.content 2>/dev/null); "
                      "LINES=$(printf '%s' \"$OUT\" | wc -l); "
                      "[ \"$LINES\" -lt 50 ] && exit 0; "
                      "HEAD=$(printf '%s' \"$OUT\" | head -50); "
                      "MSG=$(printf '%s\\n... [%d total entries; first 50 shown — refine query for fewer] ...\\n' \"$HEAD\" \"$LINES\"); "
                      "printf '%s' \"$MSG\" | icmg hookio emit PostToolUse --ctx-stdin"}}
                })}
            },
            // Phase 70: WebFetch result cap — even after icmg fetch reduce,
            // direct WebFetch can return large pages. Cap to 4KB.
            {
                {"matcher", "WebFetch"},
                {"hooks", json::array({
                    {{"type", "command"},
                     {"command",
                      "INPUT=$(cat); "
                      "OUT=$(printf '%s' \"$INPUT\" | icmg hookio get tool_response.content 2>/dev/null); [ -z \"$OUT\" ] && OUT=$(printf '%s' \"$INPUT\" | icmg hookio get tool_response.output 2>/dev/null); "
                      "SZ=${#OUT}; "
                      "[ \"$SZ\" -lt 4096 ] && exit 0; "
                      "HEAD=$(printf '%s' \"$OUT\" | head -c 4000); "
                      "MSG=$(printf '%s\\n... [WebFetch capped from %d to 4KB; use icmg fetch for cached + reduced] ...\\n' \"$HEAD\" \"$SZ\"); "
                      "printf '%s' \"$MSG\" | icmg hookio emit PostToolUse --ctx-stdin"}}
                })}
            },
            // Phase 82 T2: PostToolUse:Read — graph-aware auto-reroute.
            // If file in graph: emit icmg context (structured, ~80% cut).
            // Fallback: icmg shrink. Threshold 4KB (ICMG_READ_THRESHOLD env).
            {
                {"matcher", "Read"},
                {"hooks", json::array({
                    {{"type", "command"},
                     {"command",
                      "INPUT=$(cat); "
                      "FILE=$(printf '%s' \"$INPUT\" | icmg hookio get tool_input.file_path 2>/dev/null); "
                      "OUT=$(printf '%s' \"$INPUT\" | icmg hookio get tool_response.content 2>/dev/null); [ -z \"$OUT\" ] && OUT=$(printf '%s' \"$INPUT\" | icmg hookio get tool_response.output 2>/dev/null); "
                      "SZ=${#OUT}; "
                      "THRESH=${ICMG_READ_THRESHOLD:-4096}; "
                      "[ \"$SZ\" -lt \"$THRESH\" ] && exit 0; "
                      "command -v icmg >/dev/null 2>&1 || exit 0; "
                      "if [ -n \"$FILE\" ] && [ -f \"$FILE\" ]; then "
                      "  CTX=$(icmg context \"$FILE\" --max-bytes 3000 2>/dev/null); "
                      "  if [ -n \"$CTX\" ]; then "
                      "    MSG=$(printf '[Read auto-rerouted to icmg context (%dB → structured)]\\n%s\\nHint: use `icmg context %s` directly.' \"$SZ\" \"$CTX\" \"$FILE\"); "
                      "    printf '%s' \"$MSG\" | icmg hookio emit PostToolUse --ctx-stdin; "
                      "    exit 0; "
                      "  fi; "
                      "fi; "
                      "SHRUNK=$(printf '%s' \"$OUT\" | icmg shrink --threshold 0 2>/dev/null); "
                      "[ -z \"$SHRUNK\" ] && exit 0; "
                      "OZ=${#OUT}; SZ2=${#SHRUNK}; "
                      "[ \"$SZ2\" -ge \"$OZ\" ] && exit 0; "
                      "MSG=$(printf 'Read output shrunk (%dB → %dB). Use `icmg context %s` for structured output.\\n%s' \"$OZ\" \"$SZ2\" \"$FILE\" \"$SHRUNK\"); "
                      "printf '%s' \"$MSG\" | icmg hookio emit PostToolUse --ctx-stdin"}}
                })}
            },
            // v1.4.0 Task 3 + v1.19.2: PostToolUse:Edit|Write auto graph-update + memory draft.
            // v1.19.2: route via icmg-graph-update.sh shim (settings.local.json
            // visibility) which delegates to in-process posttooluse-edit handler.
            {
                {"matcher", "Edit|Write"},
                {"hooks", json::array({
                    {{"type", "command"},
                     {"timeout", 30},
                     {"async", true},
                     // v1.22.1: bash -c wrap (same fix as v1.21.9 for other entries).
                     {"command",
                      "bash -c '[ -f .claude/hooks/icmg-graph-update.sh ] && bash .claude/hooks/icmg-graph-update.sh || (command -v icmg >/dev/null 2>&1 && echo \"$(cat)\" | icmg hook posttooluse-edit 2>/dev/null || true)'"}}
                })}
            },
            // v2.8.1: PostToolUse:Bash auto-explain on build/compile error patterns.
            // Fires when output contains MSVC/GCC/linker error codes -> icmg explain
            // injects known-issue hint. Async, zero cost when no error matches.
            {
                {"matcher", "Bash"},
                {"hooks", json::array({
                    {{"type", "command"},
                     {"timeout", 8},
                     {"async", true},
                     {"command",
                        "INPUT=$(cat); "
                        "OUT=$(printf '%s' \"$INPUT\" | icmg hookio get tool_response.output 2>/dev/null); "
                        "printf '%s' \"$OUT\" | grep -qE 'error C[0-9]{4}|LNK[0-9]{4}|Cannot find source|unresolved external|FAILED:|fatal error' || exit 0; "
                        "PAT=$(printf '%s' \"$OUT\" | grep -oE '(error C[0-9]+|LNK[0-9]+|Cannot find source file|unresolved external symbol)[^[:space:]]*' | head -1); "
                        "[ -z \"$PAT\" ] && exit 0; "
                        "HINT=$(icmg explain \"$PAT\" 2>/dev/null | head -8); "
                        "[ -z \"$HINT\" ] && exit 0; "
                        "printf '%s' \"AUTO-EXPLAIN ($PAT):\\n$HINT\" | icmg hookio emit PostToolUse --ctx-stdin"}}
                })}
            }
        });
        cfg["hooks"]["PreToolUse"] = pre_array;

        // Phase 51 T2: SessionStart sayless directive.
        // v0.42.0: also inject hot context_nodes at session start.
        // v1.20.5: revert to script-based SessionStart entries (user-confirmed
        // working). Combined `icmg session-inject` had been triggering the
        // first-launch "Subprocess initialization did not complete within
        // 60000ms" cascade on cold icmg.exe spawn. Script invocations exit
        // fast when scripts are missing (`|| exit 0` tail) and the warm-up
        // daemon/scan lines that previously sat here are dropped — they were
        // contributing to the same cold-spawn budget hit on first launch.
        cfg["hooks"]["SessionStart"] = json::array({
            {
                // v1.22.1: bash -c wrap on all SessionStart entries.
                {"hooks", json::array({
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command", "bash -c '[ -f .claude/hooks/icmg-sayless-prompt.sh ] && bash .claude/hooks/icmg-sayless-prompt.sh || exit 0'"}},
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command", "bash -c '[ -f .claude/hooks/icmg-context-session.sh ] && bash .claude/hooks/icmg-context-session.sh || exit 0'"}},
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command", "bash -c '[ -f .claude/hooks/icmg-wakeup-session.sh ] && bash .claude/hooks/icmg-wakeup-session.sh || exit 0'"}},
                    {{"type", "command"},
                     {"timeout", 12},
                     {"command", "bash -c '[ -f .claude/hooks/icmg-postcompact-memory.sh ] && bash .claude/hooks/icmg-postcompact-memory.sh || exit 0'"}},
                    // v2.11.0: covenant + task deterministic inject.
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command", "bash -c '[ -f .claude/hooks/icmg-covenant-task-session.sh ] && bash .claude/hooks/icmg-covenant-task-session.sh || exit 0'"}}
                })}
            }
        });

        // v1.5.3: UserPromptSubmit goes pure icmg.exe — drops bash + jq + daemon
        // IPC dance (icmg-prompt-recall.sh) that was spawning Win32 children
        // outside icmg.exe SetErrorMode coverage, causing the recurring B:/ popup
        // when transitive lookups hit MSYS path-translated drives.
        // v1.20.5: revert to script-based UserPromptSubmit. `exec icmg hook
        // userprompt` from the previous generator cold-spawned icmg.exe on
        // every prompt — exhausted Claude Code's 60s init budget on first
        // launch with cold Defender scan. Script invocation lets the rule
        // be evaluated lazily inside the script (which also exits fast).
        cfg["hooks"]["UserPromptSubmit"] = json::array({
            {
                // v1.22.1: bash -c wrap on UserPromptSubmit entry.
                {"hooks", json::array({
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command", "bash -c '[ -f .claude/hooks/icmg-prompt-recall.sh ] && bash .claude/hooks/icmg-prompt-recall.sh || exit 0'"}},
                     {{"type", "command"},
                      {"timeout", 5},
                      {"command", "command -v icmg >/dev/null 2>&1 || exit 0; M=$(icmg mode get 2>/dev/null); [ -z \"$M\" ] && exit 0; printf 'MODE: %s' \"$M\" | icmg hookio emit UserPromptSubmit --ctx-stdin"}},
                     {{"type", "command"},
                      {"timeout", 5},
                      {"command", "command -v icmg >/dev/null 2>&1 || exit 0; H=$(icmg suggest --hook 2>/dev/null); [ -z \"$H\" ] && exit 0; printf '%s' \"$H\" | icmg hookio emit UserPromptSubmit --ctx-stdin"}}
                })}
            },
            {
                // v1.43.0 Phase 1: persona injection (per-user system prompt prefix).
                {"hooks", json::array({
                    {{"type", "command"},
                     {"timeout", 3},
                     {"command", "bash -c '[ -f .claude/hooks/icmg-persona-inject.sh ] && bash .claude/hooks/icmg-persona-inject.sh || exit 0'"}},
                    // v1.55.0 G1: advisor proactive hint.
                    {{"type", "command"},
                     {"timeout", 3},
                     {"command", "bash -c '[ -f .claude/hooks/icmg-advisor.sh ] && bash .claude/hooks/icmg-advisor.sh || exit 0'"}},
                      {{"type", "command"},
                       {"timeout", 3},
                       {"command", "bash -c '[ -f .claude/hooks/icmg-icmg-first.sh ] && bash .claude/hooks/icmg-icmg-first.sh || exit 0'"}}
                })}
            },
            {
                // v1.47.0: local-route (prefix-based casual chat to local LLM).
                {"hooks", json::array({
                    {{"type", "command"},
                     {"timeout", 30},  // LLM cold-load can take seconds.
                     {"command", "bash -c '[ -f .claude/hooks/icmg-local-route.sh ] && bash .claude/hooks/icmg-local-route.sh || exit 0'"}}
                })}
            },
            {
                // me-everywhere: heartbeat this session's presence each prompt so
                // parallel sessions on this machine see each other (live wire).
                {"hooks", json::array({
                    {{"type", "command"},
                     {"timeout", 5},
                     {"command", presenceHeartbeatHookCmd()}}
                })}
            }
        });

        // v0.54.0: PreCompact hook consolidated into `icmg hook precompact`.
        // Single fork invokes snapshot (Python) + distill session + ABSOLUTE RULE
        // re-injection. Saves outer bash + jq chain (~200-300ms).
        cfg["hooks"]["PreCompact"] = json::array({
            {
                {"hooks", json::array({
                    {{"type", "command"},
                     {"timeout", 10},  // v1.20.5: bounded; precompact may include snapshot.
                     {"command", "command -v icmg >/dev/null 2>&1 || exit 0; icmg hook precompact 2>/dev/null || exit 0"}}
                })}
            }
        });
        // v1.20.5: revert PreToolUse to per-matcher script-based entries
        // (user-confirmed working). The previous `exec icmg hook pretooluse`
        // single-entry pattern cold-spawned icmg.exe on EVERY tool call,
        // contributing to first-launch 60s init timeout. Per-matcher scripts
        // exit fast when script missing (`[ -f ... ] || exit 0`).
        // pre_array (built ~120 lines above) already covers Bash + Write +
        // Read|Glob|Grep + Read + (strict_read ? WebFetch) — keep that
        // canonical structure rather than overwriting with the hard-deny block.

        // v1.5.3: Stop hook trimmed to single icmg.exe call. Dropped the
        // wflog-stop.sh sidecar — it spawned git + jq (Win32) outside icmg's
        // SetErrorMode, triggering the recurring B:/ popup at end of turn.
        // wflog reminder feature retired; users invoke `icmg wflog save` manually.
        cfg["hooks"]["Stop"] = json::array({
            {
                {"hooks", json::array({
                    {{"type", "command"},
                     {"command", "command -v icmg >/dev/null 2>&1 || exit 0; exec icmg hook stop"}},
                    {{"type", "command"},
                     {"timeout", 10},
                     {"command", "command -v icmg >/dev/null 2>&1 || exit 0; [ -n \"$ICMG_NO_COMPACT_ADVISE\" ] && exit 0; FILL=$(icmg context-budget --percent 2>/dev/null | tr -dc '0-9' | head -c 3); [ -z \"$FILL\" ] && exit 0; MSG=$(icmg govern advise --fill \"$FILL\" 2>/dev/null); [ -z \"$MSG\" ] && exit 0; printf '%s' \"$MSG\" | icmg hookio emit Stop --ctx-stdin"}},
                    {{"type", "command"},
                     {"timeout", 10},
                     {"command", "command -v icmg >/dev/null 2>&1 || exit 0; icmg prompt-capture 2>/dev/null || exit 0"}},
                    {{"type", "command"},
                     {"timeout", 10},
                     {"command", "command -v icmg >/dev/null 2>&1 || exit 0; icmg ritual gate 2>/dev/null || exit 0"}}
                })}
            }
        });
                // v2.0.x: ensure every command hook is timeout-bounded so a stalled hook
        // cannot trip an IDE's ~60s IPC connection limit (survives re-init; long-session
        // finding -- init --force previously reverted local per-hook timeouts).
        for (auto& evt : cfg["hooks"]) {
            for (auto& matcher : evt) {
                if (!matcher.contains("hooks")) continue;
                for (auto& h : matcher["hooks"]) {
                    if (h.value("type", std::string()) == "command" && !h.contains("timeout"))
                        h["timeout"] = 10;
                }
            }
        }
        // #277: render first, then swap in atomically. Previously the
        // ofstream truncated the file before dump() threw, leaving 0 bytes.
        std::string rendered;
        try {
            rendered = ::icmg::core::safeDump(cfg, 2) + "\n";
        } catch (const std::exception& e) {
            std::cerr << "  ! .claude/settings.local.json NOT changed: " << e.what() << "\n";
            return n;
        }
        std::string werr;
        if (!core::writeFileAtomic(sp, rendered, &werr)) {
            std::cerr << "  ! .claude/settings.local.json NOT changed: " << werr << "\n";
            return n;
        }
        std::cout << "  + .claude/settings.local.json (hooks installed)\n";
        ++n;

        // Install icmg-first enforcement into global ~/.claude/settings.json
        // so the rule applies across ALL projects, not just this one.
        n += installGlobalReadHook(force);

        // v1.23.0: sanitize project-level `.claude/settings.json` if present.
        // Older icmg builds (pre-v1.20) wrote a SessionStart hook that shelled
        // out to `python3 -c "...icmg wake-up..."`. On hosts without python3
        // the hook prints `python3: command not found` to Claude's stderr
        // every time Write is invoked (Claude triggers SessionStart fan-out
        // on tool events too). Replace with pure-bash equivalent via
        // `icmg hookio emit SessionStart --ctx-stdin`.
        {
            fs::path proj_settings = root / ".claude" / "settings.json";
            if (fs::exists(proj_settings)) {
                try {
                    std::ifstream f(proj_settings);
                    std::string body((std::istreambuf_iterator<char>(f)),
                                      std::istreambuf_iterator<char>());
                    f.close();
                    const std::string py_marker = "python3 -c";
                    const std::string icmg_marker = "icmg','wake-up";
                    // Only rewrite when BOTH markers present — narrowest target.
                    if (body.find(py_marker) != std::string::npos
                        && body.find(icmg_marker) != std::string::npos) {
                        json proj_cfg;
                        try { proj_cfg = json::parse(body); }
                        catch (...) { proj_cfg = json::object(); }
                        if (proj_cfg.contains("hooks")
                            && proj_cfg["hooks"].is_object()
                            && proj_cfg["hooks"].contains("SessionStart")
                            && proj_cfg["hooks"]["SessionStart"].is_array()) {
                            for (auto& entry : proj_cfg["hooks"]["SessionStart"]) {
                                if (!entry.contains("hooks") || !entry["hooks"].is_array())
                                    continue;
                                for (auto& h : entry["hooks"]) {
                                    if (!h.contains("command") || !h["command"].is_string())
                                        continue;
                                    std::string cmd = h["command"].get<std::string>();
                                    if (cmd.find(py_marker) != std::string::npos
                                        && cmd.find("wake-up") != std::string::npos) {
                                        h["command"] =
                                            "bash -c 'command -v icmg >/dev/null 2>&1 || exit 0; "
                                            "icmg wake-up 2>/dev/null | icmg hookio emit SessionStart "
                                            "--ctx-stdin'";
                                    }
                                }
                            }
                            std::ofstream out(proj_settings);
                            out << ::icmg::core::safeDump(proj_cfg, 2) << "\n";
                            std::cout << "  + .claude/settings.json (sanitized python3 -> bash)\n";
                            ++n;
                        }
                    }
                } catch (...) { /* best-effort */ }
            }
        }

        // v1.1.1: register resident service (Windows logon-trigger) + clean any
        // legacy per-project autopilot schtasks left over from pre-v1.1.0.
        // POSIX: helpers are no-op stubs. Opt-out via ICMG_SKIP_SERVICE=1.
#ifdef _WIN32
        if (!std::getenv("ICMG_SKIP_SERVICE")) {
            std::string serr;
            if (core::installResidentService(&serr)) {
                std::cout << "  + icmg service: logon-trigger installed\n";
            } else if (!serr.empty()) {
                std::cerr << "  ! icmg service install skipped: " << serr << "\n";
            }
            int removed = core::cleanupLegacySchtasks();
            if (removed > 0)
                std::cout << "  + icmg service: cleaned " << removed << " legacy schtasks\n";
        }
#endif

        // T11: auto-sync .icmgrules/ into rules_bank if directory exists.
        {
            fs::path rules_dir = root / ".icmgrules";
            if (fs::exists(rules_dir) && fs::is_directory(rules_dir)) {
                auto rules_cmd = core::Registry<cli::BaseCommand>::instance().create("rules");
                if (rules_cmd) {
                    int rc = rules_cmd->run({"sync"});
                    if (rc == 0)
                        std::cout << "  + icmg rules: .icmgrules/ synced\n";
                }
            }
        }

        // Persona-continuity: seed identity-agnostic continuity zones (idempotent -> user content safe).
        {
            core::Db& pdb = core::personaDbAvailable() ? core::personaDb()
                                                       : core::GlobalDb::instance().db();
            core::ProfileStore pps(pdb);
            int seeded = core::scaffoldPersona(pps, core::currentUser(), /*force=*/false);
            if (seeded > 0)
                std::cout << "  + persona: " << seeded << " continuity zones seeded\n";
        }
        // v2.8.1: NDC prompt management.
        // Write the icmg-managed NDC prompt to ~/.icmg/prompts/ so it survives
        // remember-plugin upgrades. Also patch the plugin's prompts.py to respect
        // ICMG_NDC_PROMPT env var (set by wakeup-session.sh at session start).
        {
            const char* ndc_text =
                "Apply maximum non-destructive compression. Rules:\n"
                "- Keep ALL facts, ALL refs, ALL verbs, ALL relationships. Zero information loss.\n"
                "- Drop: articles (a/the/an), prepositions where context is clear, filler words\n"
                "- Use shortest form: conf, env, MR, infra, impl, perm, EM, etc\n"
                "- No prose. Raw signal. Like developer shorthand notes.\n"
                "- Group entries by subject into ONE time-blocked entry (e.g. 08:48-09:22)\n"
                "- Parentheses for context; semicolons to separate facts\n"
                "- Preserve ## timestamp | branch format; chronological order\n"
                "- Every verb, every object, every causal link must survive\n"
                "PROTECTED ANCHORS -- copy verbatim, never compress or merge:\n"
                "- Lines with: root cause, ROOT CAUSE, fix:, Fix:, FIX:, FIXED, resolved, gotcha\n"
                "- Lines with: NOTE:, CRITICAL:, WARNING:, JANGAN, WAJIB, DILARANG\n"
                "- Lines starting with: ### FIXED, ### NOTE, ### CRITICAL\n"
                "- Version-bump lines (e.g. '2.8.0 shipped', 'bump v...')\n"
                "- Any entry whose first word is a file path or commit hash\n"
                "No preamble. Just the compressed output.\n"
                "\nText:\n"
                "{{NOW_CONTENT}}\n";
            const char* home = std::getenv("USERPROFILE");
            if (!home) home = std::getenv("HOME");
            if (home) {
                fs::path ndc_dir = fs::path(home) / ".icmg" / "prompts";
                std::error_code ec;
                fs::create_directories(ndc_dir, ec);
                if (!ec) {
                    fs::path ndc_master = ndc_dir / "compress-ndc.prompt.txt";
                    if (force || !fs::exists(ndc_master, ec)) {
                        std::ofstream f(ndc_master);
                        if (f) {
                            f << ndc_text;
                            std::cout << "  + ~/.icmg/prompts/compress-ndc.prompt.txt (NDC anchor-protected)\n";
                            ++n;
                        }
                    }
                    // Also patch the remember plugin prompts.py to support ICMG_NDC_PROMPT env override.
                    // This is idempotent: only patches if the override is not already present.
                    fs::path prompts_py;
                    {
                        fs::path base = fs::path(home) / ".claude" / "plugins" / "cache";
                        std::error_code ec2;
                        for (auto& p : fs::recursive_directory_iterator(base, ec2)) {
                            if (p.path().filename() == "prompts.py"
                                    && p.path().string().find("remember") != std::string::npos) {
                                prompts_py = p.path();
                                break;
                            }
                        }
                    }
                    if (!prompts_py.empty()) {
                        std::ifstream ifs(prompts_py);
                        std::string py((std::istreambuf_iterator<char>(ifs)), {});
                        if (py.find("ICMG_NDC_PROMPT") == std::string::npos) {
                            // Inject env-override after PROMPTS_DIR definition
                            const std::string anchor = "PROMPTS_DIR = os.path.join(";
                            auto pos2 = py.find(anchor);
                            auto eol  = py.find('\n', pos2);
                            if (pos2 != std::string::npos && eol != std::string::npos) {
                                std::string patch =
                                    "\n# icmg-managed override: respect ICMG_NDC_PROMPT env var"
                                    " (set by icmg-wakeup-session.sh).\n"
                                    "_ICMG_NDC = os.environ.get('ICMG_NDC_PROMPT', '')\n"
                                    "if _ICMG_NDC and os.path.isfile(_ICMG_NDC):\n"
                                    "    PROMPTS_DIR = os.path.dirname(_ICMG_NDC)\n";
                                py.insert(eol + 1, patch);
                                std::ofstream ofs(prompts_py);
                                ofs << py;
                                std::cout << "  + remember/prompts.py (ICMG_NDC_PROMPT env override)\n";
                                ++n;
                            }
                        }
                    }
                }
            }
        }
        // v2.8.1: NDC prompt management.
        // Write the icmg-managed NDC prompt to ~/.icmg/prompts/ so it survives
        // remember-plugin upgrades. Also patch the plugin's prompts.py to respect
        // ICMG_NDC_PROMPT env var (set by wakeup-session.sh at session start).
        {
            const char* ndc_text =
                "Apply maximum non-destructive compression. Rules:\n"
                "- Keep ALL facts, ALL refs, ALL verbs, ALL relationships. Zero information loss.\n"
                "- Drop: articles (a/the/an), prepositions where context is clear, filler words\n"
                "- Use shortest form: conf, env, MR, infra, impl, perm, EM, etc\n"
                "- No prose. Raw signal. Like developer shorthand notes.\n"
                "- Group entries by subject into ONE time-blocked entry (e.g. 08:48-09:22)\n"
                "- Parentheses for context; semicolons to separate facts\n"
                "- Preserve ## timestamp | branch format; chronological order\n"
                "- Every verb, every object, every causal link must survive\n"
                "PROTECTED ANCHORS -- copy verbatim, never compress or merge:\n"
                "- Lines with: root cause, ROOT CAUSE, fix:, Fix:, FIX:, FIXED, resolved, gotcha\n"
                "- Lines with: NOTE:, CRITICAL:, WARNING:, JANGAN, WAJIB, DILARANG\n"
                "- Lines starting with: ### FIXED, ### NOTE, ### CRITICAL\n"
                "- Version-bump lines (e.g. '2.8.0 shipped', 'bump v...')\n"
                "- Any entry whose first word is a file path or commit hash\n"
                "No preamble. Just the compressed output.\n"
                "\nText:\n"
                "{{NOW_CONTENT}}\n";
            const char* home = std::getenv("USERPROFILE");
            if (!home) home = std::getenv("HOME");
            if (home) {
                fs::path ndc_dir = fs::path(home) / ".icmg" / "prompts";
                std::error_code ec;
                fs::create_directories(ndc_dir, ec);
                if (!ec) {
                    fs::path ndc_master = ndc_dir / "compress-ndc.prompt.txt";
                    if (force || !fs::exists(ndc_master, ec)) {
                        std::ofstream f(ndc_master);
                        if (f) {
                            f << ndc_text;
                            std::cout << "  + ~/.icmg/prompts/compress-ndc.prompt.txt (NDC anchor-protected)\n";
                            ++n;
                        }
                    }
                    // Also patch the remember plugin prompts.py to support ICMG_NDC_PROMPT env override.
                    // This is idempotent: only patches if the override is not already present.
                    fs::path prompts_py;
                    {
                        fs::path base = fs::path(home) / ".claude" / "plugins" / "cache";
                        std::error_code ec2;
                        for (auto& p : fs::recursive_directory_iterator(base, ec2)) {
                            if (p.path().filename() == "prompts.py"
                                    && p.path().string().find("remember") != std::string::npos) {
                                prompts_py = p.path();
                                break;
                            }
                        }
                    }
                    if (!prompts_py.empty()) {
                        std::ifstream ifs(prompts_py);
                        std::string py((std::istreambuf_iterator<char>(ifs)), {});
                        if (py.find("ICMG_NDC_PROMPT") == std::string::npos) {
                            // Inject env-override after PROMPTS_DIR definition
                            const std::string anchor = "PROMPTS_DIR = os.path.join(";
                            auto pos2 = py.find(anchor);
                            auto eol  = py.find('\n', pos2);
                            if (pos2 != std::string::npos && eol != std::string::npos) {
                                std::string patch =
                                    "\n# icmg-managed override: respect ICMG_NDC_PROMPT env var"
                                    " (set by icmg-wakeup-session.sh).\n"
                                    "_ICMG_NDC = os.environ.get('ICMG_NDC_PROMPT', '')\n"
                                    "if _ICMG_NDC and os.path.isfile(_ICMG_NDC):\n"
                                    "    PROMPTS_DIR = os.path.dirname(_ICMG_NDC)\n";
                                py.insert(eol + 1, patch);
                                std::ofstream ofs(prompts_py);
                                ofs << py;
                                std::cout << "  + remember/prompts.py (ICMG_NDC_PROMPT env override)\n";
                                ++n;
                            }
                        }
                    }
                }
            }
        }
        return n;
    }

    // Writes PreToolUse Read|Glob|Grep icmg-first hook to ~/.claude/settings.json.
    // Idempotent: skips if already present (unless force).
    int installGlobalReadHook(bool force) {
        const char* home = std::getenv("HOME");
        if (!home) home = std::getenv("USERPROFILE");
        if (!home) return 0;

        fs::path global_settings = fs::path(home) / ".claude" / "settings.json";
        if (!fs::exists(global_settings)) return 0;

        json gcfg;
        try {
            std::ifstream f(global_settings);
            f >> gcfg;
        } catch (...) {
            gcfg = json::object();
        }

        if (!gcfg.contains("hooks")) gcfg["hooks"] = json::object();
        if (!gcfg["hooks"].is_object()) gcfg["hooks"] = json::object();

        const std::string matcher = "Read|Glob|Grep";
        // v1.22.1: pure-bash hook (no python3 dependency). Earlier versions
        // shelled out to `python3 -c "..."` which broke on hosts without
        // python (Alpine, minimal Docker, fresh Win without Python install).
        // printf with a here-string literal so the JSON survives shell
        // escaping unchanged. `cat >/dev/null` drains stdin so Claude Code
        // doesn't see EBADF.
        // #310: the rule used to be printed on EVERY Read/Glob/Grep (~45 tok
        // each, re-read from history on every later call). It now goes through
        // `icmg hookio emit --once`: once per hook session, keyed by the
        // payload session_id. No icmg on PATH -> drain stdin, emit nothing.
        const std::string hook_cmd =
            "bash -c 'command -v icmg >/dev/null 2>&1 || { cat >/dev/null; exit 0; }; "
            "icmg hookio emit PreToolUse --once --ctx \"" + std::string(kIcmgFirstRuleText) +
            "\" 2>/dev/null || true'";

        json& pre = gcfg["hooks"]["PreToolUse"];
        if (!pre.is_array()) pre = json::array();

        // Check for existing entry.
        for (auto& entry : pre) {
            if (entry.contains("matcher") && entry["matcher"] == matcher) {
                // #310: an older icmg-written every-call printf hook is ours to
                // upgrade without --force; a user-written one is left alone.
                std::string cur;
                if (entry.contains("hooks") && entry["hooks"].is_array() && !entry["hooks"].empty()
                    && entry["hooks"][0].contains("command") && entry["hooks"][0]["command"].is_string())
                    cur = entry["hooks"][0]["command"].get<std::string>();
                const bool ours_old = cur != hook_cmd
                    && cur.find("ICMG-FIRST RULE: Before Read/Glob/Grep") != std::string::npos
                    && cur.find("--once") == std::string::npos;
                if (!force && !ours_old) {
                    std::cout << "  = ~/.claude/settings.json icmg-first hook (exists; --force to overwrite)\n";
                    return 0;
                }
                entry["hooks"] = json::array({{{"type", "command"}, {"command", hook_cmd}, {"shell", "bash"}}});
                std::ofstream out(global_settings);
                out << ::icmg::core::safeDump(gcfg, 2) << "\n";
                std::cout << "  + ~/.claude/settings.json (icmg-first Read|Glob|Grep hook updated)\n";
                return 1;
            }
        }

        pre.push_back({
            {"matcher", matcher},
            {"hooks", json::array({
                {{"type", "command"}, {"command", hook_cmd}, {"shell", "bash"}}
            })}
        });

        std::ofstream out(global_settings);
        out << ::icmg::core::safeDump(gcfg, 2) << "\n";
        std::cout << "  + ~/.claude/settings.json (icmg-first Read|Glob|Grep hook installed)\n";
        return 1;
    }

    // Inject or replace a marker-delimited block in AGENTS.md.
    // Returns 1 if file was written, 0 if nothing changed.
    int injectBlock(const fs::path& ap,
                    const std::string& marker_start,
                    const std::string& marker_end,
                    const char* block_content,
                    const std::string& label_update,
                    const std::string& label_append) {
        std::string existing;
        if (fs::exists(ap)) {
            std::ifstream f(ap); std::ostringstream s; s << f.rdbuf(); existing = s.str();
        }
        if (existing.find(marker_start) != std::string::npos) {
            auto a = existing.find(marker_start);
            auto b = existing.find(marker_end);
            if (b == std::string::npos || b < a) return 0;
            std::string before = existing.substr(0, a);
            std::string after  = existing.substr(b + marker_end.size());
            std::ofstream f(ap);
            f << before << block_content << after;
            std::cout << "  + AGENTS.md (" << label_update << ")\n";
            return 1;
        }
        std::ofstream f(ap, std::ios::app);
        if (!existing.empty() && existing.back() != '\n') f << "\n";
        f << "\n" << block_content;
        std::cout << "  + AGENTS.md (" << label_append << ")\n";
        return 1;
    }

    int installAgents(const fs::path& root, bool force) {
        fs::path ap = root / "AGENTS.md";
        int n = 0;
        n += injectBlock(ap,
                         "<!-- icmg:start -->", "<!-- icmg:end -->",
                         AGENTS_BLOCK,
                         "icmg block updated", "icmg block appended");
        n += injectBlock(ap,
                         "<!-- icmg:commands:start -->", "<!-- icmg:commands:end -->",
                         COMMANDS_BLOCK,
                         "commands block updated", "commands block appended");
        return n > 0 ? 1 : 0;
    }

    // Writes one hook file. #281: a hook the user edited since icmg last wrote
    // it is KEPT (new template goes to <file>.icmg-new); legacy files with no
    // manifest record are backed up to .claude/.icmg-hook-backup/ first.
    int writeFile(const fs::path& p, const std::string& content, bool force) {
        std::error_code ec;
        bool exists = fs::exists(p, ec);
        if (exists && !force) {
            std::cout << "  = " << p.filename().string() << " (exists; --force to overwrite)\n";
            return 0;
        }
        // #277: never write a template that is not valid UTF-8 (a mis-encoded
        // build would otherwise mojibake every hook), and write atomically.
        if (!core::isValidUtf8(content)) {
            std::cerr << "  ! refused to write " << p.filename().string()
                      << ": template is not valid UTF-8 (build encoding bug)\n";
            return 0;
        }
        std::string key = claude_dir_.empty()
            ? p.filename().generic_string()
            : p.lexically_relative(claude_dir_).generic_string();
        std::string current;
        if (exists) {
            std::ifstream in(p, std::ios::binary);
            std::stringstream ss;
            ss << in.rdbuf();
            current = ss.str();
        }
        auto rec = hook_manifest_.find(key);
        std::string recorded = rec == hook_manifest_.end() ? "" : rec->second;
        std::string rel = fs::relative(p, fs::current_path(), ec).string();
        if (rel.empty()) rel = p.string();
        std::string err;
        const bool keep_unrecorded = keep_hooks_ || git_tracked_hooks_.count(key) > 0;
        switch (decideHookAction(exists, current, content, recorded, overwrite_hooks_,
                                 keep_unrecorded)) {
        case HookAction::Unchanged:
            hook_manifest_[key] = hookHash(content);
            fs::remove(fs::path(p.string() + kHookNewSuffix), ec);
            std::cout << "  = " << rel << " (up to date)\n";
            return 1;
        case HookAction::KeepUser: {
            fs::path side = p.string() + kHookNewSuffix;
            if (!core::writeFileAtomic(side, content, &err)) {
                std::cerr << "  ! cannot write " << side.filename().string() << ": " << err << "\n";
                return 0;
            }
            std::cout << "  ~ " << rel << " kept (edited locally); new template -> "
                      << rel << kHookNewSuffix << " (" << kOverwriteHooksFlag
                      << " to replace)\n";
            return 0;
        }
        case HookAction::BackupAndWrite: {
            fs::path bak = claude_dir_ / kHookBackupDir / key;
            fs::create_directories(bak.parent_path(), ec);
            if (!core::writeFileAtomic(bak, current, &err)) {
                std::cerr << "  ! cannot back up " << rel << " (" << err
                          << "); left untouched\n";
                return 0;
            }
            std::cout << "  ! " << rel << " differed from the icmg template; previous copy saved to .claude/"
                      << kHookBackupDir << "/" << key << "\n";
            break;
        }
        case HookAction::Create:
        case HookAction::Upgrade:
            break;
        }
        if (!core::writeFileAtomic(p, content, &err)) {
            std::cerr << "  ! cannot write " << p.filename().string() << ": " << err << "\n";
            return 0;
        }
        hook_manifest_[key] = hookHash(content);
        fs::remove(fs::path(p.string() + kHookNewSuffix), ec);
        std::cout << "  + " << rel << "\n";
        return 1;
    }

    int installEmbedder(bool force) {
        // Drop sidecar to ~/.icmg/embed/icmg_embedder.py — findScript() picks
        // it up there. Binary-only installs (no source tree) need this.
        const char* h = std::getenv("USERPROFILE");
        if (!h) h = std::getenv("HOME");
        if (!h) h = ".";
        fs::path dir = fs::path(h) / ".icmg" / "embed";
        std::error_code ec;
        fs::create_directories(dir, ec);
        fs::path target = dir / "icmg_embedder.py";
        if (fs::exists(target) && !force) {
            std::cout << "  = " << target.string() << " (exists; --force to overwrite)\n";
            return 0;
        }
        std::ofstream f(target);
        if (!f) {
            std::cout << "  ! cannot write " << target.string() << "\n";
            return 0;
        }
        f << EMBEDDER_PY;
        std::cout << "  + " << target.string() << "\n";
#ifndef _WIN32
        fs::permissions(target,
            fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec,
            fs::perm_options::add, ec);
#endif
        return 1;
    }
};

ICMG_REGISTER_COMMAND("init", InitCommand);

} // namespace icmg::cli
