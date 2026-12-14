#!/usr/bin/env bash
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
