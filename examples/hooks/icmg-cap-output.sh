#!/usr/bin/env bash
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
