#include "hook_preserve.hpp"
#include "core/json_safe.hpp"

#include "../core/atomic_file.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <fstream>
#include <sstream>

namespace icmg::cli {

namespace fs = std::filesystem;

// git autocrlf checks hooks out with CRLF; the template is LF. Compare and
// hash on LF so a line-ending-only difference is not a "user edit" (an LF
// file hashes exactly as before, so recorded manifests stay valid).
std::string normalizeEol(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
        if (!(s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n')) out += s[i];
    return out;
}

std::string hookHash(const std::string& raw) {
    const std::string content = normalizeEol(raw);
    std::uint64_t h = 1469598103934665603ULL;          // FNV-1a offset basis
    for (unsigned char c : content) {
        h ^= c;
        h *= 1099511628211ULL;                         // FNV-1a prime
    }
    static const char* kHex = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) { out[i] = kHex[h & 0xF]; h >>= 4; }
    return out;
}

HookAction decideHookAction(bool exists, const std::string& current,
                            const std::string& tmpl,
                            const std::string& recorded_hash, bool overwrite,
                            bool keep_unrecorded) {
    if (!exists) return HookAction::Create;
    if (current == tmpl || normalizeEol(current) == normalizeEol(tmpl))
        return HookAction::Unchanged;
    if (!recorded_hash.empty() && hookHash(current) == recorded_hash)
        return HookAction::Upgrade;                    // pristine older template
    if (overwrite) return HookAction::BackupAndWrite;
    if (!recorded_hash.empty()) return HookAction::KeepUser;
    if (keep_unrecorded) return HookAction::KeepUser;  // #309: tracked / opted out
    return HookAction::BackupAndWrite;                 // legacy: no record yet
}

std::set<std::string> parseGitLsFiles(const std::string& out) {
    std::set<std::string> s;
    std::istringstream in(out);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty()) s.insert(line);
    }
    return s;
}

std::map<std::string, std::string> loadHookManifest(const fs::path& claude_dir) {
    std::map<std::string, std::string> m;
    std::ifstream in(claude_dir / kHookManifestName, std::ios::binary);
    if (!in) return m;
    std::stringstream ss;
    ss << in.rdbuf();
    try {
        auto j = nlohmann::json::parse(ss.str());
        if (j.is_object() && j.contains("files") && j["files"].is_object())
            for (auto& [k, v] : j["files"].items())
                if (v.is_string()) m[k] = v.get<std::string>();
    } catch (...) {
        m.clear();                                     // corrupt -> treat as legacy
    }
    return m;
}

bool saveHookManifest(const fs::path& claude_dir,
                      const std::map<std::string, std::string>& m) {
    nlohmann::json j;
    j["version"] = 1;
    j["note"] = "Hashes of hook files as last written by icmg init. "
                "Edited hooks are preserved on refresh (issue #281).";
    j["files"] = nlohmann::json::object();
    for (auto& [k, v] : m) j["files"][k] = v;
    std::string err;
    return core::writeFileAtomic(claude_dir / kHookManifestName, ::icmg::core::safeDump(j, 2) + "\n", &err);
}

}  // namespace icmg::cli
