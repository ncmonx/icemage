#pragma once
#include "../core/db.hpp"
#include <filesystem>
#include <iosfwd>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace icmg::mcp {

using json = nlohmann::json;

class McpServer {
public:
    explicit McpServer(core::Db& db);

    // Main stdio loop. Reads newline-delimited JSON-RPC requests,
    // dispatches, writes responses. Returns when stdin closes.
    void run();

    // Public for unit tests — parses icmg:// URI, dispatches to relevant store,
    // returns JSON content. Throws on invalid scheme / missing record.
    json readResourceUri(const std::string& uri);

    // Returns the tools/list response JSON (callable for tests without stdin loop).
    // lazy=true: minimal schema + truncated description (<=160 chars + "...").
    // lazy=false: full schema + full description (existing behavior).
    json buildToolsListResponse(bool lazy) const;

    // Dispatch one JSON-RPC message; replies go to the output stream
    // (std::cout unless setOutput was called -- tests capture it).
    void handleRequest(const json& req);
    void setOutput(std::ostream& out) { out_ = &out; }

    // Skills extension roots (tests); default = skills::defaultRoots().
    void setSkillRoots(std::vector<std::filesystem::path> roots) {
        skillRoots_ = std::move(roots);
        skillRootsSet_ = true;
    }

private:
    core::Db& db_;
    bool initialized_ = false;
    std::ostream* out_;
    // Set while handling a stateless (2026-07-28) request: its version, so
    // sendResponse stamps resultType/_meta/cache hints on the result.
    std::string statelessVersion_;
    std::string currentMethod_;
    std::vector<std::filesystem::path> skillRoots_;
    bool skillRootsSet_ = false;

    void handleInitialize(const json& req);
    void handleDiscover(const json& req);
    void handleListTools(const json& req);
    void handleCallTool(const json& req);

    // Phase 23 Task 4: resources protocol.
    void handleListResources(const json& req);
    void handleReadResource(const json& req);

    // SEP-2640 skills extension (skills_ext.hpp).
    void handleSkills(const json& req, const std::string& method);
    std::vector<std::filesystem::path> skillRoots() const;

    void sendResponse(const json& id, const json& result);
    void sendError(const json& id, int code, const std::string& msg,
                   const json& data = nullptr);

    // A6: audit log
    void logAudit(const std::string& tool_name, const std::string& summary);

    // Ensure mcp_audit_log table exists
    void ensureAuditTable();
};

} // namespace icmg::mcp
