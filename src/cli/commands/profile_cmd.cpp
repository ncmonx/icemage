// `icmg profile` — zoned profile/skill store in the exe-dir persona DB (cross-project).
//   profile add --zone Z --key K [--kind skill|note|profile] --content "..."
//   profile get --zone Z --key K
//   profile list --zone Z
//   profile search "<query>"
//   profile forget --zone Z --key K
// Content-neutral capability: stores whatever text the user supplies.
#include "../base_command.hpp"
#include "core/json_safe.hpp"
#include "../../core/registry.hpp"
#include "../../core/persona_db.hpp"
#include "../../core/global_db.hpp"
#include "../../core/profile_store.hpp"
#include "../../core/prompt_history.hpp"
#include "../../core/prompt_cluster.hpp"   // qa-frequent: cluster recurring prompts
#include "../../core/profile_key.hpp"   // normalizeZone for consistent display (#9)
#include "../../core/user_identity.hpp"
#include "../persona_surface.hpp"   // per-prompt cross-project rule surfacing
#include <nlohmann/json.hpp>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace icmg::cli {

class ProfileCommand : public BaseCommand {
public:
    std::string name() const override { return "profile"; }
    std::string description() const override { return "Zoned profile/skill store (persona DB)"; }
    void usage() const override {
        std::cout << "Usage: icmg profile add|get|list|search|forget "
                     "[--zone Z --key K --kind skill|note|profile --content ...]\n";
    }

    int run(const std::vector<std::string>& args) override {
        if (args.empty()) { usage(); return 1; }
        const std::string sub = args[0];
        std::string user = core::currentUser();
        core::Db& db = core::personaDbAvailable() ? core::personaDb()
                                                  : core::GlobalDb::instance().db();
        core::ProfileStore ps(db);

        std::string zone, key, kind = "profile", content, query, prompt, response, source = "unknown";
        double minScore = 0.4;  // qa-suggest reuse gate
        for (size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--zone" && i + 1 < args.size()) zone = args[++i];
            else if (args[i] == "--key" && i + 1 < args.size()) key = args[++i];
            else if (args[i] == "--kind" && i + 1 < args.size()) kind = args[++i];
            else if (args[i] == "--content" && i + 1 < args.size()) content = args[++i];
            else if (args[i] == "--source" && i + 1 < args.size()) source = args[++i];
            else if (args[i] == "--prompt" && i + 1 < args.size()) prompt = args[++i];
            else if (args[i] == "--response" && i + 1 < args.size()) response = args[++i];
            else if (args[i] == "--min" && i + 1 < args.size()) { try { minScore = std::stod(args[++i]); } catch (...) {} }
            else if ((sub == "search" || sub == "qa-find" || sub == "qa-suggest" || sub == "surface") && !args[i].empty() && args[i][0] != '-') query = args[i];
        }
        if (minScore < 0.0) minScore = 0.0;
        if (minScore > 1.0) minScore = 1.0;

        // ---- prompt->response history (T6) ----
        if (sub == "qa-add") {
            if (prompt.empty() || response.empty()) { std::cerr << "need --prompt and --response\n"; return 1; }
            core::PromptHistory ph(db);
            ph.record(user, zone, prompt, response);
            std::cout << "[profile qa-add] " << core::normalizeZone(zone)
                      << ": prompt recorded.\n";
            return 0;
        }
        if (sub == "qa-find") {
            bool js = false;
            for (const auto& a : args) if (a == "--json") js = true;
            core::PromptHistory ph(db);
            std::string exact;
            if (ph.recallExact(user, zone, query, exact)) {
                if (js) {
                    nlohmann::json o = {{"match", "exact"}, {"response", exact}};
                    std::cout << ::icmg::core::safeDump(o, 2) << "\n";
                } else {
                    std::cout << "[exact] " << exact << "\n";
                }
                return 0;
            }
            auto hits = ph.findSimilar(user, query, 5);
            if (js) {
                nlohmann::json arr = nlohmann::json::array();
                for (const auto& h : hits)
                    arr.push_back({{"match", "similar"}, {"prompt", h.prompt},
                                   {"response", h.response}});
                std::cout << ::icmg::core::safeDump(arr, 2) << "\n";
                return 0;
            }
            if (hits.empty()) { std::cout << "(no similar prompt in history)\n"; return 0; }
            for (auto& h : hits)
                std::cout << "  ~ " << h.prompt.substr(0, 60) << " => "
                          << h.response.substr(0, 80) << "\n";
            return 0;
        }
        if (sub == "qa-frequent") {
            bool js = false; int minCount = 2;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--json") js = true;
                else if (args[i] == "--count" && i + 1 < args.size()) {
                    try { minCount = std::stoi(args[++i]); } catch (...) {}
                }
            }
            if (minCount < 2) minCount = 2;
            core::PromptHistory ph(db);
            auto rows = ph.listZone(user, zone, 500);  // empty zone = all zones
            std::vector<std::string> prompts;
            prompts.reserve(rows.size());
            for (const auto& r : rows) {
                // Skip internal/system zones (_mode, _passphrase, _style, ...) -- those
                // are machinery, not user prompts to promote into a skill.
                if (!r.zone.empty() && r.zone[0] == '_') continue;
                prompts.push_back(r.prompt);
            }
            auto clusters = core::clusterSimilar(prompts, 0.5);
            if (js) {
                nlohmann::json arr = nlohmann::json::array();
                for (const auto& c : clusters)
                    if (static_cast<int>(c.members.size()) >= minCount)
                        arr.push_back({{"count", c.members.size()},
                                       {"representative", c.representative}});
                std::cout << ::icmg::core::safeDump(arr, 2) << "\n";
                return 0;
            }
            int shown = 0;
            for (const auto& c : clusters) {
                if (static_cast<int>(c.members.size()) < minCount) continue;
                std::cout << "[" << c.members.size() << "x] " << c.representative << "\n";
                ++shown;
            }
            if (!shown)
                std::cout << "(no recurring prompt pattern (>=" << minCount
                          << ") yet -- keep working; auto-record builds it up)\n";
            else
                std::cout << "-> promote a pattern to a skill: icmg profile add --zone skills "
                             "--key <name> --kind skill --content \"...\"\n";
            return 0;
        }
        if (sub == "qa-suggest") {
            bool js = false;
            for (const auto& a : args) if (a == "--json") js = true;
            if (query.empty()) { std::cerr << "need a prompt: icmg profile qa-suggest \"<prompt>\" [--min N]\n"; return 1; }
            core::PromptHistory ph(db);
            auto s = ph.suggest(user, query, minScore, 25);
            if (js) {
                nlohmann::json o = {{"found", s.found}, {"score", s.score}};
                if (s.found) { o["response"] = s.row.response; o["prompt"] = s.row.prompt; o["zone"] = s.row.zone; }
                std::cout << ::icmg::core::safeDump(o, 2) << "\n";
                return 0;
            }
            if (!s.found) { std::cout << "(no confident reuse; best score "
                                      << s.score << " < " << minScore << ")\n"; return 0; }
            std::cout << "[reuse " << s.score << "] " << s.row.response << "\n";
            return 0;
        }
        if (sub == "qa-list") {
            bool js = false;
            int lim = 200;
            for (size_t i = 1; i < args.size(); ++i) {
                if (args[i] == "--json") js = true;
                else if (args[i] == "--limit" && i + 1 < args.size()) lim = std::atoi(args[++i].c_str());
            }
            if (lim < 1) lim = 1;
            core::PromptHistory ph(db);
            auto rows = ph.listZone(user, zone, lim);  // empty zone = all zones
            if (js) {
                nlohmann::json arr = nlohmann::json::array();
                for (const auto& r : rows)
                    arr.push_back({{"zone", r.zone}, {"prompt", r.prompt},
                                   {"response", r.response}, {"created_at", r.created_at}});
                std::cout << ::icmg::core::safeDump(arr, 2) << "\n";
                return 0;
            }
            std::cout << "[qa-list] " << rows.size() << " prompt(s)"
                      << (zone.empty() ? "" : " in zone " + zone) << ":\n";
            for (const auto& r : rows)
                std::cout << "  [" << r.zone << "] " << r.prompt.substr(0, 70) << "\n";
            return 0;
        }
        if (sub == "qa-forget") {
            if (prompt.empty()) { std::cerr << "need --prompt\n"; return 1; }
            core::PromptHistory ph(db);
            ph.forget(user, zone, prompt);
            std::cout << "[qa-forget] done.\n";
            return 0;
        }
        if (sub == "zones") {
            core::ProfileStore ps(db);
            auto pz = ps.zoneCounts(user);
            std::cout << "[zones] profile/skill (" << pz.size() << "):\n";
            for (auto& z : pz)
                std::cout << "  " << z.first << "  (" << z.second << ")\n";
            core::PromptHistory ph(db);
            auto qz = ph.zoneCounts(user);
            std::cout << "[zones] prompt-history (" << qz.size() << "):\n";
            for (auto& z : qz)
                std::cout << "  " << z.first << "  (" << z.second << ")\n";
            return 0;
        }

        if (sub == "add") {
            if (key.empty() || content.empty()) { std::cerr << "need --key and --content\n"; return 1; }
            ps.put(user, zone, key, kind, content, source);
            std::cout << "[profile add] " << core::normalizeZone(zone) << "/"
                      << core::normalizeKey(key) << " (" << core::validKind(kind) << ") saved.\n";
            return 0;
        }
        if (sub == "get") {
            std::string c, k, src;
            if (ps.get(user, zone, key, c, k, src)) { std::cout << "[" << k << " | from: " << src << "] " << c << "\n"; return 0; }
            std::cerr << "not found\n"; return 1;
        }
        if (sub == "list") {
            for (auto& r : ps.listZone(user, zone))
                std::cout << "  " << r.zone << "/" << r.key << " (" << r.kind << " | from: " << r.source << ")\n";
            return 0;
        }
        if (sub == "search") {
            for (auto& r : ps.searchFts(user, query))   // FTS5 ranked; LIKE fallback if FTS5 absent
                std::cout << "  " << r.zone << "/" << r.key << ": " << r.content.substr(0, 80) << "\n";
            return 0;
        }
        if (sub == "surface") {
            // Per-prompt cross-project rule injection: match _rules entries
            // against the prompt and emit a UserPromptSubmit additionalContext.
            std::vector<std::string> rules;
            for (auto& r : ps.listZone(user, kRuleZone))
                if (ruleMatchesPrompt(r.content, query)) rules.push_back(r.content);
            std::string ctx = buildSurfaceContext(rules);
            if (ctx.empty()) return 0;  // nothing relevant to inject
            std::string esc;
            for (char c : ctx) {
                if      (c == '"')  esc += "\\\"";
                else if (c == '\n') esc += "\\n";
                else if (c == '\\') esc += "\\\\";
                else                esc.push_back(c);
            }
            std::cout << "{\"hookSpecificOutput\":{\"hookEventName\":\"UserPromptSubmit\","
                         "\"additionalContext\":\"" << esc << "\"}}\n";
            return 0;
        }
        if (sub == "forget") {
            ps.forget(user, zone, key);
            std::cout << "[profile forget] done.\n";
            return 0;
        }
        usage();
        return 1;
    }
};

ICMG_REGISTER_COMMAND("profile", ProfileCommand);

}  // namespace icmg::cli
