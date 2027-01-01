#pragma once
// file_recall.hpp -- graph files shaped as recall results.
//
// `recall` used to find files through copies stored in memory; it now asks the
// graph. A file has no memory id, so id stays 0 and `source` holds its path.
#include "graph_store.hpp"
#include "../core/config.hpp"
#include "../imem/memory_node.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace icmg::graph {

inline constexpr int    kRecallFileHits    = 3;     // a pointer, not a listing
inline constexpr size_t kRecallFileContext = 100;   // bytes of context shown

inline std::vector<imem::MemoryNode> recallFiles(core::Db& db, const std::string& query) {
    std::vector<imem::MemoryNode> out;
    GraphStore store(db);
    // <root>/.icmg/data.db -> <root>
    const std::string root = std::filesystem::path(core::Config::instance().projectDbPath("."))
                                 .parent_path().parent_path().string();
    for (const auto& g : store.searchFiles(query, kRecallFileHits, root)) {
        imem::MemoryNode n;
        n.topic   = "file " + g.path;
        const bool blank = g.context.find_first_not_of(" \t\r\n") == std::string::npos;
        n.content = blank ? g.path : g.context;
        n.source  = g.path;
        n.zone    = g.zone;
        out.push_back(n);
    }
    return out;
}

// "Files (from the graph):" block, or "" when there are none.
inline std::string formatRecallFiles(const std::vector<imem::MemoryNode>& files) {
    if (files.empty()) return {};
    std::string out = "Files (from the graph):\n";
    for (const auto& f : files) {
        out += "  " + f.source;
        if (f.content != f.source) {
            std::string c = f.content.substr(0, kRecallFileContext);
            // Do not cut a UTF-8 character in half.
            if (c.size() < f.content.size())
                while (!c.empty() && ((unsigned char)f.content[c.size()] & 0xC0) == 0x80) c.pop_back();
            for (auto& ch : c) if (ch == '\n' || ch == '\r') ch = ' ';
            out += "  -- " + c;
        }
        out += "\n";
    }
    return out;
}

}  // namespace icmg::graph
