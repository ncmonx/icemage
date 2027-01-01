#pragma once
#include "memory_node.hpp"
#include "../core/db.hpp"
#include <string>
#include <vector>
#include <unordered_map>
#include <stdexcept>

namespace icmg::core { class RecallCache; }   // ram-brain fwd decl

namespace icmg::imem {

class DuplicateError : public std::runtime_error {
public:
    explicit DuplicateError(const std::string& msg) : std::runtime_error(msg) {}
    int64_t existing_id = 0;
};

class MemoryStore {
public:
    explicit MemoryStore(core::Db& db);

    // Store new node. Throws DuplicateError if too similar (use force=true to bypass).
    int64_t store(const MemoryNode& node, bool force = false);

    // ram-brain: process-local hot recall cache (shared via daemon when up).
    // Exposed for the governor + tests. Epoch bumps on any write -> old keys
    // become un-findable (global flush invalidation).
    static core::RecallCache& recallCache();
    static std::int64_t& recallEpoch();
    // For code that changes memory_nodes without going through this class.
    static void flushRecallCache();

    // Update content of existing node.
    bool update(int64_t id, const std::string& content, const std::string& keywords = "");

    // Soft-delete (sets deleted_at). Returns false if not found.
    bool remove(int64_t id);

    // Restore soft-deleted node.
    bool restore(int64_t id);

    // Bi-temporal (feature #5, Graphiti pattern): mark a live fact as superseded
    // by a newer one. Sets invalidated_at=now + superseded_by=<newId>, but keeps
    // the row so history stays queryable. Recall (all()) then skips it. Returns
    // false if the id is unknown or already invalidated.
    bool invalidate(int64_t id, int64_t supersededBy = 0);

    // History view: all non-deleted facts INCLUDING invalidated ones (all()
    // returns only live). For time-travel / audit queries.
    std::vector<MemoryNode> allIncludingInvalidated() const;

    // ---- Causal-fact retrieval (feature #1) ------------------------------
    // Typed causal edges between facts, layered OVER BM25 recall (not replacing
    // it). A recall hit can pull in causally-linked facts via a 1-hop walk, so a
    // fact that doesn't lexically match the query still surfaces when it
    // caused/enabled a fact that does. Deterministic, no LLM.
    struct CausalEdge {
        int64_t     src = 0;
        int64_t     dst = 0;
        std::string relation;      // caused_by | enables | blocks | related_to | ...
        int64_t     created_at = 0;
    };

    // Create a typed causal edge src --relation--> dst. Idempotent for the same
    // (src,dst,relation) triple. Returns false only on a hard DB error.
    bool linkCausal(int64_t src, int64_t dst, const std::string& relation = "related_to");

    // Edges touching `id`. outgoing=true -> edges where src==id (id -> others);
    // outgoing=false -> edges where dst==id (others -> id).
    std::vector<CausalEdge> causalNeighbors(int64_t id, bool outgoing = true) const;

    // BM25 recall + 1-hop causal expansion: after ranking, append the outgoing
    // causal neighbors of each hit (deduped, live only). Plain recall order is
    // preserved; expanded facts follow. No edges == plain recall.
    std::vector<MemoryNode> recallCausal(const std::string& query, int limit = 10);

    // Two-tier scheduling (feature #3): probe with the cheap BM25 pass, then
    // escalate to the expensive semantic tier ONLY when the cheap pass looks
    // weak (see retrieval_tier.hpp). Saves the ~5-6s ONNX cold-load on the
    // common case where lexical recall already nails it.
    std::vector<MemoryNode> recallAuto(const std::string& query, int limit = 10);

    // Hard-delete all nodes deleted more than days_old days ago.
    int purge(int days_old = 30);

    // Ranked recall via BM25 + recency + importance. Skips deleted + expired.
    std::vector<MemoryNode> recall(const std::string& query,
                                   int limit    = 10,
                                   bool fuzzy   = false);

    // v1.1.0 Task 4: diff-aware recall. When `unseen_in_session` is non-empty,
    // excludes nodes whose `last_returned_session` already equals that string;
    // after returning matches, stamps them with the session id so a second
    // call in the same session returns nothing (or fewer).
    std::vector<MemoryNode> recallUnseen(const std::string& query,
                                          const std::string& session_id,
                                          int  limit = 10,
                                          bool fuzzy = false);

    // Zone-scoped recall: corpus restricted to nodes with matching zone before BM25 fit.
    // Sharper IDF + faster on large stores.
    std::vector<MemoryNode> recallInZone(const std::string& query,
                                          const std::string& zone,
                                          int limit  = 10,
                                          bool fuzzy = false);

    // Recall filtered by topic prefix.
    std::vector<MemoryNode> recallByTopic(const std::string& topic, int limit = 10);

    // Phase 23: hybrid BM25 + semantic recall.
    //   alpha=1.0 -> pure BM25 (default behavior)
    //   alpha=0.0 -> pure cosine (vec only)
    //   default 0.5 -> 50/50 blend
    // Falls back silently to BM25 if no embeddings available.
    std::vector<MemoryNode> recallSemantic(const std::string& query,
                                           int    limit = 10,
                                           double alpha = 0.5);

    // Bump frequency + update last_used.
    void bumpFrequency(int64_t id);

    // Observed-reuse signal (2026-11-12): the agent explicitly fetched these
    // ids (recall --get). Each distinct id is bumped once per call.
    void markReused(const std::vector<int64_t>& ids);

    // Get single node by id (including deleted).
    MemoryNode get(int64_t id) const;

    // All non-deleted nodes (for scorer corpus).
    std::vector<MemoryNode> all() const;

    // 2026-08-25 brain v2.22 #1: time-travel view (Zep/Graphiti pattern).
    // Point-in-time corpus: what did we believe AT epoch T?
    //   visible = valid_from(<=created_at fallback) <= T
    //             AND (invalidated_at == 0 OR invalidated_at > T)
    // Soft-deleted nodes stay hidden at any T. Pure SQL, no LLM.
    std::vector<MemoryNode> allAsOf(int64_t as_of_epoch) const;

    // BM25-ranked recall over the as-of corpus. No cache (historical queries
    // are rare), no frequency bump (reading the past must not mutate ranking).
    std::vector<MemoryNode> recallAsOf(const std::string& query,
                                       int64_t as_of_epoch,
                                       int limit = 10);

    // 2026-10-29: hybrid BM25+cosine recall over the as-of view (bench-recall
    // --dataset --semantic). Side-effect free like recallAsOf; alpha=1 or no
    // embedder -> identical to recallAsOf ranking.
    std::vector<MemoryNode> recallSemanticAsOf(const std::string& query,
                                               int64_t as_of_epoch,
                                               int limit = 10,
                                               double alpha = 0.5);

    // Save query to history.
    void logQuery(const std::string& query, int result_count);
    // Gap #5: overload that also records an estimated token metric for the
    // recall result set, so memory-history is a meter not just a text log.
    void logQuery(const std::string& query, int result_count, int64_t tokens);

    // Recent queries (deduped by query text — collapses the hook+agent
    // double-logging so the same recall isn't listed twice).
    std::vector<std::string> queryHistory(int limit = 20) const;

    // Gap #5: deduped recall history with metrics. Each distinct query is one
    // row carrying how many times it was logged (count) and the summed token
    // metric, newest occurrence first.
    struct QueryHistoryRow {
        std::string query;
        int64_t     count   = 0;   // how many times this query was logged
        int64_t     tokens  = 0;   // summed estimated recall-result tokens
        int64_t     last_ts = 0;   // most-recent created_at
    };
    std::vector<QueryHistoryRow> queryHistoryDetailed(int limit = 20) const;

private:
    core::Db& db_;

    // v1.1.0 Task 3: in-memory embed cache.
    // Lazily populated by recallSemantic — avoids per-query DB roundtrip
    // for vec fetch. Cleared on store() to stay coherent with writes.
    mutable std::unordered_map<int64_t, std::vector<float>> embed_cache_;
    mutable bool embed_cache_warmed_ = false;
    void warmEmbedCache(int dim) const;
    // Shared BM25+cosine blend (recallSemantic + recallSemanticAsOf). No side effects.
    std::vector<MemoryNode> hybridRerank(const std::string& query,
                                         std::vector<MemoryNode> cand,
                                         int limit, double alpha,
                                         bool* reranked) const;

    MemoryNode rowToNode(const core::Row& row) const;
    std::vector<MemoryNode> findSimilar(const std::string& topic,
                                         const std::string& content,
                                         double threshold = 0.85) const;
    double jaccardSimilarity(const std::string& a, const std::string& b) const;
    void   syncKeywords(int64_t id, const std::string& keywords);
    int64_t nowEpoch() const;
};

} // namespace icmg::imem
