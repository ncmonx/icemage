// McpServer handlers for the skills extension (SEP-2640): skills/list,
// skills/get and resources/read on skill:// URIs. Logic lives in
// skills_ext.cpp; this file only maps it onto JSON-RPC replies.
#include "server.hpp"
#include "skills_ext.hpp"
#include <stdexcept>

namespace icmg::mcp {

std::vector<std::filesystem::path> McpServer::skillRoots() const {
    return skillRootsSet_ ? skillRoots_ : skills::defaultRoots();
}

void McpServer::handleSkills(const json& req, const std::string& method) {
    json id = req.contains("id") ? req["id"] : nullptr;
    const json params = (req.contains("params") && req["params"].is_object())
                            ? req["params"] : json::object();
    try {
        const auto found = skills::scan(skillRoots());
        if (method == "skills/list") {
            sendResponse(id, skills::listResult(found));
            return;
        }
        if (!params.contains("uri") || !params["uri"].is_string()) {
            sendError(id, -32602, "Missing params.uri");
            return;
        }
        const std::string uri = params["uri"].get<std::string>();
        if (method == "skills/get") {
            auto p = skills::parseUri(uri);
            const skills::Skill* s = p ? skills::findSkill(found, p->name) : nullptr;
            if (!s || p->rel != skills::kSkillFile) {
                sendError(id, -32602, "Unknown skill: " + uri);
                return;
            }
            sendResponse(id, {{"skill", skills::entryJson(*s)}});
            return;
        }
        json content = skills::readContent(found, uri);  // resources/read
        sendResponse(id, {{"contents", json::array({content})}});
        logAudit("resource_read", "uri=" + uri.substr(0, 80));
    } catch (const std::invalid_argument& e) {
        sendError(id, -32602, std::string("skill resource: ") + e.what());
    } catch (const std::exception& e) {
        sendError(id, -32603, std::string("skills error: ") + e.what());
    }
}

} // namespace icmg::mcp
