#include "agents_block.hpp"

#include "../core/atomic_file.hpp"
#include "../core/exec_utils.hpp"

#include <fstream>
#include <iostream>
#include <sstream>

namespace icmg::cli {

namespace fs = std::filesystem;

std::string agentsBlockKey(const std::string& marker_start, const std::string& file_name) {
    return file_name + "#" + marker_start;
}

std::string markedBlockBody(const std::string& text, const std::string& start,
                            const std::string& end) {
    const auto a = text.find(start);
    if (a == std::string::npos) return "";
    const auto b = text.find(end, a + start.size());
    if (b == std::string::npos) return "";
    return text.substr(a + start.size(), b - a - start.size());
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

AgentsPlan planAgentsBlocks(const std::string& original, const std::string& file_name,
                            const std::vector<MarkedBlock>& blocks,
                            std::map<std::string, std::string> manifest,
                            bool overwrite, bool keep_unrecorded) {
    AgentsPlan p;
    p.original = p.text = p.candidate = original;
    for (const auto& blk : blocks) {
        const std::string key = agentsBlockKey(blk.start, file_name);
        auto rec = manifest.find(key);
        const std::string recorded = rec == manifest.end() ? "" : rec->second;
        auto r = refreshMarkedBlock(p.text, blk.start, blk.end, blk.tmpl, recorded,
                                    overwrite, keep_unrecorded);
        p.candidate = refreshMarkedBlock(p.candidate, blk.start, blk.end, blk.tmpl, "",
                                         true, false).text;
        if (r.malformed) { p.malformed_blocks.push_back(blk.start); continue; }
        if (r.action == HookAction::KeepUser) {
            p.kept = true;
            p.kept_blocks.push_back(blk.start);
            continue;
        }
        if (r.action == HookAction::BackupAndWrite) p.backup = true;
        p.text = r.text;
        manifest[key] = hookHash(blk.tmpl);
    }
    p.manifest = std::move(manifest);
    return p;
}

namespace {

std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

bool gitTracked(const fs::path& file) {
    const std::string name = file.filename().string();
    fs::path dir = file.parent_path();
    if (dir.empty()) dir = ".";
    auto gr = core::safeExec({"git", "-C", dir.string(), "ls-files", "--", name}, false, 5000);
    return gr.exit_code == 0 && parseGitLsFiles(gr.out).count(name) > 0;
}

fs::path claudeDirFor(const fs::path& file) {
    fs::path dir = file.parent_path();
    if (dir.empty()) dir = ".";
    return dir / ".claude";
}

}  // namespace

AgentsPlan planAgentsFile(const fs::path& file, const std::vector<MarkedBlock>& blocks,
                          const AgentsSyncOptions& opt) {
    std::error_code ec;
    const bool exists = fs::exists(file, ec);
    const std::string original = exists ? slurp(file) : std::string();
    const bool keep_unrecorded = opt.keep_unrecorded || (exists && gitTracked(file));
    return planAgentsBlocks(original, file.filename().string(), blocks,
                            loadHookManifest(claudeDirFor(file)), opt.overwrite,
                            keep_unrecorded);
}

int syncAgentsFile(const fs::path& file, const std::vector<MarkedBlock>& blocks,
                   const AgentsSyncOptions& opt) {
    const AgentsPlan p = planAgentsFile(file, blocks, opt);
    const std::string name = file.filename().string();
    const fs::path side = fs::path(file.string() + kHookNewSuffix);
    const fs::path claude = claudeDirFor(file);
    std::error_code ec;
    const bool has_claude = fs::is_directory(claude, ec);

    if (!opt.quiet) {
        for (const auto& m : p.malformed_blocks)
            std::cerr << "  ! " << name << ": end marker missing after " << m
                      << "; block left alone\n";
        for (const auto& m : p.kept_blocks)
            std::cout << "  ~ " << name << " " << m << " kept (edited locally)\n";
    }
    std::string err;
    if (p.backup) {
        const fs::path bak = has_claude ? claude / kHookBackupDir / name
                                        : fs::path(file.string() + kAgentsBackupSuffix);
        fs::create_directories(bak.parent_path(), ec);
        if (!core::writeFileAtomic(bak, p.original, &err)) {
            std::cerr << "  ! cannot back up " << name << " (" << err << "); left untouched\n";
            return 0;
        }
        if (!opt.quiet)
            std::cout << "  ! " << name
                      << " block differed from the icmg template; previous copy saved to "
                      << bak.generic_string() << "\n";
    }
    int wrote = 0;
    if (p.text != p.original) {
        if (!core::writeFileAtomic(file, p.text, &err)) {
            std::cerr << "  ! cannot write " << name << ": " << err << "\n";
            return 0;
        }
        wrote = 1;
        if (!opt.quiet) std::cout << "  + " << name << " (icmg blocks refreshed)\n";
    } else if (!opt.quiet) {
        std::cout << "  = " << name << " (up to date)\n";
    }
    if (p.kept && p.candidate != p.text) {
        if (core::writeFileAtomic(side, p.candidate, &err) && !opt.quiet)
            std::cout << "    new template -> " << name << kHookNewSuffix << " ("
                      << kOverwriteHooksFlag << " to replace)\n";
    } else {
        fs::remove(side, ec);
    }
    if (has_claude && !saveHookManifest(claude, p.manifest))
        std::cerr << "  ! cannot write .claude/" << kHookManifestName << "\n";
    return wrote;
}

int syncAgentsBlocks(const fs::path& root, const std::vector<MarkedBlock>& blocks,
                     const AgentsSyncOptions& opt) {
    return syncAgentsFile(root / kAgentsMdFile, blocks, opt);
}

}  // namespace icmg::cli
