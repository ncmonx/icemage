#pragma once
// MCP protocol versions + the stateless 2026-07-28 request/result rules.
// One place for every version string, _meta key and error code the server
// uses. Pure functions over json -- unit-testable without the stdio loop.
//
// Two client styles are served side by side:
//   * legacy (<= 2025-11-25): initialize handshake, then plain requests.
//   * stateless (2026-07-28): no handshake; every request carries
//     params._meta["io.modelcontextprotocol/protocolVersion"]; results carry
//     resultType + _meta serverInfo; list results carry ttlMs + cacheScope.

#include <algorithm>
#include <optional>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace icmg::mcp::protocol {

using json = nlohmann::json;

inline constexpr const char* kLatest       = "2026-07-28";  // stateless
inline constexpr const char* kLatestLegacy = "2025-11-25";  // last with initialize

// Newest first. server/discover advertises this list as-is.
inline const std::vector<std::string>& supportedVersions() {
    static const std::vector<std::string> v = {
        "2026-07-28", "2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05"};
    return v;
}

inline constexpr const char* kMetaProtocolVersion = "io.modelcontextprotocol/protocolVersion";
inline constexpr const char* kMetaServerInfo      = "io.modelcontextprotocol/serverInfo";

inline constexpr int kErrUnsupportedProtocolVersion = -32022;

// Extensions declared under capabilities.extensions (SEP-2640 skills).
inline constexpr const char* kSkillsExtension = "io.modelcontextprotocol/skills";

// Cache hints for CacheableResult. Tool and resource lists are per-project
// and per-user, so they are never "public".
inline constexpr long long kListTtlMs    = 60'000;
inline constexpr const char* kCacheScope = "private";

inline bool isSupported(const std::string& v) {
    const auto& s = supportedVersions();
    return std::find(s.begin(), s.end(), v) != s.end();
}

// Version for a legacy initialize reply: echo the client's request when we
// speak it and it still has a handshake, else offer the newest legacy one
// (the client then decides whether to continue, per the old spec).
inline std::string negotiateInitialize(const json& req) {
    std::string asked;
    if (req.contains("params") && req["params"].is_object()) {
        const auto& p = req["params"];
        if (p.contains("protocolVersion") && p["protocolVersion"].is_string())
            asked = p["protocolVersion"].get<std::string>();
    }
    if (!asked.empty() && asked != kLatest && isSupported(asked)) return asked;
    return kLatestLegacy;
}

// params._meta protocolVersion of a stateless request, if any.
inline std::optional<std::string> requestVersion(const json& req) {
    if (!req.contains("params") || !req["params"].is_object()) return std::nullopt;
    const auto& p = req["params"];
    if (!p.contains("_meta") || !p["_meta"].is_object()) return std::nullopt;
    const auto& m = p["_meta"];
    if (!m.contains(kMetaProtocolVersion) || !m[kMetaProtocolVersion].is_string())
        return std::nullopt;
    return m[kMetaProtocolVersion].get<std::string>();
}

inline json unsupportedVersionData(const std::string& requested) {
    return {{"supported", supportedVersions()}, {"requested", requested}};
}

inline json serverInfo(const std::string& version) {
    return {{"name", "icmg"}, {"version", version}};
}

inline json capabilities() {
    return {
        {"tools",     {{"listChanged", false}}},
        {"resources", {{"subscribe", false}, {"listChanged", false}}},
        {"extensions", {{kSkillsExtension, json::object()}}},
    };
}

// Stamp a stateless result: resultType + serverInfo in _meta (kept if the
// handler already set _meta), and cache hints when the result is a list.
inline void stampStateless(json& result, const std::string& version, bool cacheable) {
    if (!result.is_object()) return;
    if (!result.contains("resultType")) result["resultType"] = "complete";
    if (!result.contains("_meta") || !result["_meta"].is_object()) result["_meta"] = json::object();
    result["_meta"][kMetaServerInfo] = serverInfo(version);
    if (cacheable) {
        if (!result.contains("ttlMs"))      result["ttlMs"] = kListTtlMs;
        if (!result.contains("cacheScope")) result["cacheScope"] = kCacheScope;
    }
}

// Methods whose results are CacheableResult in 2026-07-28.
inline bool isCacheableMethod(const std::string& m) {
    return m == "server/discover" || m == "tools/list" || m == "resources/list" ||
           m == "resources/read" || m == "prompts/list" || m == "resources/templates/list" ||
           m == "skills/list" || m == "skills/get";
}

inline json discoverResult(const std::string& serverVersion) {
    json r = {
        {"supportedVersions", supportedVersions()},
        {"capabilities", capabilities()},
    };
    stampStateless(r, serverVersion, /*cacheable=*/true);
    return r;
}

} // namespace icmg::mcp::protocol
