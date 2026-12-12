// v1.14.0: inject dedup impl. Thread-safe FNV1a hash + atomic set.

#include "inject_dedup.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <unordered_set>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace icmg::core::inject_dedup {

namespace {
std::mutex g_mu;
std::unordered_set<uint64_t> g_seen;

uint64_t fnv1a(const std::string& s) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 0x100000001b3ULL;
    }
    return h;
}
}  // namespace

bool seenBefore(const std::string& content) {
    if (content.empty()) return false;  // never dedup empties
    uint64_t h = fnv1a(content);
    std::lock_guard<std::mutex> lk(g_mu);
    auto [it, inserted] = g_seen.insert(h);
    return !inserted;  // true = was already present (dedup hit)
}

void resetSession() {
    std::lock_guard<std::mutex> lk(g_mu);
    g_seen.clear();
}

size_t uniqueCount() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_seen.size();
}

std::string onceMarkerName(const std::string& sessionId, const std::string& content) {
    if (sessionId.empty()) return "";
    std::string sid;
    for (char c : sessionId) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        sid += ok ? c : '_';
        if (sid.size() >= 80) break;
    }
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)fnv1a(content));
    return "icmg-once-" + sid + "-" + hex;
}

bool claimOnce(const std::string& dir, const std::string& sessionId,
               const std::string& content) {
    std::string name = onceMarkerName(sessionId, content);
    if (name.empty()) return true;                       // unscoped: always emit
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p = fs::path(dir) / name;
    if (fs::exists(p, ec)) return false;
    // O_EXCL = exclusive create: a concurrent hook that loses the race sees it
    // fail and stays quiet; any other I/O error fails open (emit).
#ifdef _WIN32
    int fd = _wopen(p.wstring().c_str(), _O_CREAT | _O_EXCL | _O_WRONLY, _S_IREAD | _S_IWRITE);
    if (fd >= 0) { _close(fd); return true; }
#else
    int fd = ::open(p.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd >= 0) { ::close(fd); return true; }
#endif
    return !fs::exists(p, ec);
}

}  // namespace icmg::core::inject_dedup
