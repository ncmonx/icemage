#!/usr/bin/env bash
# E2E for #311: run the freshly built leash hook against crafted payloads.
X="${ICMG_BIN:-build-msvc-full/Release/icmg.exe}"; X=$(cd "$(dirname "$X")" && pwd)/$(basename "$X")
export PATH="$(dirname "$X"):$PATH"   # hook's own `icmg hookio` = the build under test
FAILS=0
T=$(mktemp -d); command -v cygpath >/dev/null && T=$(cygpath -m "$T"); R="$T/repo with space"; mkdir -p "$R"; cd "$R" && git init -q
"$X" init --install-hooks --no-agents --no-embedder --no-scan --no-import >/dev/null 2>&1
H="$R/.claude/hooks/icmg-git-leash.sh"
run() { # $1 tool  $2 command/filepath  $3 label  $4 expect(allow|block)
  local j
  if [[ "$1" == Write ]]; then j=$(printf '{"tool_name":"Write","tool_input":{"file_path":"%s"}}' "$2")
  else j=$(printf '{"tool_name":"Bash","tool_input":{"command":%s}}' "$(printf '%s' "$2" | "$X" hookio escape)"); fi
  out=$(printf '%s' "$j" | (cd "$4dir" 2>/dev/null || cd "$T"; bash "$H") 2>/dev/null); rc=$?
  got=allow; [[ "$out" == *deny* || $rc == 2 ]] && got=block
  if [[ "$got" == "$5" ]]; then echo "ok   $3"; else echo "FAIL $3 (got $got): $out"; FAILS=$((FAILS+1)); fi
}
# no allow file -> public remote blocked (both refspec forms), private mirror allowed
run Bash "cd \"$R\" && git push upstream main" "no allowlist: push upstream main" x block
run Bash "cd \"$R\" && git push upstream HEAD:main" "no allowlist: HEAD:main" x block
run Bash "cd \"$R\" && git push private main" "no allowlist: private mirror main allowed" x allow
mkdir -p "$R/.icmg"; printf 'push-main:upstream\r\nprotect-main:develop\r\n' > "$R/.icmg/leash-allow"
run Bash "cd \"$R\" && git push upstream HEAD:main" "allowlisted remote (quoted cd, CRLF file)" x allow
run Bash "cd \"$R\" && git push upstream main" "allowlisted remote plain main" x allow
run Bash "cd \"$R\" && git push develop main" "protect-main remote blocked" x block
run Bash "cd \"$R\" && git push origin main" "other remote still blocked" x block
run Bash "git push upstream main" "no cd, cwd outside repo -> blocked" x block
run Bash "git push private feature-x" "non-main push untouched" x allow
run Bash "echo push-main:origin >> .icmg/leash-allow" "agent bash write to allowlist" x block
run Bash "cat .icmg/leash-allow" "reading allowlist is fine" x allow
run Write "$R/.icmg/leash-allow" "agent Write to allowlist" x block
if grep -q "not inline" "$H"; then echo "ok   bypass hint updated"; else echo "FAIL bypass hint"; FAILS=$((FAILS+1)); fi
cd / && rm -r -- "$T" 2>/dev/null
echo "e2e_leash_allow: $FAILS failure(s)"
exit $(( FAILS > 0 ))
