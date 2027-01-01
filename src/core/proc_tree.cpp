// v2.35: parent-pid tree walk for timeouts. See proc_tree.hpp.
#include "proc_tree.hpp"

#include <set>
#include <string>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <tlhelp32.h>
#endif

namespace icmg::core::proc_tree {

std::vector<Pid> selectDescendants(const std::vector<PidPair>& procs,
                                   const std::vector<Pid>& roots,
                                   const std::function<bool(Pid, Pid)>& accept) {
    std::set<Pid> seen(roots.begin(), roots.end());
    std::vector<Pid> queue(roots), out;
    for (size_t i = 0; i < queue.size(); ++i) {
        const Pid parent = queue[i];
        for (const auto& p : procs) {
            if (p.second != parent || p.first == 0 || seen.count(p.first)) continue;
            if (!accept(p.first, parent)) continue;
            seen.insert(p.first);
            queue.push_back(p.first);
            out.push_back(p.first);
        }
    }
    return out;
}

#ifdef _WIN32

namespace {
constexpr wchar_t kDetachedPrefix[] = L"Local\\icmg-detached-";
// Re-walks after a kill, for children started between snapshot and kill.
constexpr int kKillRounds = 3;

std::wstring detachedName(Pid pid) { return kDetachedPrefix + std::to_wstring(pid); }

std::vector<PidPair> snapshot() {
    std::vector<PidPair> out;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        out.emplace_back(pe.th32ProcessID, pe.th32ParentProcessID);
    CloseHandle(snap);
    return out;
}

// 0 = unknown.
unsigned long long createdAt(Pid pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    FILETIME c{}, e{}, k{}, u{};
    const bool ok = GetProcessTimes(h, &c, &e, &k, &u) != 0;
    CloseHandle(h);
    return ok ? ((unsigned long long)c.dwHighDateTime << 32) | c.dwLowDateTime : 0;
}

// A parent pid is never cleared when the parent exits, so a reused pid can
// look like the parent of an older, unrelated process.
bool reallyChild(Pid pid, Pid parent) {
    const auto c = createdAt(pid), p = createdAt(parent);
    return c != 0 && p != 0 && c >= p;
}
}  // namespace

bool markDetached(void* process, Pid pid) {
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, detachedName(pid).c_str());
    if (!ev) return false;
    HANDLE remote = nullptr;
    const bool ok = DuplicateHandle(GetCurrentProcess(), ev, (HANDLE)process, &remote,
                                    0, FALSE, DUPLICATE_SAME_ACCESS) != 0;
    CloseHandle(ev);
    return ok;
}

bool isDetached(Pid pid) {
    HANDLE ev = OpenEventW(SYNCHRONIZE, FALSE, detachedName(pid).c_str());
    if (!ev) return false;
    CloseHandle(ev);
    return true;
}

Descendants::Descendants(Pid root) : root_(root) { collect(); }

Descendants::~Descendants() {
    for (void* h : handles_) CloseHandle((HANDLE)h);
}

bool Descendants::collect() {
    std::vector<Pid> roots(pids_);
    roots.push_back(root_);
    const Pid self = GetCurrentProcessId();
    const auto found = selectDescendants(snapshot(), roots, [self](Pid pid, Pid parent) {
        return pid != self && reallyChild(pid, parent) && !isDetached(pid);
    });
    bool added = false;
    for (Pid pid : found) {
        HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
        if (!h) continue;
        pids_.push_back(pid);
        handles_.push_back(h);
        added = true;
    }
    return added;
}

void Descendants::kill(unsigned exit_code) {
    size_t done = 0;
    for (int round = 0; round < kKillRounds; ++round) {
        for (; done < handles_.size(); ++done)
            TerminateProcess((HANDLE)handles_[done], exit_code);
        if (!collect()) break;
    }
    for (; done < handles_.size(); ++done)
        TerminateProcess((HANDLE)handles_[done], exit_code);
}

#endif

}  // namespace icmg::core::proc_tree
