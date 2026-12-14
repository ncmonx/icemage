#pragma once
// hook_templates_leash.hpp - git-leash: mechanical enforcement of icmg safety rules (fail-closed under set -u).
//
// Split out of init_cmd.cpp (#314) so the templates are one include away for
// tests that write and RUN the real generated hooks (tests/cli/test_hook_templates.cpp).
// `icmg init` writes these to .claude/hooks/. Keep every template ASCII-only, and
// read every OPTIONAL env var as ${VAR:-}: the bash hooks run under `set -u`,
// where a bare unset var aborts with exit 1 -- which the hook protocol reads
// as "allow" (only exit 2 blocks).

namespace icmg::cli {

// v1.19.2: git-leash - mechanical enforcement of icmg safety rules
// (git destructive ops, rm -rf, curl|sh, force-kill, settings.local.json
// writes, leash-self-overwrite). PreToolUse:Bash|PowerShell + Write.
// Opt-out: ICMG_LEASH_OFF=1.
inline const char* GIT_LEASH_SH = R"BASH(#!/usr/bin/env bash
# icmg-git-leash.sh - mechanical enforcement of icmg safety rules.
# Auto-installed by `icmg init`. Do not remove.
#
# FAIL-CLOSED NOTE (2026-08-27): this script runs under `set -u`, and three
# OPTIONAL env vars were read bare (ICMG_REBUILD_FRESH_OFF, ICMG_PYTHON_OFF,
# ICMG_NO_BASH). Unset -- which is the DEFAULT -- bash aborted the script right
# there with exit 1, and the hook protocol reads any status but 2 as "allowed".
# So every rule below that point (rm -rf, curl|bash, force-kill, python -c, and
# the write-protection of this very file) silently never ran. A guard that dies
# quietly is worse than no guard: it reports safety it is not providing. Every
# optional var now uses ${VAR:-}. Regression: tests/cli/test_hook_templates.cpp
# runs this script with an empty env and checks a late rule still fires (#314).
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
export PATH="${PATH:-}:/c/msys64/mingw64/bin:/c/Program Files/Git/usr/bin:/c/Windows/System32:/usr/local/bin:/usr/bin"
[[ "${ICMG_LEASH_OFF:-0}" = "1" ]] && exit 0
INPUT=$(cat)
TOOL=$(hook_field "$INPUT" tool_name)
CMD=$(hook_field "$INPUT" tool_input.command)
FILEPATH=$(hook_field "$INPUT" tool_input.file_path)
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
    icmg hookio emit PreToolUse --deny "LEASH [$rule]: $msg  (bypass: ICMG_LEASH_OFF=1 in the agent's environment, not inline in the command - logged)"
    exit 2
}
NCMD=$(echo "$CMD" | tr -s '\t\n' '  ')
# Lowercased copy for case-insensitive checks (PowerShell). Avoids forking grep -qi.
# macOS ships bash 3.2, which has no ${VAR,,}: it errors, leaves the var
# unset, and the next read under set -u kills the guard with exit 1 = allow
# (#314, caught by the macOS CI run). lc_into picks the spelling bash supports.
lc_into() {
    if (( ${BASH_VERSINFO[0]:-3} >= 4 )); then
        printf -v "$1" '%s' "${2,,}"
    else
        printf -v "$1" '%s' "$(printf '%s' "$2" | tr '[:upper:]' '[:lower:]')"
    fi
}
lc_into NCMD_LC "$NCMD"

# --- 2026-08-27 sweep: the leash was matching the command TEXT ---------------
# scripts/audit-leash.sh probed it the way the redactor and always_confirm were
# probed, and found 10 bypasses + 2 false positives. Two root causes:
#
#  1. QUOTED TEXT counted as a command. `echo "... git push --force ..."` and
#     `grep -rn "git clean -fd" docs` were blocked -- writing ABOUT a dangerous
#     command tripped the guard. That is how a leash gets turned off for good
#     (ICMG_LEASH_OFF=1), after which it protects nothing.
#  2. git's OWN spellings were missing: `--force` where only `-f` was matched,
#     `--delete`, and `git -C <dir>` / `git -c <cfg>` before the subcommand,
#     which broke every `git<space><subcommand>` pattern below.
#
# SCAN blanks quoted spans so a mentioned command is not a run command, and
# strips git's global options so the subcommand is where the patterns expect.
SCAN=$(printf '%s' "$NCMD" | awk '{
  out=""; q=0; qc=""
  for (i=1; i<=length($0); i++) {
    c=substr($0,i,1)
    if (q) { out = out ((c==qc) ? c : "_"); if (c==qc) q=0 }
    else if (c=="\"" || c=="\x27") { q=1; qc=c; out=out c }
    else out=out c
  }
  print out
}')
# Drop `-C <dir>` / `-c <cfg>` / `--git-dir=...` sitting between `git` and its
# subcommand, so `git -C /repo push --force` reads as `git push --force`.
while [[ "$SCAN" =~ (^|[[:space:]])git[[:space:]]+(-C[[:space:]]+[^[:space:]]+|-c[[:space:]]+[^[:space:]]+|--git-dir=[^[:space:]]+|--work-tree=[^[:space:]]+)[[:space:]]+ ]]; do
  SCAN="${SCAN/${BASH_REMATCH[2]} /}"
done
lc_into SCAN_LC "$SCAN"
# v1.20.3: bash =~ ERE (no external grep). `\s` -> [[:space:]], `\b` -> \> (POSIX
# word boundary on most ERE engines; bash =~ accepts it on Linux/MSYS).
if [[ "$TOOL" == "Bash" || "$TOOL" == "PowerShell" ]]; then
    # v1.23.0: leash escape - `release/v*` and `docs/v*` branches are
    # pre-approved (release pipeline runs them every patch ship). Also
    # `--` for path-mode checkout (file restore, not branch switch).
      # 2026-11-17: creating a NEW branch (switch -c / checkout -b) is allowed:
      # it refuses to run if the branch exists, never touches uncommitted work,
      # and the hook cannot see the user's consent in chat, so blocking it only
      # made every feature branch a manual step. Force forms (-C / -B) and
      # switching to an EXISTING branch stay blocked.
    if [[ "$SCAN" =~ git[[:space:]]+(checkout|switch)([[:space:]]|$) ]]; then
        [[ "$SCAN" =~ git[[:space:]]+(checkout|switch)[[:space:]]+-b?[[:space:]]+(release|docs)/v[0-9] ]] \
            || [[ "$SCAN" =~ git[[:space:]]+checkout[[:space:]]+-- ]] \
            || [[ "$SCAN" =~ git[[:space:]]+(switch[[:space:]]+(-c|--create)|checkout[[:space:]]+-b)[[:space:]]+[^-[:space:]] ]] \
            || block "ID=12" "git checkout/switch requires explicit user instruction. (release/v* + docs/v* + path checkout pre-approved.)"
    fi
    # Flags may sit between `push` and the remote (`git push -u origin x`); they
    # used to break every `push<space><remote>` pattern below (#314).
    PUSHF='git[[:space:]]+push([[:space:]]+-[^[:space:]]+)*'
    if [[ "$SCAN" =~ ${PUSHF}[[:space:]]+origin([[:space:]]|$) ]]; then
        [[ "$SCAN" =~ ${PUSHF}[[:space:]]+origin[[:space:]]+docs/ ]] || block "ID=13" "git push origin blocked for non-docs branches. Use private remote."
    fi
    # --force is git's own long flag; -f was matched, --force was not.
    [[ "$SCAN" =~ git[[:space:]]+push.*(--force([[:space:]]|=|$)|-[a-zA-Z]*f([[:space:]]|$)|--force-with-lease|--delete([[:space:]]|$)) ]] && block "ID=14" "git push --force blocked. Confirm with user."
    [[ "$SCAN" =~ git[[:space:]]+reset[[:space:]]+--hard ]]                && block "ID=15" "git reset --hard blocked. Destroys uncommitted work."
    [[ "$SCAN" =~ git[[:space:]]+clean.*(-[a-zA-Z]*f[a-zA-Z]*|--force)([[:space:]]|$) ]] && block "ID=16" "git clean -f blocked. Deletes untracked files."
    [[ "$SCAN" =~ git[[:space:]]+branch.*(-D|--delete)([[:space:]]|$) ]] && block "ID=17" "git branch -D blocked. Confirm with user."
    # A refspec reaches main just as surely as naming it: push <remote> HEAD:main
    # ID=18 guards main/master of PUBLIC remotes only. A project often keeps a
    # private (and a develop) mirror whose main is pushed to as routine, so
    # those are not blocked. Public = a name in LEASH_PUBLIC_REMOTES, or a
    # URL/path target (contains / : or @). Per-repo lines the USER writes in
    # <repo>/.icmg/leash-allow (#311): `protect-main:<remote>` adds a remote,
    # `push-main:<remote>` lifts one (wins over protect-main). The repo is
    # taken from a leading `cd <dir> &&` (else cwd). `[src:]main` refspecs count.
    LEASH_PUBLIC_REMOTES='origin|upstream'
    if [[ "$SCAN" =~ ${PUSHF}[[:space:]]+([^[:space:]-][^[:space:]]*)[[:space:]]+([^[:space:]]*:)?(main|master)([[:space:]]|$) ]]; then
        _remote="${BASH_REMATCH[2]}"
        _prot=0
        [[ "$_remote" =~ ^(${LEASH_PUBLIC_REMOTES})$ || "$_remote" == *[/:@]* ]] && _prot=1
        _dir="."
        # The dir comes from NCMD: SCAN has blanked the quoted spans.
        if [[ "$NCMD" =~ ^[[:space:]]*cd[[:space:]]+\"([^\"]+)\" ]]; then _dir="${BASH_REMATCH[1]}"
        elif [[ "$NCMD" =~ ^[[:space:]]*cd[[:space:]]+\'([^\']+)\' ]]; then _dir="${BASH_REMATCH[1]}"
        elif [[ "$NCMD" =~ ^[[:space:]]*cd[[:space:]]+([^[:space:]\&\;]+) ]]; then _dir="${BASH_REMATCH[1]}"; fi
        _top=$(git -C "$_dir" rev-parse --show-toplevel 2>/dev/null)
        _ok=0
        if [[ -n "$_top" && -f "$_top/.icmg/leash-allow" ]]; then
            while IFS= read -r _l || [[ -n "$_l" ]]; do
                _l="${_l%$'\r'}"
                [[ "$_l" == "push-main:$_remote" ]] && _ok=1
                [[ "$_l" == "protect-main:$_remote" ]] && _prot=1
            done < "$_top/.icmg/leash-allow"
        fi
        [[ "$_prot" == "1" && "$_ok" != "1" ]] && block "ID=18" "Direct push to main/master of public remote '$_remote' blocked. Use PR workflow. (The user can allow it with 'push-main:$_remote' in <repo>/.icmg/leash-allow.)"
    fi
    # #311: only the user grants leash exceptions (ID=32). Blocks a write whose
    # TARGET is the allowlist, not every command that merely names it: a PR
    # body or commit message saying "push-main:<remote> in .icmg/leash-allow"
    # used to trip it on the `>` of `<remote>`. Matched on NCMD, not SCAN: a
    # quoted target ("> '.icmg/leash-allow'") must not hide the write.
    # Caught: a redirect whose target token names it (also $(...) and glob
    # targets), a writer command in the same simple command, and indirection
    # (a variable assigned the path, xargs, read loops, eval) when the command
    # writes anywhere.
    LEASH_ALLOW_RX='leash(-allow|-?[A-Za-z]*[*?[])'
    LEASH_REDIR_RX=">[>|]?[[:space:]]*('[^']*'|\"[^\"]*\"|\\\$\\([^)]*\\)|\`[^\`]*\`|[^[:space:];&|<>]+)(.*)\$"
    LEASH_WRITE_RX=$'(^|[[:space:]"\'(`])(tee|cp|mv|install|dd|ln|truncate|rsync|curl|wget|checkout|restore|node|python[0-9.]*|py|ruby|php|perl|awk|gawk|Set-Content|Add-Content|Out-File|New-Item|Copy-Item|Move-Item|Invoke-WebRequest|iwr|sc|ac)([[:space:]]|$)'
    LEASH_SED_RX='(^|[[:space:]])sed[[:space:]]'
    LEASH_INPLACE_RX='[[:space:]](-[A-Za-z]*i|--in-place)'
    LEASH_ASSIGN_RX=$'^[[:space:]]*((export|local|declare|readonly|set)[[:space:]]+(-[A-Za-z]+[[:space:]]+)*)?\\$?[A-Za-z_][A-Za-z0-9_]*[[:space:]]*='
    LEASH_INDIRECT_RX='^[[:space:]]*((while|until|do|then|else|[{(!])[[:space:]]*)*(xargs|eval|source|read|for|select|parallel|Invoke-Expression|iex|ForEach-Object)([[:space:]]|$)'
    leash_allow_write() {
        local s="$1" rest tok seg t indirect=0
        local -a segs
        [[ "$s" =~ $LEASH_ALLOW_RX ]] || return 1
        rest="$s"
        while [[ "$rest" =~ $LEASH_REDIR_RX ]]; do
            tok="${BASH_REMATCH[1]}"; rest="${BASH_REMATCH[2]}"
            [[ "$tok" =~ $LEASH_ALLOW_RX ]] && return 0
        done
        t="${s//&&/;}"; t="${t//||/;}"; t="${t//|/;}"; t="${t//&/;}"
        IFS=';' read -r -a segs <<< "$t"
        for seg in ${segs[@]+"${segs[@]}"}; do
            [[ "$seg" =~ $LEASH_INDIRECT_RX ]] && indirect=1
            [[ "$seg" =~ $LEASH_ALLOW_RX ]] || continue
            [[ "$seg" =~ $LEASH_WRITE_RX ]] && return 0
            [[ "$seg" =~ $LEASH_SED_RX && "$seg" =~ $LEASH_INPLACE_RX ]] && return 0
            [[ "$seg" =~ $LEASH_ASSIGN_RX ]] && indirect=1
        done
        if [[ "$indirect" == "1" ]]; then
            [[ "$s" =~ \> || "$s" =~ $LEASH_WRITE_RX ]] && return 0
            [[ "$s" =~ $LEASH_SED_RX && "$s" =~ $LEASH_INPLACE_RX ]] && return 0
        fi
        return 1
    }
    leash_allow_write "$NCMD" && block "ID=32" ".icmg/leash-allow is user-only. Ask the user to edit it."
    [[ "$SCAN" =~ git[[:space:]]+(filter-branch|filter-repo) ]]            && block "ID=19" "git history-rewrite blocked."

)BASH"
    R"BASH(    # v1.34.0 A5: rebuild-when-fresh block. Refuse `cmake --build` when
    # build/icmg.exe is newer than every tracked .cpp/.hpp source file.
    # Saves ~3-10 min per false rebuild on AI assistants who lose track.
    # Opt-out: ICMG_REBUILD_FRESH_OFF=1.
    if [[ -z "${ICMG_REBUILD_FRESH_OFF:-}" && "$NCMD" =~ ^cmake[[:space:]]+--build ]]; then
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
    # files disagree (version.hpp != CMakeLists VERSION != icmg.rc).
    if [[ "$NCMD" =~ ^cmake[[:space:]]+--build ]]; then
        v_hpp=$(grep -E 'ICMG_VERSION = "' src/core/version.hpp 2>/dev/null | sed -E 's/.*"([^"]+)".*/\1/' | head -1)
        v_cml=$(grep -E '^project\(icmg VERSION' CMakeLists.txt 2>/dev/null | sed -E 's/.*VERSION ([0-9.]+).*/\1/' | head -1)
        v_rc=$(grep -E 'FileVersion' src/icmg.rc 2>/dev/null | sed -E 's/.*"([0-9.]+)".*/\1/' | head -1)
        if [[ -n "$v_hpp" && -n "$v_cml" && "$v_hpp" != "$v_cml" ]]; then
            block "ID=21" "version-drift: version.hpp=$v_hpp != CMakeLists=$v_cml"
        fi
        if [[ -n "$v_rc" && -n "$v_cml" && "$v_rc" != "$v_cml" ]]; then
            block "ID=22" "version-drift: icmg.rc=$v_rc != CMakeLists=$v_cml"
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
    # on `python -c "..."` for inline file edits - user's project rule is
    # Python-free. Refuse python -c entirely; file invocations still pass.
    # Override: ICMG_PYTHON_OFF=0.
    if [[ -z "${ICMG_PYTHON_OFF:-}" || "${ICMG_PYTHON_OFF:-}" != "0" ]]; then
        if [[ "$SCAN" =~ (^|[[:space:]])python3?[[:space:]]+-c([[:space:]]|$) ]]; then
            block "ID=24" "python -c blocked. Use icmg run sed/perl, native Edit tool, or write helper to tools/ first."
        fi
    fi


    # v1.37.0 Bash Phase 2: ICMG_NO_BASH=1 opt-in mode. Forces AI to use
    # icmg <subcmd> exclusively. Bash blocked unless cmd starts with `icmg `.
    # Override env: ICMG_NO_BASH=0 / unset.
    if [[ -n "${ICMG_NO_BASH:-}" && "${ICMG_NO_BASH:-}" == "1" ]]; then
        [[ "$NCMD" =~ ^[[:space:]]*icmg[[:space:]] ]] \
            || block "ID=25" "ICMG_NO_BASH=1 active. Use icmg <equivalent>. Coverage: icmg build/sed/awk/jq/zip/sha256/env/gh/mkdir/rmdir/mv/rm/slice/date/wc/git/grep/files/context/recall/pack/etc."
    fi


    # rm: long flags spell the same thing (--recursive --force).
    if [[ "$SCAN" =~ (^|[|\;\&[:space:]])[[:space:]]*rm[[:space:]]+(-[a-zA-Z]*(r[a-zA-Z]*f|f[a-zA-Z]*r)|.*--recursive.*--force|.*--force.*--recursive) ]]; then
        # The build-path allowlist must describe the TARGET, not merely appear
        # somewhere on the line: `rm -rf /important --exclude=build` and
        # `rm -rf ~/Documents # tmp` both used to pass on the stray word.
        #
        # 2026-10-15: EVERY target is checked (not just the first), and a
        # target passes when it lies INSIDE a build-ish dir (build/zipcheck,
        # not only a path ending in build/) or when git ignores it -- an
        # ignored path is by definition regenerable output. Absolute, ~, ..,
        # bare . or * never pass. The old end-anchored match refused
        # `rm -rf build/zipcheck` and forced file-by-file deletes (~5 turns).
        rm_args=$(printf '%s' "$SCAN" | sed -E 's/.*(^|[[:space:]])rm[[:space:]]+//; s/#.*//; s/[;&|].*//')
        rm_bad=""
        set -f
        for rm_t in $rm_args; do
            case "$rm_t" in -*) continue ;; esac
            rm_t="${rm_t#\"}"; rm_t="${rm_t%\"}"; rm_t="${rm_t#\'}"; rm_t="${rm_t%\'}"
            if [[ -z "$rm_t" || "$rm_t" == /* || "$rm_t" == "~"* || "$rm_t" =~ ^[A-Za-z]: \
                  || "$rm_t" =~ (^|/)\.\.(/|$) || "$rm_t" == "." || "$rm_t" == "./" || "$rm_t" == *"*"* ]]; then
                rm_bad="$rm_t"; break
            fi
            [[ "$rm_t" =~ (^|/)(build|dist|out|__pycache__|\.cache|tmp|temp|node_modules)(/|$) ]] && continue
            git check-ignore -q -- "$rm_t" 2>/dev/null && continue
            rm_bad="$rm_t"; break
        done
        set +f
        [[ -z "$rm_bad" ]] \
            || block "ID=20" "rm -rf blocked: '$rm_bad' is neither inside a build dir nor git-ignored. Delete files by name (rm a b), or add it to .gitignore first."
    fi
    if [[ "$SCAN_LC" =~ (rmdir[[:space:]]+/s|remove-item[[:space:]]+-recurse[[:space:]]+-force) ]]; then
        [[ "$SCAN_LC" =~ (build|dist|tmp|temp) ]] || block "ID=20" "Force-recursive-delete blocked on non-build paths."
    fi
    # Any shell can be the interpreter, and sudo may sit in front of it.
    [[ "$SCAN" =~ (curl|wget).*\|[[:space:]]*(sudo[[:space:]]+)?(ba|z|k|fi|da)?sh([[:space:]]|$) ]] && block "ID=21" "curl|bash blocked - remote code execution risk."
    [[ "$SCAN" =~ (kill[[:space:]]+-(9|SIGKILL)|taskkill[[:space:]]+/F.*(icmg|claude)) ]] && block "ID=22" "Force-kill of agent processes blocked."
fi
if [[ "$TOOL" == "Write" ]]; then
    [[ "$FILEPATH" =~ icmg-git-leash\.sh ]]    && block "ID=30" "Cannot overwrite leash script."
    [[ "$FILEPATH" =~ settings\.local\.json ]] && block "ID=31" "settings.local.json write blocked - hook removal requires user confirmation."
    [[ "$FILEPATH" =~ leash-allow ]] && block "ID=32" ".icmg/leash-allow is user-only. Ask the user to edit it."
fi
exit 0
)BASH";

}  // namespace icmg::cli
