#!/usr/bin/env bash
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
