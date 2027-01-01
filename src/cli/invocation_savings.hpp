#pragma once
// invocation_savings.hpp -- token savings read from the tool_invocations table.
//
// One definition for every `icmg savings` view (total, --per-cmd, --daily).
// "raw" and "saved" must come from the same estimator (bytes / 4); mixing in
// the saved_tokens column, which uses another estimator, gave totals above 100%.
#include "../core/db.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace icmg::cli {

inline constexpr int kBytesPerToken = 4;

// SQL for the bytes one row saved. saved_tokens only tells whether the row was
// filtered at all: `agent` rows hold prompt vs reply, and `budget record` may
// leave filtered_bytes at 0, so neither counts as a saving.
inline constexpr const char* kInvocationSavedBytes =
    "CASE WHEN saved_tokens > 0 AND raw_bytes > filtered_bytes "
    "THEN raw_bytes - filtered_bytes ELSE 0 END";

// Grouping expressions for invocationSavings().
inline constexpr const char* kInvocationsAll     = "'all'";
inline constexpr const char* kInvocationsByTool  = "tool_name";
inline constexpr const char* kInvocationsByDay   = "date(timestamp,'unixepoch')";

struct InvocationSavings {
    std::string group;
    int64_t calls = 0;
    int64_t raw_tokens = 0;
    int64_t saved_tokens = 0;
    int64_t actualTokens() const { return raw_tokens - saved_tokens; }
};

// Rows newer than `cutoff` (unix seconds), most saved first. Throws when the
// table is missing. `groupExpr` is one of the constants above, never user input.
inline std::vector<InvocationSavings> invocationSavings(
        core::Db& db, int64_t cutoff, const char* groupExpr) {
    std::vector<InvocationSavings> out;
    db.query(std::string("SELECT ") + groupExpr + " AS grp, COUNT(*), "
             "COALESCE(SUM(raw_bytes),0), "
             "COALESCE(SUM(" + kInvocationSavedBytes + "),0) AS saved "
             "FROM tool_invocations WHERE timestamp > ? "
             "GROUP BY grp ORDER BY saved DESC",
             {std::to_string(cutoff)},
             [&](const core::Row& r) {
                 if (r.size() < 4) return;
                 InvocationSavings s;
                 s.group        = r[0];
                 s.calls        = std::stoll(r[1]);
                 s.raw_tokens   = std::stoll(r[2]) / kBytesPerToken;
                 s.saved_tokens = std::stoll(r[3]) / kBytesPerToken;
                 out.push_back(s);
             });
    return out;
}

} // namespace icmg::cli
