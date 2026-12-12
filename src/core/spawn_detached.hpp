// 2026-06-06: fire-and-forget detached process launch (no wait, no capture).
// Used by auto-consolidate (#6) to run `icmg memory consolidate` in the
// background without blocking the foreground store.
#pragma once
#include <string>
#include <vector>

namespace icmg::core {
// Launch argv[0] with argv[1..] detached. Returns true if the spawn was issued
// (not whether the child succeeded). Caller must not depend on completion.
bool spawnDetached(const std::vector<std::string>& argv);

#ifndef _WIN32
// Call in a forked child before exec: point stdin/stdout/stderr at /dev/null.
// A detached child that keeps the caller's stdio holds the write end of any
// pipe the caller is being read through, so that reader never sees EOF (an
// `icmg init` run under safeExecShell hung forever once `rule-daemon start`
// left the daemon on its stdout pipe). Async-signal-safe: open + dup2 only.
void detachChildStdio();
#endif
}
