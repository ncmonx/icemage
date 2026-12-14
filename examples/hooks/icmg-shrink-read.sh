#!/usr/bin/env bash
# Phase 79: delegated to in-process `icmg hook pretooluse-read`.
# Replaces the previous shell chain (jq + stat + icmg summarize + icmg context)
# with a single forked process. Saves ~100-300ms per Read on cold-start overhead.
set -uo pipefail
[[ "${ICMG_NO_READ_HOOK:-0}" = "1" ]] && exit 0
command -v icmg >/dev/null 2>&1 || exit 0
exec icmg hook pretooluse-read
