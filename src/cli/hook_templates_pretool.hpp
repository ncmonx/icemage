#pragma once
// hook_templates_pretool.hpp - PreToolUse/PostToolUse tool hooks (Bash rewrite, Read shrink, output cap, advisor, rule enforce, ...).
//
// Split out of init_cmd.cpp (#314) so the templates are one include away for
// tests that write and RUN the real generated hooks (tests/cli/test_hook_templates.cpp).
// `icmg init` writes these to .claude/hooks/. Keep every template ASCII-only, and
// read every OPTIONAL env var as ${VAR:-}: the bash hooks run under `set -u`,
// where a bare unset var aborts with exit 1 -- which the hook protocol reads
// as "allow" (only exit 2 blocks).

namespace icmg::cli {

// #314: shared zero-spawn helpers sourced by the bash hooks (hook_field,
// json_escape, hook_context, hook_trivial_cmd). Every hook that sources it
// keeps an `icmg hookio` fallback for when this file is missing.
inline const char* HOOK_COMMON_SH = R"BASH(#!/usr/bin/env bash
# _common.sh - shared hook helpers, sourced by the icmg-*.sh hooks beside it.
# Auto-installed by `icmg init` (#314). The whole point is NOT spawning a process.
#
# Every hook used to read its JSON with `icmg hookio get`, one spawn per field.
# On Windows a spawn costs ~150-250ms however trivial the program, so a hook
# reading three fields paid ~600ms before doing any work, and the chain runs on
# EVERY Bash call. These do the same job inside the already-running bash.
#
# The hooks degrade rather than depend: each one defines a fallback using
# `icmg hookio` when this file is missing, because a guard that silently stops
# guarding is worse than a slow one.

# hook_field <json> <dotted.path>
# Pulls a STRING field out of a hook payload by its LAST path segment. Not a
# JSON parser: hook payloads are machine-generated with a known shape. Anything
# it cannot parse returns empty, which every caller already treats as "skip".
hook_field() {
    local json="$1" path="$2" key
    key="${path##*.}"   # tool_input.command -> command
    # Match "key": "value", honouring \" escapes inside the value.
    local re="\"${key}\"[[:space:]]*:[[:space:]]*\"((\\\\.|[^\"\\\\])*)\""
    [[ "$json" =~ $re ]] || return 0
    local v="${BASH_REMATCH[1]}"
    # Escaped backslashes go FIRST, parked on a byte JSON never carries raw.
    # Unescaping them last turned C:\\new into C:\ + newline + "ew" (#314).
    v="${v//\\\\/$'\001'}"
    v="${v//\\\"/\"}"
    v="${v//\\\//\/}"
    v="${v//\\n/$'\n'}"
    v="${v//\\t/$'\t'}"
    v="${v//\\r/$'\r'}"
    v="${v//$'\001'/\\}"
    printf '%s' "$v"
}

# json_escape <string>  -- inverse of the above, for building the reply.
json_escape() {
    local s="$1"
    s="${s//\\/\\\\}"
    s="${s//\"/\\\"}"
    s="${s//$'\n'/\\n}"
    s="${s//$'\t'/\\t}"
    s="${s//$'\r'/}"
    printf '%s' "$s"
}

# hook_context <text> [eventName]  -- emit additionalContext without jq.
hook_context() {
    printf '{"hookSpecificOutput":{"hookEventName":"%s","additionalContext":"%s"}}\n' \
        "${2:-UserPromptSubmit}" "$(json_escape "$1")"
}

# Commands that cannot need advice or rewriting. Skipping them is most of the
# win: a `cd`, `echo` or an already-icmg command is most of what runs. A
# COMPOUND command is never trivial (`cd x && grep -r ...` still gets checked).
# Only the rewriter uses this; guards (the leash) never take a fast path.
hook_trivial_cmd() {
    local c="${1#"${1%%[![:space:]]*}"}"   # ltrim
    case "$c" in
        *[\;\&\|\<\>\`]*|*'$('*|*$'\n'*) return 1 ;;
    esac
    case "$c" in
        icmg\ *|RAW=1\ icmg\ *) return 0 ;;   # already routed through icmg
        cd|cd\ *|echo\ *|true|:|pwd|exit|exit\ *) return 0 ;;
        "") return 0 ;;
    esac
    return 1
}
)BASH";

inline const char* BASH_REWRITE_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. Edit at your own risk.
# PreToolUse:Bash - redirect noisy commands through `icmg run` for filtered output.
set -uo pipefail
if ! source "$(dirname "${BASH_SOURCE[0]}")/_common.sh" 2>/dev/null; then
    # _common.sh missing (an older `icmg init` wrote the hooks without it):
    # degrade to one `icmg hookio` spawn per field instead of exiting -- a guard
    # that quietly stops guarding is worse than a slow one (#314).
    hook_field() { printf '%s' "$1" | icmg hookio get "$2" 2>/dev/null; }
    json_escape() { printf '%s' "$1" | icmg hookio escape 2>/dev/null; }
    hook_context() {
        printf '{"hookSpecificOutput":{"hookEventName":"%s","additionalContext":"%s"}}\n' \
            "${2:-UserPromptSubmit}" "$(json_escape "$1")"
    }
    hook_trivial_cmd() { return 1; }   # no fast path: check everything
fi
INPUT=$(cat)
CMD=$(hook_field "$INPUT" tool_input.command)
[[ -z "$CMD" ]] && exit 0
# #314 fast path: a single command already routed through icmg, or one that
# cannot be noisy (cd/echo/pwd), has nothing to rewrite. Compound commands
# are never trivial, so `cd x && grep -r y .` is still checked.
hook_trivial_cmd "$CMD" && exit 0
# v1.20.3: bash =~ ERE (no external grep fork).
# v1.26.0 (B6): RAW=1 bypass now logs + nags when overused. Default is still
# non-blocking (exit 0), but each use is recorded to ~/.icmg/raw-usage.jsonl
# and if the past-hour count crosses RAW_NAG_THRESHOLD (default 5), the hook
# emits a PreToolUse additionalContext reminder of what `RAW=1` is legitimately
# for (manual-filtered pipes; tmp files <=1 KB). Silent for first N uses so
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
        NAG="RAW=1 used ${RAW_COUNT}x in past 1h (threshold=${THRESHOLD}). "
        NAG+="Valid use ONLY for: (a) manual-filtered pipes (\`| head\`/\`| wc -l\`), "
        NAG+="(b) tmp files <=1 KB you generated this turn. "
        NAG+="Else prefer: \`icmg run <cmd>\` (60-90% filter), \`icmg context <file>\` (80% trim), "
        NAG+="\`icmg ls <dir>\`, \`icmg graph symbol <Name>\`, \`icmg recall <q>\`."
        printf '{"hookSpecificOutput":{"hookEventName":"PreToolUse","additionalContext":"%s"}}' \
            "$NAG" 2>/dev/null
    fi
    exit 0
fi
[[ "$CMD" =~ (^|[[:space:]\|\&\;])icmg[[:space:]]+ ]] && exit 0

# v1.20.6 (F7): transparent prefix scan - peek through wrapper shells so the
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

# Strict mode: cat/head/tail/less/more on a file >20KB -> hard-deny, force icmg context.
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
    log_denial "bash-rewrite" "$CMD" "noisy command - use icmg run"
    icmg hookio emit PreToolUse --deny "${ADVICE:-Use \`icmg run $CMD\` for token-filtered output (60-90% smaller). Bypass with RAW=1 prefix.}"
    exit 2
fi
exit 0
)BASH";

inline const char* SHRINK_READ_SH = R"BASH(#!/usr/bin/env bash
# Phase 79: delegated to in-process `icmg hook pretooluse-read`.
# Replaces the previous shell chain (jq + stat + icmg summarize + icmg context)
# with a single forked process. Saves ~100-300ms per Read on cold-start overhead.
set -uo pipefail
[[ "${ICMG_NO_READ_HOOK:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
exec icmg hook pretooluse-read
)BASH";

// Phase 45 T3: PostToolUse:Bash hook routes huge stdout through `icmg shrink`.
inline const char* CAP_OUTPUT_SH = R"BASH(#!/usr/bin/env bash
set -uo pipefail
if ! source "$(dirname "${BASH_SOURCE[0]}")/_common.sh" 2>/dev/null; then
    # _common.sh missing (an older `icmg init` wrote the hooks without it):
    # degrade to one `icmg hookio` spawn per field instead of exiting -- a guard
    # that quietly stops guarding is worse than a slow one (#314).
    hook_field() { printf '%s' "$1" | icmg hookio get "$2" 2>/dev/null; }
    json_escape() { printf '%s' "$1" | icmg hookio escape 2>/dev/null; }
    hook_context() {
        printf '{"hookSpecificOutput":{"hookEventName":"%s","additionalContext":"%s"}}\n' \
            "${2:-UserPromptSubmit}" "$(json_escape "$1")"
    }
    hook_trivial_cmd() { return 1; }   # no fast path: check everything
fi
INPUT=$(cat)
# Ritual gate: record any icmg sync command (store/wflog/graph/zone/verify) so
# the Stop-hook ritual gate can clear once the model completes the post-change sync.
cmd=$(hook_field "$INPUT" tool_input.command)
# Record EVERY icmg sync sub-command in the (possibly chained / env-prefixed)
# command line so the Stop-hook ritual gate clears (known-issue #33370).
_sid=$(hook_field "$INPUT" session_id)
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
out=$(hook_field "$INPUT" tool_response.stdout)
[[ -z "$out" ]] && out=$(hook_field "$INPUT" tool_response.output)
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

// v1.55.0 G1: icmg advisor - proactive next-step hint hook.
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
inline const char* ICMG_FIRST_SH = R"BASH(#!/usr/bin/env bash
# v1.69.0 icmg-first always-on rule injector (auto-installed by icmg init).
set -uo pipefail
if ! source "$(dirname "${BASH_SOURCE[0]}")/_common.sh" 2>/dev/null; then
    # _common.sh missing (an older `icmg init` wrote the hooks without it):
    # degrade to one `icmg hookio` spawn per field instead of exiting -- a guard
    # that quietly stops guarding is worse than a slow one (#314).
    hook_field() { printf '%s' "$1" | icmg hookio get "$2" 2>/dev/null; }
    json_escape() { printf '%s' "$1" | icmg hookio escape 2>/dev/null; }
    hook_context() {
        printf '{"hookSpecificOutput":{"hookEventName":"%s","additionalContext":"%s"}}\n' \
            "${2:-UserPromptSubmit}" "$(json_escape "$1")"
    }
    hook_trivial_cmd() { return 1; }   # no fast path: check everything
fi
[[ -n "${ICMG_NO_ICMG_FIRST:-}" ]] && exit 0
INPUT=$(cat 2>/dev/null || echo "{}")
SID=$(hook_field "$INPUT" session_id); SID="${SID:-default}"
BASE="${HOME:-${USERPROFILE:-/tmp}}/.icmg/icmg-first-injected"
mkdir -p "$BASE" 2>/dev/null || true
MARK="$BASE/$SID"
FULL="[icmg-first] ABSOLUTE RULE: before ANY native Read/Grep/Glob/Bash/WebFetch, use the icmg equivalent FIRST -- icmg context <file>, icmg graph symbol <Name>, icmg recall <q>, icmg run <cmd>, icmg fetch <url>, icmg pack <task>. Native tools ONLY when icmg has no equivalent or explicitly errors. Enforced at hook level."
SHORT="[icmg-first] route Read/Grep/Glob/Bash/WebFetch through icmg first (context/graph/recall/run/fetch); native only if icmg cannot."
if [[ -f "$MARK" ]]; then MSG="$SHORT"; else MSG="$FULL"; touch "$MARK" 2>/dev/null || true; fi
hook_context "$MSG" UserPromptSubmit
)BASH";

inline const char* ADVISOR_SH = R"BASH(#!/usr/bin/env bash
# v1.55 G1: icmg advisor - proactive next-step hint hook.
set -uo pipefail
if ! source "$(dirname "${BASH_SOURCE[0]}")/_common.sh" 2>/dev/null; then
    # _common.sh missing (an older `icmg init` wrote the hooks without it):
    # degrade to one `icmg hookio` spawn per field instead of exiting -- a guard
    # that quietly stops guarding is worse than a slow one (#314).
    hook_field() { printf '%s' "$1" | icmg hookio get "$2" 2>/dev/null; }
    json_escape() { printf '%s' "$1" | icmg hookio escape 2>/dev/null; }
    hook_context() {
        printf '{"hookSpecificOutput":{"hookEventName":"%s","additionalContext":"%s"}}\n' \
            "${2:-UserPromptSubmit}" "$(json_escape "$1")"
    }
    hook_trivial_cmd() { return 1; }   # no fast path: check everything
fi
[[ -n "${ICMG_NO_ADVISOR:-}" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0

INPUT=$(cat 2>/dev/null || echo "{}")
PROMPT=$(hook_field "$INPUT" prompt); [[ -z "$PROMPT" ]] && PROMPT=$(hook_field "$INPUT" user_prompt)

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
            HINT="consider: ship $BRANCH ($AHEAD commits ahead main - version bump + tag + docs PR)"
        fi
    fi
fi

# H3: memory hit for prompt
if [[ -z "$HINT" && -n "$PROMPT" && "${#PROMPT}" -gt 12 ]]; then
    PROBE=$(echo "$PROMPT" | head -c 80 | tr -d '\n"')
    if [[ -n "$PROBE" ]]; then
        TOPIC=$(icmg recall "$PROBE" --top 1 --topic-only 2>/dev/null | head -1)
        if [[ -n "$TOPIC" && "$TOPIC" != "(no results)" ]]; then
            HINT="memory hit: $TOPIC - \`icmg recall '$TOPIC'\`"
        fi
    fi
fi

# H4: last build failed
if [[ -z "$HINT" ]]; then
    LATEST_LOG=$(ls -t "${HOME:-/tmp}/.icmg/build-logs"/latest-*.log 2>/dev/null | head -1)
    if [[ -n "$LATEST_LOG" && -f "$LATEST_LOG" ]]; then
        AGE_SEC=$(( $(date +%s) - $(stat -c %Y "$LATEST_LOG" 2>/dev/null || stat -f %m "$LATEST_LOG" 2>/dev/null || echo 0) ))
        if [[ "$AGE_SEC" -lt 1800 ]]; then
            if grep -qiE "error|fail|FAILED|LNK[0-9]+|fatal" "$LATEST_LOG" 2>/dev/null; then
                HINT="last build had errors - \`icmg-build-log error\` (log age ${AGE_SEC}s)"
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
// or `/local `, strip prefix -> call `icmg llm respond --hook <msg>` -> emit
// block JSON. Claude API skipped, local LLM reply shown as assistant turn.
// Opt-out: ICMG_NO_LOCAL_ROUTE=1. Falls through cleanly (exit 0) on any
// non-match or LLM failure so other hooks still fire.
inline const char* LOCAL_ROUTE_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by icmg init. Prefix-route trivial prompts to local LLM.
if ! source "$(dirname "${BASH_SOURCE[0]}")/_common.sh" 2>/dev/null; then
    # _common.sh missing (an older `icmg init` wrote the hooks without it):
    # degrade to one `icmg hookio` spawn per field instead of exiting -- a guard
    # that quietly stops guarding is worse than a slow one (#314).
    hook_field() { printf '%s' "$1" | icmg hookio get "$2" 2>/dev/null; }
    json_escape() { printf '%s' "$1" | icmg hookio escape 2>/dev/null; }
    hook_context() {
        printf '{"hookSpecificOutput":{"hookEventName":"%s","additionalContext":"%s"}}\n' \
            "${2:-UserPromptSubmit}" "$(json_escape "$1")"
    }
    hook_trivial_cmd() { return 1; }   # no fast path: check everything
fi
[[ -n "${ICMG_NO_LOCAL_ROUTE:-}" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
INPUT=$(cat)
PROMPT=$(hook_field "$INPUT" prompt)
[[ -z "$PROMPT" ]] && exit 0
case "$PROMPT" in
  '!'*)        MSG="${PROMPT#!}"; MSG="${MSG# }" ;;
  '/local '*)  MSG="${PROMPT#/local }" ;;
  *)           exit 0 ;;
esac
[[ -z "$MSG" ]] && exit 0
icmg llm respond --hook "$MSG" 2>/dev/null || exit 0
)BASH";

// v0.42.0: PreToolUse rule enforcement - call rule-daemon via `icmg rule-eval`.
// Blocks Read/Glob/Grep on files >500 lines; warns at >200 lines.
inline const char* RULE_ENFORCE_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. PreToolUse:Read|Glob|Grep enforcement.
if ! source "$(dirname "${BASH_SOURCE[0]}")/_common.sh" 2>/dev/null; then
    # _common.sh missing (an older `icmg init` wrote the hooks without it):
    # degrade to one `icmg hookio` spawn per field instead of exiting -- a guard
    # that quietly stops guarding is worse than a slow one (#314).
    hook_field() { printf '%s' "$1" | icmg hookio get "$2" 2>/dev/null; }
    json_escape() { printf '%s' "$1" | icmg hookio escape 2>/dev/null; }
    hook_context() {
        printf '{"hookSpecificOutput":{"hookEventName":"%s","additionalContext":"%s"}}\n' \
            "${2:-UserPromptSubmit}" "$(json_escape "$1")"
    }
    hook_trivial_cmd() { return 1; }   # no fast path: check everything
fi
[[ "${ICMG_NO_RULE_ENFORCE:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
INPUT=$(cat)
TOOL=$(hook_field "$INPUT" tool_name)
FILE=$(hook_field "$INPUT" tool_input.file_path)
[[ -z "$FILE" ]] && FILE=$(hook_field "$INPUT" tool_input.pattern)
[[ -z "$TOOL" ]] && exit 0
icmg rule-eval --tool "$TOOL" --file "$FILE" 2>/dev/null
EXIT=$?
[[ $EXIT -eq 2 ]] && exit 2  # BLOCK -> hook deny
exit 0
)BASH";

// v1.25.0 (W1+W3): compressed-write hook script.
// Dual-purpose:
//   (a) When tool_input.content has @@ICMG-* magic header -> delegate to
//       `icmg hook pretooluse-write` which decompresses + emits updatedInput.
//   (b) Otherwise emit additionalContext describing the protocol so AI
//       knows to use it on NEXT Write call (cheap rule reminder).
// Both branches gated on ~/.icmg/write-mode.flag existence. Default off ->
// hook is zero-cost (single existence check + exit).
inline const char* COMPRESSED_WRITE_RULE_SH = R"BASH(#!/usr/bin/env bash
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

// v1.30.0: PostToolUse:MCP__ filter. Many MCP plugins return verbose JSON
// (>5KB common). Apply Tkil-style noise strip + cap at 4KB so AI doesn't
// burn tokens on plugin scaffolding. Opt-out: ICMG_NO_MCP_FILTER=1
inline const char* MCP_FILTER_SH = R"BASH(#!/usr/bin/env bash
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
// Real expansion (icmg hook edit-expand) deferred to v1.31 - this is
// scaffolding only. Logs detection of `@@ICMG-DIFF` magic header so
// telemetry shows opportunity rate; no rewrite yet.
// v2.8.1: upgraded from scaffold -> active old_string validator.
// Fires PreToolUse:Edit. Checks that old_string actually exists in the file
// BEFORE the edit is sent to the engine. On mismatch: emits the closest
// matching line (Jaccard word-overlap) so the agent can fix old_string
// in the SAME turn instead of wasting a round-trip on "old_string not found".
//
// Pure bash + awk - no Python, no jq required (falls back gracefully).
// Opt-out: ICMG_NO_EDIT_EXPAND=1.
inline const char* EDIT_DIFF_EXPAND_SH = R"BASH(#!/usr/bin/env bash
set -uo pipefail
if ! source "$(dirname "${BASH_SOURCE[0]}")/_common.sh" 2>/dev/null; then
    # _common.sh missing (an older `icmg init` wrote the hooks without it):
    # degrade to one `icmg hookio` spawn per field instead of exiting -- a guard
    # that quietly stops guarding is worse than a slow one (#314).
    hook_field() { printf '%s' "$1" | icmg hookio get "$2" 2>/dev/null; }
    json_escape() { printf '%s' "$1" | icmg hookio escape 2>/dev/null; }
    hook_context() {
        printf '{"hookSpecificOutput":{"hookEventName":"%s","additionalContext":"%s"}}\n' \
            "${2:-UserPromptSubmit}" "$(json_escape "$1")"
    }
    hook_trivial_cmd() { return 1; }   # no fast path: check everything
fi
[[ "${ICMG_NO_EDIT_EXPAND:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0

INPUT=$(cat)
FILE=$(hook_field "$INPUT" tool_input.file_path)
OLD=$(hook_field "$INPUT" tool_input.old_string)

# Skip if no file/old_string, or file does not exist yet (new-file Write).
[[ -z "$FILE" || -z "$OLD" ]] && exit 0
[[ ! -f "$FILE" ]] && exit 0

# Skip magic-header compressed diffs (handled by edit-expand separately).
case "$OLD" in @@ICMG-DIFF*|@@ICMG-ANCHOR*) exit 0 ;; esac

# === Check if old_string is present verbatim ===
if printf '%s' "$OLD" | grep -qF "$OLD" "$FILE" 2>/dev/null; then
    exit 0  # found - normal path
fi
# grep -F trick: grep -F <pattern> <file> is not right; use python or awk
# Use awk to search file content for literal old_string (handles multiline).
FILE_CONTENT=$(cat "$FILE" 2>/dev/null) || exit 0
if printf '%s' "$FILE_CONTENT" | grep -qF -- "$OLD" 2>/dev/null; then
    exit 0  # found
fi

# === old_string NOT found - find closest matching line via word-overlap ===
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
    MSG="$MSG (no close match found - old_string may reference deleted content).
Action: re-read the file with \`icmg context $FILE\` to get current content."
fi

printf '%s' "$MSG" | icmg hookio emit PreToolUse --ctx-stdin
# Do NOT deny (exit 2) - let the edit proceed so Claude Code shows its own error
# message too. The hint above is injected as additionalContext so the agent
# sees BOTH the hint and the native error in the same turn.
exit 0
)BASH";

}  // namespace icmg::cli
