#pragma once
// graph_memory_copies.hpp -- find and remove graph file nodes that older
// versions copied into memory.
//
// Until v2.34 every `graph scan` / `graph update` wrote one memory row per
// scanned file so that `recall` could surface files. Nothing removed a row when
// its file went away: on this repo 32,768 of 36,565 memory rows were copies and
// 24,703 of those pointed at files no longer in the graph. Every recall loads
// and scores the whole table, so it took seconds instead of milliseconds.
// Files now come straight from the graph (GraphStore::searchFiles).
#include <string>

namespace icmg::core { class Db; }

namespace icmg::graph {

// True only for a row with the exact shape the old sync wrote:
//   topic    "graph <basename> <path ending in basename>"
//   keywords "... graph <basename>"
//   content  "<basename> ..."
// A real note whose topic merely starts with "graph " does not match.
bool isGraphCopy(const std::string& topic, const std::string& content,
                 const std::string& keywords);

// How many rows removeGraphCopies() would delete. Read-only.
int countGraphCopies(core::Db& db);

struct CopyCleanup {
    int removed = 0;
    std::string backup;   // snapshot taken before deleting; empty if none needed
    std::string error;    // set when nothing was removed because a step failed
};

// Deletes the copies. Writes a full DB snapshot to `backup_path` first and
// deletes nothing if that fails. Pinned rows and rows raised above the
// importance the sync used are kept. No copies -> no backup, no write.
CopyCleanup removeGraphCopies(core::Db& db, const std::string& backup_path);

// Snapshot path next to the project DB, in the folder `icmg backup` uses, so
// `icmg backup restore <id>` can undo the cleanup.
std::string copyCleanupBackupPath(const std::string& project_db_path);

}  // namespace icmg::graph
