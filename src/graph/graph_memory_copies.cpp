#include "graph_memory_copies.hpp"

#include "../core/backup_retention.hpp"
#include "../core/db.hpp"
#include "../core/memory_visibility.hpp"
#include "../imem/memory_store.hpp"

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace icmg::graph {

namespace {

const std::string kTopicPrefix = "graph ";
constexpr int kSyncImportance = 1;   // what the old sync stored

bool startsWith(const std::string& s, const std::string& p) {
    return s.compare(0, p.size(), p) == 0;
}

bool endsWith(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

// File name of "graph <base> <path>", or "" when the topic has another shape.
// The name itself may contain spaces, so every split point is tried.
std::string copiedBasename(const std::string& topic) {
    if (!startsWith(topic, kTopicPrefix)) return {};
    const std::string rest = topic.substr(kTopicPrefix.size());
    for (size_t i = rest.find(' '); i != std::string::npos; i = rest.find(' ', i + 1)) {
        const std::string base = rest.substr(0, i);
        const std::string path = rest.substr(i + 1);
        const size_t slash = path.find_last_of("/\\");
        const std::string file = slash == std::string::npos ? path : path.substr(slash + 1);
        if (!base.empty() && file == base) return base;
    }
    return {};
}

int toInt(const std::string& s) {
    try { return std::stoi(s); } catch (...) { return 0; }
}

// Rows the cleanup may delete, for every account: derived rows, not anyone's
// notes. Pinned or raised rows are left out.
std::vector<std::string> removableCopyIds(core::Db& db) {
    core::SeeAllAuthorsScope all_authors(true);
    std::vector<std::string> ids;
    db.query("SELECT id, topic, content, keywords, pinned, importance"
             " FROM " ICMG_VISIBLE_MEMORY " WHERE topic LIKE 'graph %'", {},
             [&](const core::Row& r) {
                 if (r.size() < 6 || !isGraphCopy(r[1], r[2], r[3])) return;
                 if (toInt(r[4]) != 0 || toInt(r[5]) > kSyncImportance) return;
                 ids.push_back(r[0]);
             });
    return ids;
}

}  // namespace

int countGraphCopies(core::Db& db) { return (int)removableCopyIds(db).size(); }

bool isGraphCopy(const std::string& topic, const std::string& content,
                 const std::string& keywords) {
    const std::string base = copiedBasename(topic);
    return !base.empty() && endsWith(keywords, " graph " + base) &&
           startsWith(content, base + " ");
}

std::string copyCleanupBackupPath(const std::string& project_db_path) {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
    return (fs::path(project_db_path).parent_path() / "backups" /
            (std::string(stamp) + ".db")).string();
}

CopyCleanup removeGraphCopies(core::Db& db, const std::string& backup_path) {
    CopyCleanup out;
    try {
        const std::vector<std::string> ids = removableCopyIds(db);
        if (ids.empty()) return out;

        fs::create_directories(fs::path(backup_path).parent_path());
        db.run("VACUUM INTO ?", {backup_path});   // throws -> nothing is deleted
        out.backup = backup_path;
        std::ofstream(backup_path + ".note") << core::kKeepNotePrefix
                                             << "before removing graph copies from memory\n";

        db.run(core::kBeginWrite);
        try {
            for (const auto& id : ids) db.run("DELETE FROM memory_nodes WHERE id=?", {id});
            db.run("COMMIT");
        } catch (...) {
            db.run("ROLLBACK");
            throw;
        }
        out.removed = (int)ids.size();
        imem::MemoryStore::flushRecallCache();
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    return out;
}

}  // namespace icmg::graph
