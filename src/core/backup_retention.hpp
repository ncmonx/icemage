#pragma once
// backup_retention.hpp -- which snapshots `icmg backup prune` keeps. Pure.
#include <algorithm>
#include <ctime>
#include <string>
#include <vector>

namespace icmg::core {

// A snapshot whose note starts with this is never pruned automatically; it is
// the only way back from a one-time data cleanup. Delete the file by hand.
inline constexpr const char* kKeepNotePrefix = "[keep] ";

struct SnapshotAge {
    std::string id;
    std::time_t mtime = 0;
    std::string note;
};

struct RetentionTier {
    int  keep = 0;
    long secs_per_bucket = 1;
};

// `snaps` newest first. Keeps the newest snapshot of each time bucket per tier,
// plus `protect_id` (the one being restored) and every "[keep] " snapshot.
inline std::vector<bool> snapshotsToKeep(const std::vector<SnapshotAge>& snaps,
                                         const std::vector<RetentionTier>& tiers,
                                         std::time_t now,
                                         const std::string& protect_id = "") {
    std::vector<bool> keep(snaps.size(), false);
    for (const auto& t : tiers) {
        std::vector<long> seen;
        int kept = 0;
        for (size_t i = 0; i < snaps.size() && kept < t.keep; ++i) {
            const long bucket = (long)(now - snaps[i].mtime) / t.secs_per_bucket;
            if (std::find(seen.begin(), seen.end(), bucket) != seen.end()) continue;
            seen.push_back(bucket);
            keep[i] = true;
            ++kept;
        }
    }
    for (size_t i = 0; i < snaps.size(); ++i)
        if ((!protect_id.empty() && snaps[i].id == protect_id) ||
            snaps[i].note.rfind(kKeepNotePrefix, 0) == 0)
            keep[i] = true;
    return keep;
}

}  // namespace icmg::core
