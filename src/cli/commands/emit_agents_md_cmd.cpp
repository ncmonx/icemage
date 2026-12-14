// `icmg emit-agents-md` — write/sync an icmg-managed routing block into
// AGENTS.md so every non-Claude coding agent that reads the AGENTS.md standard
// (Cursor, Windsurf, GitHub Copilot, OpenAI Codex, Jules, RooCode, Gemini CLI,
// Aider, Zed, VS Code, Devin, JetBrains Junie) inherits icmg-first behavior.
//
// Feature #2 (DO FIRST) from docs/plans/2026-07-04-feature-research-2026-landscape.md.
// Merge semantics are pure + unit-tested in src/cli/emit_agents_md.hpp.
//
// Idempotent and edit-safe (2026-12-14): the block is refreshed with init's
// keep-user-edit rules (agents_block.hpp), and init's fuller routing block is
// never replaced by this smaller one.

#include "../base_command.hpp"
#include "../../core/registry.hpp"
#include "../emit_agents_md.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

namespace icmg::cli {

class EmitAgentsMdCommand : public BaseCommand {
public:
    std::string name() const override { return "emit-agents-md"; }
    std::string description() const override {
        return "Sync an icmg-first routing block into AGENTS.md (cross-tool agent config)";
    }

    void usage() const override {
        std::cout << "Usage: icmg emit-agents-md [--path <file>] [--check] [--stdout]\n"
                  << "                           [" << kOverwriteHooksFlag << "] [" << kKeepHooksFlag << "]\n"
                  << "  Write/sync the icmg routing block into AGENTS.md (default: ./AGENTS.md).\n"
                  << "  A block you edited is kept; the refreshed file goes to <file>"
                  << kHookNewSuffix << ".\n"
                  << "  If `icmg init`'s routing block is already there, nothing is changed.\n"
                  << "  --path <file>        target file (default AGENTS.md)\n"
                  << "  --check              exit 1 if the file is out of sync (no write); CI gate\n"
                  << "  --stdout             print merged result to stdout, do not write\n"
                  << "  " << kOverwriteHooksFlag << "    replace an edited block (old file backed up)\n"
                  << "  " << kKeepHooksFlag << "         keep a block icmg has no record of\n";
    }

    int run(const std::vector<std::string>& args) override {
        if (hasFlag(args, "--help")) { usage(); return 0; }
        namespace fs = std::filesystem;

        const fs::path path = flagValue(args, "--path", kAgentsMdFile);
        const bool check    = hasFlag(args, "--check");
        const bool toStdout = hasFlag(args, "--stdout");
        AgentsSyncOptions opt;
        opt.overwrite = hasFlag(args, kOverwriteHooksFlag);
        opt.keep_unrecorded = hasFlag(args, kKeepHooksFlag);
        const std::string shown = path.generic_string();

        const auto blocks = emitAgentsBlocks();
        const AgentsPlan plan = planAgentsFile(path, blocks, opt);
        if (initOwnsRoutingBlock(plan.original)) {
            if (toStdout) { std::cout << plan.original; return 0; }
            std::cout << "emit-agents-md: " << shown
                      << " has `icmg init`'s routing block; nothing to do\n";
            return 0;
        }
        if (toStdout) { std::cout << plan.text; return 0; }

        if (check) {
            if (plan.text != plan.original) {
                std::cerr << "emit-agents-md: " << shown
                          << " is OUT OF SYNC (run `icmg emit-agents-md` to fix)\n";
                return 1;
            }
            std::cout << "emit-agents-md: " << shown
                      << (plan.kept ? " routing block edited locally (kept)\n" : " is in sync\n");
            return 0;
        }

        if (plan.text == plan.original && !plan.kept) {
            std::cout << "emit-agents-md: " << shown << " already in sync (no change)\n";
            return 0;
        }
        syncAgentsFile(path, blocks, opt);
        return 0;
    }
};

ICMG_REGISTER_COMMAND("emit-agents-md", EmitAgentsMdCommand);

} // namespace icmg::cli
