#include "filter_utils.hpp"
#include "../../core/registry.hpp"
#include <unordered_map>
#include <vector>
#include <regex>

namespace icmg::tkil {

class SearchFilter : public BaseFilter {
public:
    std::string name() const override { return "search"; }

    FilterResult filter(const std::string& raw, const std::string& /*cmd*/) override {
        FilterResult res;
        auto lines = splitLines(raw);
        res.original_lines = (int)lines.size();

        // Matches look like "path/file.cpp:42:content". Anything else (context
        // lines, `grep -l` names, `grep -c` totals, output of a chained command)
        // is kept too: this filter shortens, it never drops a line unreported.
        static const std::regex re_match(R"(^([^:]+):(\d+):(.*)$)");
        constexpr int MAX_SEARCH_LINES = 200;

        int shown = 0, other = 0, suppressed = 0;
        std::vector<std::string> file_order;
        std::unordered_map<std::string, int> cut_by_file;
        for (auto& l : lines) {
            if (shown < MAX_SEARCH_LINES) {
                res.output += l + "\n";
                ++shown;
                continue;
            }
            std::smatch m;
            if (!std::regex_match(l, m, re_match)) { ++other; continue; }
            if (cut_by_file[m[1].str()]++ == 0) file_order.push_back(m[1].str());
            ++suppressed;
        }

        // v1.28.0 #G: name the cut files with hit counts so the caller can pick.
        if (suppressed > 0) {
            res.output += "Suppressed (per-file):\n";
            for (auto& f : file_order)
                res.output += "  " + std::to_string(cut_by_file[f]) + "  " + f + "\n";
            res.output += "Total suppressed: " + std::to_string(suppressed)
                        + " match(es) across " + std::to_string(file_order.size()) + " file(s).\n";
        }
        if (other > 0)
            res.output += "... +" + std::to_string(other) + " other line(s) not shown\n";

        res.filtered_lines = shown;
        res.was_truncated  = suppressed + other > 0;
        return applyHardLimit(res);
    }
};

ICMG_REGISTER_FILTER("search", SearchFilter);

} // namespace icmg::tkil
