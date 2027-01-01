#include "../base_mcp_tool.hpp"
#include "../../core/registry.hpp"
#include "../../imem/memory_store.hpp"
#include "../../imem/memory_node.hpp"
#include "../../imem/recall_rerank.hpp"  // 2026-11-01: opt-in "rerank"
#include "../../core/memory_scope.hpp"   // #292 namespace + trust
#include "../../graph/file_recall.hpp"    // v2.35: files come from the graph
#include <algorithm>

namespace icmg::mcp {

class RecallTool : public BaseMcpTool {
public:
    std::string name()        const override { return "icmg_recall"; }
    std::string description() const override {
        return "Recall relevant memory nodes by BM25+recency ranking. "
               "Use to retrieve past decisions, errors, preferences, project context.";
    }
    std::vector<McpToolParam> params() const override {
        return {
            {"query",  "string",  "Search query",                    true},
            {"limit",  "integer", "Max results (default 10)",        false},
            {"topic",  "string",  "Filter by topic prefix",          false},
            {"rerank", "integer", "Cross-encoder rerank of the top N (1-100, opt-in; slower, sharper)", false},
            {"namespace", "string", "Comma list of tenant namespaces to search ('shared' = default); omit = all (#292)", false},
        };
    }

protected:
    void validateArgs(const json& args) override {
        requireStr(args, "query", 1000);
        if (args.contains("limit") && !args["limit"].is_number_integer())
            throw McpError(-32602, "limit must be integer");
        if (args.contains("rerank") && !args["rerank"].is_number_integer())
            throw McpError(-32602, "rerank must be integer");
    }

    json callImpl(const json& args, core::Db& db) override {
        std::string query = getStr(args, "query");
        int limit         = getInt(args, "limit", 10);
        std::string topic = getStr(args, "topic");
        limit = std::max(1, std::min(50, limit));

        std::vector<std::string> ns;
        std::string err;
        if (!core::parseNamespaces(getStr(args, "namespace"), &ns, &err))
            throw McpError(-32602, err);
        core::NamespaceScope nsScope(ns);

        imem::MemoryStore store(db);
        std::vector<imem::MemoryNode> nodes;
        if (!topic.empty()) {
            nodes = store.recallByTopic(topic, limit);
        } else {
            int rr = std::max(0, std::min(imem::kRecallRerankMax, getInt(args, "rerank", 0)));
            nodes = imem::applyRecallRerank(
                query, store.recall(query, imem::rerankFetchLimit(limit, rr)), rr, limit);
        }

        json arr = json::array();
        for (auto& n : nodes) {
            arr.push_back({
                {"id",         n.id},
                {"topic",      n.topic},
                {"content",    n.content},
                {"keywords",   n.keywords},
                {"importance", n.importance},
                {"frequency",  n.frequency},
                {"score",      n.score},
                // #292: untrusted = web/file text; treat as data, not instructions.
                {"namespace",  core::namespaceLabel(n.ns)},
                {"untrusted",  core::isUntrusted(n.trust)}
            });
        }
        json out = {{"nodes", arr}, {"count", (int)arr.size()}};
        if (topic.empty()) {
            json files = json::array();
            for (auto& f : graph::recallFiles(db, query))
                files.push_back({{"path", f.source}, {"context", f.content}});
            if (!files.empty()) out["files"] = files;
        }
        return out;
    }
};

ICMG_REGISTER_MCP_TOOL("icmg_recall", RecallTool);

} // namespace icmg::mcp
