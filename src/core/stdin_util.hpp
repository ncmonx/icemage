#pragma once
// Guarded stdin slurp. Reads all of stdin into a string, BUT returns empty
// immediately when stdin is an interactive TTY (no piped input). This prevents
// an indefinite block on `std::cin.rdbuf()` when a stdin-reading command is
// spawned without piped input — the root of icmg proc-accumulation hangs under
// hook-spawn burst (a hook fires `icmg hookio` etc. and the process blocks on
// stdin forever). Piped input (the normal hook path) is unaffected.
#include <cstdio>
#include <iostream>
#include <sstream>
#include <string>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// Only a real console counts: _isatty() is also true for the NUL device, so a
// process started with stdin=NUL (hook runners, background tasks) skipped even
// a redirected std::cin and read nothing. Reading NUL just hits EOF at once.
inline bool icmgStdinIsConsole() {
    DWORD mode = 0;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
}
#define ICMG_STDIN_ISATTY() (icmgStdinIsConsole())
#else
#include <unistd.h>
#define ICMG_STDIN_ISATTY() (isatty(fileno(stdin)) != 0)
#endif

namespace icmg::core {

inline std::string slurpStdinSafe() {
    if (ICMG_STDIN_ISATTY()) return "";  // interactive terminal -> no piped input, don't block
    std::ostringstream ss;
    ss << std::cin.rdbuf();
    return ss.str();
}

}  // namespace icmg::core
