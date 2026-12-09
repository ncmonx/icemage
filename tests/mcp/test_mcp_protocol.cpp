// MCP protocol negotiation: legacy initialize (<= 2025-11-25) and the
// stateless 2026-07-28 rules (server/discover, _meta protocolVersion,
// resultType + serverInfo stamps, -32022 for unknown versions).
#include "../test_main.hpp"
#include "../../src/mcp/protocol.hpp"
#include "../../src/mcp/server.hpp"
#include "../../src/core/db.hpp"
#include <nlohmann/json.hpp>
#include <sstream>
#include <string>

using json = nlohmann::json;
using namespace icmg;
namespace proto = icmg::mcp::protocol;

namespace {

// Send one request through a fresh server; return the parsed reply
// (null json when the server wrote nothing).
json roundTrip(const json& req) {
    core::Db db(":memory:");
    mcp::McpServer server(db);
    std::ostringstream out;
    server.setOutput(out);
    server.handleRequest(req);
    const std::string s = out.str();
    if (s.empty()) return json();
    return json::parse(s);
}

json statelessReq(const std::string& method, const std::string& version) {
    return {{"jsonrpc", "2.0"}, {"id", 7}, {"method", method},
            {"params", {{"_meta", {{proto::kMetaProtocolVersion, version}}}}}};
}

} // namespace

TEST("mcp protocol: latest is first in supported list") {
    ASSERT_EQ(proto::supportedVersions().front(), std::string(proto::kLatest));
    ASSERT_TRUE(proto::isSupported("2024-11-05"));
    ASSERT_FALSE(proto::isSupported("1999-01-01"));
}

TEST("mcp protocol: initialize echoes a supported legacy version") {
    json r = roundTrip({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                        {"params", {{"protocolVersion", "2025-06-18"}}}});
    ASSERT_EQ(r["result"]["protocolVersion"].get<std::string>(), std::string("2025-06-18"));
    ASSERT_EQ(r["result"]["serverInfo"]["name"].get<std::string>(), std::string("icmg"));
}

TEST("mcp protocol: initialize with unknown version offers newest legacy") {
    json r = roundTrip({{"jsonrpc", "2.0"}, {"id", 1}, {"method", "initialize"},
                        {"params", {{"protocolVersion", "2099-01-01"}}}});
    ASSERT_EQ(r["result"]["protocolVersion"].get<std::string>(),
              std::string(proto::kLatestLegacy));
}

TEST("mcp protocol: server/discover lists versions with cache hints") {
    json r = roundTrip(statelessReq("server/discover", proto::kLatest));
    const json& res = r["result"];
    ASSERT_EQ(res["supportedVersions"].size(), proto::supportedVersions().size());
    ASSERT_EQ(res["resultType"].get<std::string>(), std::string("complete"));
    ASSERT_TRUE(res["ttlMs"].is_number());
    ASSERT_EQ(res["cacheScope"].get<std::string>(), std::string("private"));
    ASSERT_TRUE(res["_meta"].contains(proto::kMetaServerInfo));
    ASSERT_TRUE(res["capabilities"].contains("tools"));
}

TEST("mcp protocol: unsupported _meta version -> -32022 with data") {
    json r = roundTrip(statelessReq("tools/list", "1999-01-01"));
    ASSERT_EQ(r["error"]["code"].get<int>(), proto::kErrUnsupportedProtocolVersion);
    ASSERT_EQ(r["error"]["data"]["requested"].get<std::string>(), std::string("1999-01-01"));
    ASSERT_TRUE(r["error"]["data"]["supported"].is_array());
}

TEST("mcp protocol: stateless tools/list is stamped") {
    json r = roundTrip(statelessReq("tools/list", proto::kLatest));
    const json& res = r["result"];
    ASSERT_TRUE(res.contains("tools"));
    ASSERT_EQ(res["resultType"].get<std::string>(), std::string("complete"));
    ASSERT_TRUE(res.contains("ttlMs"));
    ASSERT_TRUE(res["_meta"].contains(proto::kMetaServerInfo));
}

TEST("mcp protocol: legacy tools/list stays unstamped") {
    json r = roundTrip({{"jsonrpc", "2.0"}, {"id", 2}, {"method", "tools/list"}});
    const json& res = r["result"];
    ASSERT_TRUE(res.contains("tools"));
    ASSERT_FALSE(res.contains("resultType"));
    ASSERT_FALSE(res.contains("ttlMs"));
}

TEST("mcp protocol: stateless ping is not cacheable") {
    json r = roundTrip(statelessReq("ping", proto::kLatest));
    ASSERT_EQ(r["result"]["resultType"].get<std::string>(), std::string("complete"));
    ASSERT_FALSE(r["result"].contains("ttlMs"));
}

TEST("mcp protocol: notification with bad version gets no reply") {
    json req = statelessReq("notifications/cancelled", "1999-01-01");
    req.erase("id");
    json r = roundTrip(req);
    ASSERT_TRUE(r.is_null());
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
