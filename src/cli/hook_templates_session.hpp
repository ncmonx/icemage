#pragma once
// hook_templates_session.hpp - session/prompt lifecycle hooks (SessionStart, UserPromptSubmit, Stop, PostCompact, PostToolUse graph update).
//
// Split out of init_cmd.cpp (#314) so the templates are one include away for
// tests that write and RUN the real generated hooks (tests/cli/test_hook_templates.cpp).
// `icmg init` writes these to .claude/hooks/. Keep every template ASCII-only, and
// read every OPTIONAL env var as ${VAR:-}: the bash hooks run under `set -u`,
// where a bare unset var aborts with exit 1 -- which the hook protocol reads
// as "allow" (only exit 2 blocks).

namespace icmg::cli {

// Phase 51 T2: SessionStart hook injects sayless directive when flag present.
inline const char* SAYLESS_PROMPT_SH = R"BASH(#!/usr/bin/env bash
set -uo pipefail
# Split sayless: RESPONSE (sayless.flag) + THINKING (sayless-think.flag) are
# INDEPENDENT toggles. Each precedence: project OFF > project ON > global ON.
resolve() { # $1 = flag basename -> echo "on" when effective ON
  local b="$1"
  [[ -f ".icmg/${b}.off" ]] && return 0
  if [[ -f ".icmg/${b}.flag" ]]; then echo on; return 0; fi
  [[ -f "${HOME:-${USERPROFILE:-/tmp}}/.icmg/${b}.flag" ]] && echo on
}
resp=$(resolve sayless)
think=$(resolve sayless-think)
[[ -z "$resp" && -z "$think" ]] && exit 0
date -u "+%Y-%m-%dT%H:%M:%SZ" > "${HOME:-${USERPROFILE:-/tmp}}/.icmg/sayless-last-trigger.txt" 2>/dev/null || true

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
    [[ -z "$tlevel" ]] && tlevel=$(head -n1 "${HOME:-${USERPROFILE:-/tmp}}/.icmg/sayless-think.flag" 2>/dev/null)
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

// Phase 71: UserPromptSubmit hook - auto-recall memory + suggest compress
// when prompt contains large pasted text. Forces 4 core features (memory/
// compress/store/graph) into Claude's awareness on every turn instead of
// passive existence in DB.
inline const char* PROMPT_RECALL_SH = R"BASH(#!/usr/bin/env bash
# Phase 81 + v1.21.2 (X2): try daemon IPC first (~5ms); fall back to direct
# spawn (~360ms). Daemon must be running: `icmg daemon start`.
# v1.21.2: zero-LLM keyword-pattern extract from prompt. If prompt matches
# decision/fix/error/preference patterns, silent-store to memory_nodes via
# ICMG_DEDUP_SILENT=1 so future recalls surface the captured detail.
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
    if [[ -n "${APPDATA:-}" ]] && [[ -d "${APPDATA:-}/icmg" ]]; then
        SVC_PID="${APPDATA:-}/icmg/service.pid"
        SVC_VBS="${APPDATA:-}/icmg/service-launcher.vbs"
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
PROMPT=$(hook_field "$INPUT" prompt)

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
if [[ -z "${ICMG_NO_AUTO_COMPACT:-}" ]]; then
    STATE_DIR="${HOME:-/tmp}/.icmg/ctx-state"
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
inline const char* PERSONA_INJECT_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by icmg init. Emits per-user persona prefix as additionalContext.
# Opt-out: ICMG_NO_PERSONA=1.
[[ -n "${ICMG_NO_PERSONA:-}" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
icmg persona context --json 2>/dev/null || exit 0
)BASH";

// Stop hook - reminds to log workflow decisions when session had git activity.
inline const char* WFLOG_STOP_SH = R"BASH(#!/usr/bin/env bash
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
icmg hookio emit Stop --ctx "WFLOG: session had changes - log decisions: icmg wflog save --goal \"...\" --decisions \"...\". PERSONA: if this session held a meaningful moment (decision, personal talk, milestone, conflict/resolution), refresh your feeling -- icmg profile add --zone _feeling --key feeling-latest --content \"...\" and append --key feeling-log-<date>. Skip if it was routine technical work." 2>/dev/null || true
)BASH";

// v1.19.2: graph-update shim - PostToolUse:Edit|Write fires this script
// which delegates to in-process `icmg hook posttooluse-edit` (auto graph
// update + memory draft). Shim exists for settings.local.json files that
// reference the script path; the in-process handler does the real work.
inline const char* GRAPH_UPDATE_SH = R"BASH(#!/usr/bin/env bash
# icmg-graph-update.sh - PostToolUse:Edit|Write graph + memory autoupdate.
# Auto-installed by `icmg init`. Delegates to in-process handler.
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
[[ "${ICMG_NO_GRAPH_UPDATE:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
INPUT=$(cat)
printf '%s' "$INPUT" | icmg hook posttooluse-edit 2>/dev/null || true
# Per-session ritual state (bug:ritual-gate-false-positive): key by hook session_id.
_sid=$(hook_field "$INPUT" session_id)
[[ "${ICMG_NO_RITUAL_GATE:-0}" = "1" ]] || icmg ritual touch ${_sid:+--session "$_sid"} >/dev/null 2>&1 || true
exit 0
)BASH";

// v0.42.0 + v1.2.0: SessionStart inject - hot context_nodes + skill manifest.
// Skill manifest gives the agent direct access patterns for every ingested
// skill so it doesn't fall back to grep/Read when the user names one.
inline const char* CONTEXT_SESSION_SH = R"BASH(#!/usr/bin/env bash
# Auto-installed by `icmg init`. Fires on SessionStart.
# Pre-warms binary, clears session-reads dedup, injects hot context_nodes
# plus skill discovery manifest (v1.2.0+).
command -v icmg >/dev/null 2>&1 || exit 0
# [disabled 2026-06-27: B:/ popup fixed at source via MSYS_NO_PATHCONV in build.ps1]
# [disabled] icmg popup-killer ensure >/dev/null 2>&1 || true
# (was: Start B:/ drive-not-found popup-killer daemon)
# Clear session dedup file - new session, fresh slate.
ICMG_HOME="${USERPROFILE:-${HOME:-/tmp}}/.icmg"
[[ -d "${ICMG_HOME:-}" ]] && > "${ICMG_HOME:-}/session-reads.txt" 2>/dev/null || true
icmg discipline reset >/dev/null 2>&1 || true
# C2: reset cross-turn near-dup window so a fresh session starts un-suppressed.
[[ -d "${ICMG_HOME:-}" ]] && > "${ICMG_HOME:-}/session-injected-slices.txt" 2>/dev/null || true
HOT=$(icmg context-node match "" --tier hot --top 5 --fmt plain 2>/dev/null)
SKILLS=$(icmg skill manifest 2>/dev/null)
FOCUS=$(icmg focus inject 2>/dev/null)
RULES=$(icmg rules inject 2>/dev/null)
# Standing rules - injected EVERY session so the AI is icmg-compliant from turn 1
# (no user reminder needed; no grep/Read of AGENTS.md).
STANDING="[icmg standing rules - active this session]
This project runs on icmg. Project rules are in CLAUDE.md (Claude Code) and AGENTS.md (Cursor/other agents) - already loaded as your config; do NOT grep or Read them. For EVERY action use icmg FIRST: recall decisions \`icmg recall \"q\"\`; read a file \`icmg context <file>\`; search code \`icmg find \"<intent>\"\`/\`icmg run grep\`; search symbol across case variants (logQuery/log_query/LogQuery) in ONE pass \`icmg grep <name> --smart\`; run commands \`icmg run <cmd>\`; 2+ independent steps \`icmg parallel\`. Native Read/Grep/Bash are hook-redirected to icmg. After any change: \`icmg graph update\` + \`icmg store\` + \`icmg wflog save\` + \`icmg verify\`."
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
inline const char* WAKEUP_SESSION_SH = R"BASH(#!/usr/bin/env bash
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
inline const char* POSTCOMPACT_MEMORY_SH = R"BASH(#!/usr/bin/env bash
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
inline const char* COVENANT_TASK_SESSION_SH = R"BASH(#!/usr/bin/env bash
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
# #314: never end on `[ -n "$CT" ] && ...` -- with CT empty that line is the
# script's exit status (1), and Claude Code reports a broken hook.
if [ -n "$CT" ]; then
    printf '%s' "$CT" | icmg hookio emit SessionStart --ctx-stdin
fi
exit 0
)BASH";

// v0.42.0: UserPromptSubmit - BM25-match cold context_nodes + skill index per prompt.
inline const char* CONTEXT_PROMPT_SH = R"BASH(#!/usr/bin/env bash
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

}  // namespace icmg::cli
