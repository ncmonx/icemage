#include "proc_sample.hpp"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <winternl.h>
#  include <algorithm>
#  include <cstddef>
#  include <map>
#endif

namespace icmg::core {

#ifdef _WIN32
namespace {

// winternl.h hides the fields we need behind "Reserved"; this is the same
// layout with names.
struct ThreadInfo {
    LARGE_INTEGER kernel, user, create;
    ULONG         wait_time;
    PVOID         start;
    HANDLE        pid, tid;
    LONG          priority, base_priority;
    ULONG         switches, state, wait_reason;
};

struct ProcessInfo {
    ULONG          next_offset, thread_count;
    LARGE_INTEGER  private_ws;
    ULONG          hard_faults, thread_peak;
    ULONGLONG      cycles;
    LARGE_INTEGER  create, user, kernel;
    UNICODE_STRING image;
    LONG           base_priority;
    HANDLE         pid, parent;
    ULONG          handles, session;
    ULONG_PTR      key;
    SIZE_T         peak_virtual, virtual_size;
    ULONG          page_faults;
    SIZE_T         memory[9];
    LARGE_INTEGER  io[6];
    // ThreadInfo[thread_count] follows
};
static_assert(sizeof(ProcessInfo) == sizeof(SYSTEM_PROCESS_INFORMATION) ||
              sizeof(void*) == 4, "process layout");

constexpr ULONG    kStateWaiting = 5;
constexpr ULONG    kReasonSuspended = 5;
constexpr NTSTATUS kLengthMismatch = (NTSTATUS)0xC0000004L;
constexpr double   kTicksPerSecond = 1e7;   // FILETIME unit is 100 ns
constexpr int      kQueryTries = 6;         // the list may grow between calls

unsigned long pidOf(HANDLE h) { return (unsigned long)(ULONG_PTR)h; }

std::string lowerName(const UNICODE_STRING& u) {
    std::string out;
    for (size_t i = 0; u.Buffer && i < u.Length / sizeof(WCHAR); ++i) {
        const WCHAR c = u.Buffer[i];
        out += c >= L'A' && c <= L'Z' ? (char)(c + 32) : c < 128 ? (char)c : '?';
    }
    return out;
}

std::vector<std::byte> querySystemProcesses() {
    using Query = NTSTATUS(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query = ntdll ? reinterpret_cast<Query>(reinterpret_cast<void*>(
                                   GetProcAddress(ntdll, "NtQuerySystemInformation")))
                             : nullptr;
    if (!query) return {};
    std::vector<std::byte> buf(1u << 20);
    for (int i = 0; i < kQueryTries; ++i) {
        ULONG need = 0;
        const NTSTATUS st = query(5 /* SystemProcessInformation */, buf.data(),
                                  (ULONG)buf.size(), &need);
        if (st >= 0) return buf;
        if (st != kLengthMismatch) break;
        buf.resize((std::max)((size_t)need, buf.size()) * 2);
    }
    return {};
}

bool allSuspended(const ProcessInfo& p) {
    const auto* t = reinterpret_cast<const ThreadInfo*>(&p + 1);
    for (ULONG i = 0; i < p.thread_count; ++i)
        if (t[i].state != kStateWaiting || t[i].wait_reason != kReasonSuspended) return false;
    return p.thread_count > 0;
}

}  // namespace

std::vector<ProcSample> sampleProcesses(const std::vector<std::string>& names) {
    const auto buf = querySystemProcesses();
    if (buf.empty()) return {};

    std::vector<const ProcessInfo*> all;
    std::map<unsigned long, LONGLONG> created;
    for (const std::byte* at = buf.data();;) {
        const auto* p = reinterpret_cast<const ProcessInfo*>(at);
        all.push_back(p);
        created[pidOf(p->pid)] = p->create.QuadPart;
        if (p->next_offset == 0) break;
        at += p->next_offset;
    }

    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const LONGLONG now = ((LONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;

    std::vector<ProcSample> out;
    for (const auto* p : all) {
        ProcSample s;
        s.name = lowerName(p->image);
        if (std::find(names.begin(), names.end(), s.name) == names.end()) continue;
        s.pid = pidOf(p->pid);
        s.created = (uint64_t)p->create.QuadPart;
        s.cpu_s = (p->user.QuadPart + p->kernel.QuadPart) / kTicksPerSecond;
        s.age_s = (std::max)(0.0, (now - p->create.QuadPart) / kTicksPerSecond);
        // A "parent" younger than its child is a reused pid: the real one is gone.
        const auto parent = created.find(pidOf(p->parent));
        s.parent_alive = parent != created.end() && parent->second <= p->create.QuadPart;
        s.suspended = allSuspended(*p);
        out.push_back(s);
    }
    return out;
}

bool terminateSample(const ProcSample& p) {
    const HANDLE h = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, p.pid);
    if (!h) return false;
    FILETIME c{}, e{}, k{}, u{};
    const bool same = GetProcessTimes(h, &c, &e, &k, &u) != 0 &&
                      (((uint64_t)c.dwHighDateTime << 32) | c.dwLowDateTime) == p.created;
    const bool ok = same && TerminateProcess(h, 1) != 0;
    CloseHandle(h);
    return ok;
}

#else

std::vector<ProcSample> sampleProcesses(const std::vector<std::string>&) { return {}; }
bool terminateSample(const ProcSample&) { return false; }

#endif

}  // namespace icmg::core
