#include "agents_block.hpp"

#include "../core/atomic_file.hpp"
#include "../core/exec_utils.hpp"

#include <fstream>
#include <iostream>
#include <sstream>

namespace icmg::cli {

namespace fs = std::filesystem;

std::string agentsBlockKey(const std::string& marker_start) {
    return std::string(kAgentsMdFile) + "#" + marker_start;
}

BlockRefresh refreshMarkedBlock(const std::string& existing,
                                const std::string& marker_start,
                                const std::string& marker_end,
                                const std::string& tmpl,
                                const std::string& recorded_hash,
                                bool overwrite, bool keep_unrecorded) {
    BlockRefresh r;
    const auto a = existing.find(marker_start);
    if (a == std::string::npos) {
        r.action = HookAction::Create;
        r.text = existing;
        if (!r.text.empty() && r.text.back() != '\n') r.text += "\n";
        if (!r.text.empty()) r.text += "\n";
        r.text += tmpl;
        return r;
    }
    const auto b = existing.find(marker_end, a + marker_start.size());
    if (b == std::string::npos) {
        r.malformed = true;
        r.text = existing;
        return r;
    }
    // Span = start marker .. end marker + its line break, so it lines up with
    // the template (which ends in "\n") and a replace adds no blank line.
    std::size_t e = b + marker_end.size();
    if (existing.compare(e, 2, "\r\n") == 0) e += 2;
    else if (e < existing.size() && existing[e] == '\n') e += 1;
    std::string cur = existing.substr(a, e - a);
    if (cur.empty() || cur.back() != '\n') cur += "\n";  // block at EOF

    r.action = decideHookAction(true, cur, tmpl, recorded_hash, overwrite, keep_unrecorded);
    if (r.action == HookAction::Upgrade || r.action == HookAction::BackupAndWrite)
        r.text = existing.substr(0, a) + tmpl + existing.substr(e);
    else
        r.text = existing;
    return r;
}

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool gitTracked(const fs::path& root, const char* name) {
    auto gr = core::safeExec({"git", "-C", root.string(), "ls-files", "--", name}, false, 5000);
    return gr.exit_code == 0 && parseGitLsFiles(gr.out).count(name) > 0;
}

}  // namespace

int syncAgentsBlocks(const fs::path& root, const std::vector<MarkedBlock>& blocks,
                     const AgentsSyncOptions& opt) {
    const fs::path ap = root / kAgentsMdFile;
    const fs::path side = fs::path(ap.string() + kHookNewSuffix);
    const fs::path claude = root / ".claude";
    std::error_code ec;
    const bool exists = fs::exists(ap, ec);
    const std::string original = exists ? slurp(ap) : std::string();
    const bool keep_unrecorded =
        opt.keep_unrecorded || (exists && gitTracked(root, kAgentsMdFile));
    auto manifest = loadHookManifest(claude);

    std::string text = original;       // what we write
    std::string candidate = original;  // fully refreshed file, for .icmg-new
    bool kept = false, backup = false;
    for (const auto& blk : blocks) {
        const std::string key = agentsBlockKey(blk.start);
        auto rec = manifest.find(key);
        const std::string recorded = rec == manifest.end() ? "" : rec->second;
        auto r = refreshMarkedBlock(text, blk.start, blk.end, blk.tmpl, recorded,
                                    opt.overwrite, keep_unrecorded);
        candidate = refreshMarkedBlock(candidate, blk.start, blk.end, blk.tmpl, "",
                                       true, false).text;
        if (r.malformed) {
            if (!opt.quiet)
                std::cerr << "  ! " << kAgentsMdFile << ": " << blk.end
                          << " missing after " << blk.start << "; block left alone\n";
            continue;
        }
        switch (r.action) {
        case HookAction::KeepUser:
            kept = true;
            if (!opt.quiet)
                std::cout << "  ~ " << kAgentsMdFile << " " << blk.start
                          << " kept (edited locally)\n";
            continue;
        case HookAction::BackupAndWrite:
            backup = true;
            break;
        default:
            break;
        }
        text = r.text;
        manifest[key] = hookHash(blk.tmpl);
    }

    std::string err;
    int wrote = 0;
    if (backup) {
        const fs::path bak = fs::is_directory(claude, ec)
            ? claude / kHookBackupDir / kAgentsMdFile
            : fs::path(ap.string() + kAgentsBackupSuffix);
        fs::create_directories(bak.parent_path(), ec);
        if (!core::writeFileAtomic(bak, original, &err)) {
            std::cerr << "  ! cannot back up " << kAgentsMdFile << " (" << err
                      << "); left untouched\n";
            return 0;
        }
        if (!opt.quiet)
            std::cout << "  ! " << kAgentsMdFile
                      << " block differed from the icmg template; previous copy saved to "
                      << bak.generic_string() << "\n";
    }
    if (text != original) {
        if (!core::writeFileAtomic(ap, text, &err)) {
            std::cerr << "  ! cannot write " << kAgentsMdFile << ": " << err << "\n";
            return 0;
        }
        wrote = 1;
        if (!opt.quiet) std::cout << "  + " << kAgentsMdFile << " (icmg blocks refreshed)\n";
    } else if (!opt.quiet) {
        std::cout << "  = " << kAgentsMdFile << " (up to date)\n";
    }
    if (kept) {
        if (core::writeFileAtomic(side, candidate, &err) && !opt.quiet)
            std::cout << "    new template -> " << kAgentsMdFile << kHookNewSuffix
                      << " (" << kOverwriteHooksFlag << " to replace)\n";
    } else {
        fs::remove(side, ec);
    }
    if (fs::is_directory(claude, ec) && !saveHookManifest(claude, manifest))
        std::cerr << "  ! cannot write .claude/" << kHookManifestName << "\n";
    return wrote;
}

}  // namespace icmg::cli
