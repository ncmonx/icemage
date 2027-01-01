// 2026-06-06: fire-and-forget detached process launch. See spawn_detached.hpp.
#include "spawn_detached.hpp"
#include "proc_tree.hpp"
#ifdef _WIN32
  #include <windows.h>
#else
  #include <fcntl.h>
  #include <unistd.h>
  #include <sys/types.h>
#endif
#include "win_api_utf8.hpp"  // createProcessUtf8 / moduleFileNameUtf8 (#285)

namespace icmg::core {

bool spawnDetached(const std::vector<std::string>& argv) {
    if (argv.empty()) return false;
#ifdef _WIN32
    // Build a quoted command line.
    std::string cmd;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (i) cmd += ' ';
        cmd += '"' + argv[i] + '"';
    }
    std::vector<char> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOA si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // #324: leave the caller's job object (safeExec puts children in one so a
    // timeout can kill the tree) -- a detached daemon must outlive that kill.
    // A job that forbids breakaway rejects the flag; retry without it.
    const DWORD base = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW;
    BOOL ok = icmg::core::createProcessUtf8(
        nullptr, buf.data(), nullptr, nullptr, FALSE,
        base | CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr, &si, &pi);
    if (!ok && GetLastError() == ERROR_ACCESS_DENIED)
        ok = icmg::core::createProcessUtf8(
            nullptr, buf.data(), nullptr, nullptr, FALSE,
            base, nullptr, nullptr, &si, &pi);
    if (!ok) return false;
    // v2.35: a timeout also kills by parent pid; the mark exempts this daemon.
    proc_tree::markDetached(pi.hProcess, pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        setsid();
        detachChildStdio();
        std::vector<char*> cargv;
        for (auto& a : argv) cargv.push_back(const_cast<char*>(a.c_str()));
        cargv.push_back(nullptr);
        execvp(cargv[0], cargv.data());
        _exit(127); // exec failed
    }
    return true; // parent
#endif
}

#ifndef _WIN32
void detachChildStdio() {
    int fd = open("/dev/null", O_RDWR);
    if (fd < 0) return;
    dup2(fd, STDIN_FILENO);
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    if (fd > STDERR_FILENO) close(fd);
}
#endif

} // namespace icmg::core
