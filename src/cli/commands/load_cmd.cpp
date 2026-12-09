// `icmg load <bm-id>` -- restore output that icmg compressed away (context
// bookmarks, arXiv 2612.12493). `icmg run` prints a pointer line
// "[bm-xxxxxxxxxxxx: N of M raw lines hidden -> icmg load bm-...]" whenever
// what it showed is lossy; this command prints the raw bytes back, a line
// range, or the matching lines. `icmg load --list` shows what is kept.
#include "../base_command.hpp"
#include "../../core/registry.hpp"
#include "../../core/bookmark_store.hpp"
#include <iostream>
#include <string>
#include <vector>

namespace icmg::cli {

class LoadCommand : public BaseCommand {
    static bool parseRange(const std::string& s, std::size_t& a, std::size_t& b) {
        auto dash = s.find('-');
        try {
            if (dash == std::string::npos) { a = b = std::stoul(s); return a > 0; }
            a = std::stoul(s.substr(0, dash));
            b = dash + 1 < s.size() ? std::stoul(s.substr(dash + 1)) : static_cast<std::size_t>(-1);
            return a > 0 && b >= a;
        } catch (...) { return false; }
    }

public:
    std::string name()        const override { return "load"; }
    std::string description() const override {
        return "Restore output that icmg compressed away (context bookmark bm-<id>)";
    }
    void usage() const override {
        std::cout << "Usage: icmg load <bm-id> [--lines A-B] [--grep TEXT]\n"
                  << "       icmg load --list\n"
                  << "  <bm-id>       id from a '[bm-...: N of M raw lines hidden ...]' pointer\n"
                  << "  --lines A-B   only lines A..B (1-based; 'A-' = to the end, 'A' = one line)\n"
                  << "  --grep TEXT   only lines containing TEXT (case-insensitive), numbered\n"
                  << "  --list        kept bookmarks, newest first (max "
                  << core::kMaxBookmarks << " per project)\n"
                  << "Disable pointers in `icmg run` with " << core::kBookmarkOptOutEnv << "=1.\n";
    }

    int run(const std::vector<std::string>& args) override {
        std::string id, lines, grep;
        bool list = false;
        for (std::size_t i = 0; i < args.size(); ++i) {
            const std::string& a = args[i];
            if (a == "--help" || a == "-h") { usage(); return 0; }
            if (a == "--list") { list = true; continue; }
            if ((a == "--lines" || a == "--grep") && i + 1 < args.size()) {
                (a == "--lines" ? lines : grep) = args[++i];
                continue;
            }
            if (!a.empty() && a[0] == '-') { std::cerr << "icmg load: unknown option " << a << "\n"; return 2; }
            id = a;
        }
        const auto dir = core::defaultBookmarkDir();
        if (list) {
            auto all = core::listBookmarks(dir);
            if (all.empty()) { std::cout << "No bookmarks kept in " << dir.string() << "\n"; return 0; }
            for (const auto& b : all)
                std::cout << b.id << "  " << b.lines << " lines  " << b.bytes << " B\n";
            return 0;
        }
        if (id.empty()) { usage(); return 2; }
        if (!core::validBookmarkId(id)) {
            std::cerr << "icmg load: '" << id << "' is not a bookmark id (expected "
                      << core::kBookmarkPrefix << "<" << core::kBookmarkIdHex << " hex>)\n";
            return 2;
        }
        auto text = core::loadBookmark(dir, id);
        if (!text) {
            std::cerr << "icmg load: " << id << " not found (pruned or other project). "
                      << "See `icmg load --list`.\n";
            return 1;
        }
        std::string out = *text;
        if (!lines.empty()) {
            std::size_t a = 0, b = 0;
            if (!parseRange(lines, a, b)) { std::cerr << "icmg load: bad --lines '" << lines << "'\n"; return 2; }
            out = core::sliceLines(out, a, b);
        }
        if (!grep.empty()) out = core::grepLines(out, grep);
        std::cout << out;
        if (!out.empty() && out.back() != '\n') std::cout << '\n';
        return 0;
    }
};

ICMG_REGISTER_COMMAND("load", LoadCommand);

}  // namespace icmg::cli
