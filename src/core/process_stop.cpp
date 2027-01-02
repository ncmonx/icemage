#include "process_stop.hpp"

#include <cctype>
#include <cerrno>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include "win_utf8.hpp"
#else
#  include <signal.h>
#  include <sys/types.h>
#endif

namespace fs = std::filesystem;

namespace icmg::core {

namespace {

bool startsWithCi(const std::string& s, const std::string& prefix) {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (std::tolower((unsigned char)s[i]) != std::tolower((unsigned char)prefix[i]))
            return false;
    return true;
}

}  // namespace

#ifdef _WIN32

bool processRunning(int64_t pid) {
    if (pid <= 0) return false;
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    const bool running = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return running;
}

std::string processImageName(int64_t pid) {
    if (pid <= 0) return "";
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, (DWORD)pid);
    if (!h) return "";
    wchar_t buf[MAX_PATH * 4];
    DWORD n = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    const bool ok = QueryFullProcessImageNameW(h, 0, buf, &n) != FALSE;
    CloseHandle(h);
    if (!ok) return "";
    const std::wstring full(buf, n);
    const size_t cut = full.find_last_of(L"/\\");
    return wideToUtf8(cut == std::wstring::npos ? full : full.substr(cut + 1));
}

StopState stopProcess(int64_t pid, int wait_ms) {
    if (!processRunning(pid)) return StopState::NotRunning;
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, (DWORD)pid);
    if (!h) {
        const DWORD err = GetLastError();
        if (!processRunning(pid)) return StopState::Stopped;  // exited meanwhile
        return err == ERROR_ACCESS_DENIED ? StopState::Denied : StopState::StillRunning;
    }
    // Fails when the process is already exiting; the wait below is what counts.
    (void)TerminateProcess(h, 1);
    const bool gone = WaitForSingleObject(h, (DWORD)wait_ms) == WAIT_OBJECT_0;
    CloseHandle(h);
    return gone ? StopState::Stopped : StopState::StillRunning;
}

#else

bool processRunning(int64_t pid) {
    if (pid <= 0) return false;
    return ::kill((pid_t)pid, 0) == 0 || errno == EPERM;
}

std::string processImageName(int64_t pid) {
    // Linux only; elsewhere the name stays unknown.
    std::ifstream f("/proc/" + std::to_string(pid) + "/comm");
    std::string name;
    std::getline(f, name);
    return name;
}

StopState stopProcess(int64_t pid, int wait_ms) {
    if (!processRunning(pid)) return StopState::NotRunning;
    if (::kill((pid_t)pid, SIGTERM) != 0) {
        if (errno == EPERM) return StopState::Denied;
        return processRunning(pid) ? StopState::StillRunning : StopState::Stopped;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    while (processRunning(pid)) {
        if (std::chrono::steady_clock::now() >= deadline) return StopState::StillRunning;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return StopState::Stopped;
}

#endif

StopState stopFromPidFile(const std::string& pid_file, const std::string& name_prefix,
                          int64_t& pid_out, int wait_ms) {
    pid_out = 0;
    std::error_code ec;
    if (!fs::exists(pid_file, ec)) return StopState::NotRunning;
    {
        std::ifstream f(pid_file);
        long long pid = 0;
        if (!(f >> pid) || pid <= 0) return StopState::BadPidFile;
        pid_out = pid;
    }

    StopState st = StopState::NotRunning;
    if (processRunning(pid_out)) {
        const std::string image = processImageName(pid_out);
        st = (!image.empty() && !startsWithCi(image, name_prefix))
                 ? StopState::NotOurs
                 : stopProcess(pid_out, wait_ms);
    }
    // Keep the file while the process lives, so `status` still finds it.
    if (st != StopState::Denied && st != StopState::StillRunning) fs::remove(pid_file, ec);
    return st;
}

}  // namespace icmg::core
