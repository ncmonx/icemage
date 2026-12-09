// SKILL.md frontmatter reader (subset of YAML used by Agent Skills).
#include "skills_ext.hpp"
#include <cctype>
#include <sstream>

namespace icmg::mcp::skills {

namespace {

std::string trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

size_t indentOf(const std::string& l) {
    size_t i = 0;
    while (i < l.size() && l[i] == ' ') ++i;
    return i;
}

bool blankOrComment(const std::string& l) {
    std::string t = trim(l);
    return t.empty() || t[0] == '#';
}

// Drop a " #comment" tail from a plain (unquoted) scalar.
std::string stripComment(const std::string& v) {
    auto p = v.find(" #");
    return p == std::string::npos ? v : trim(v.substr(0, p));
}

json scalar(const std::string& raw) {
    std::string v = trim(raw);
    if (v.size() >= 2 && ((v.front() == '"' && v.back() == '"') ||
                          (v.front() == '\'' && v.back() == '\''))) {
        std::string in = v.substr(1, v.size() - 2), out;
        if (v.front() == '\'') {  // '' -> '
            for (size_t i = 0; i < in.size(); ++i) {
                out += in[i];
                if (in[i] == '\'' && i + 1 < in.size() && in[i + 1] == '\'') ++i;
            }
            return out;
        }
        for (size_t i = 0; i < in.size(); ++i) {
            if (in[i] == '\\' && i + 1 < in.size()) {
                char c = in[++i];
                out += c == 'n' ? '\n' : c == 't' ? '\t' : c;
            } else {
                out += in[i];
            }
        }
        return out;
    }
    v = stripComment(v);
    if (v == "true" || v == "True") return true;
    if (v == "false" || v == "False") return false;
    if (v == "null" || v == "~") return nullptr;
    if (!v.empty() && v.size() < 18) {
        size_t i = (v[0] == '-') ? 1 : 0;
        bool digits = i < v.size();
        for (; i < v.size(); ++i)
            if (!std::isdigit(static_cast<unsigned char>(v[i]))) { digits = false; break; }
        if (digits) return std::stoll(v);
    }
    return v;
}

json flowList(const std::string& v) {
    json arr = json::array();
    std::string inner = v.substr(1, v.size() - 2), cur;
    char q = 0;
    for (char c : inner) {
        if (q) { cur += c; if (c == q) q = 0; continue; }
        if (c == '"' || c == '\'') { q = c; cur += c; continue; }
        if (c == ',') { if (!trim(cur).empty()) arr.push_back(scalar(cur)); cur.clear(); continue; }
        cur += c;
    }
    if (!trim(cur).empty()) arr.push_back(scalar(cur));
    return arr;
}

// "key: value" -> (key, value); false when the line has no mapping colon.
bool splitKey(const std::string& line, std::string& key, std::string& val) {
    std::string t = trim(line);
    auto p = t.find(':');
    while (p != std::string::npos && p + 1 < t.size() && t[p + 1] != ' ')
        p = t.find(':', p + 1);
    if (p == std::string::npos || p == 0) return false;
    key = trim(t.substr(0, p));
    val = trim(t.substr(p + 1));
    return true;
}

class Reader {
public:
    explicit Reader(std::vector<std::string> lines) : l_(std::move(lines)) {}

    json map(size_t indent) {
        json obj = json::object();
        while (i_ < l_.size()) {
            if (blankOrComment(l_[i_])) { ++i_; continue; }
            size_t ind = indentOf(l_[i_]);
            if (ind < indent) break;
            std::string key, val;
            if (!splitKey(l_[i_], key, val)) { ++i_; continue; }
            ++i_;
            obj[key] = value(val, ind);
        }
        return obj;
    }

private:
    std::vector<std::string> l_;
    size_t i_ = 0;

    size_t nextIndent() {
        size_t j = i_;
        while (j < l_.size() && blankOrComment(l_[j])) ++j;
        return j < l_.size() ? indentOf(l_[j]) : 0;
    }

    json value(const std::string& val, size_t ind) {
        if (!val.empty() && (val[0] == '|' || val[0] == '>')) return block(val[0] == '>', ind);
        if (val.size() >= 2 && val.front() == '[' && val.back() == ']') return flowList(val);
        if (!val.empty()) return scalar(val);
        size_t child = nextIndent();
        size_t j = i_;
        while (j < l_.size() && blankOrComment(l_[j])) ++j;
        if (j >= l_.size()) return nullptr;
        std::string t = trim(l_[j]);
        bool dash = t == "-" || t.rfind("- ", 0) == 0;
        // YAML allows "- item" at the parent's own indent under a key.
        if (dash && child >= ind) return list(child);
        if (child <= ind) return nullptr;
        return map(child);
    }

    json list(size_t indent) {
        json arr = json::array();
        while (i_ < l_.size()) {
            if (blankOrComment(l_[i_])) { ++i_; continue; }
            if (indentOf(l_[i_]) != indent) break;
            std::string t = trim(l_[i_]);
            if (t != "-" && t.rfind("- ", 0) != 0) break;
            ++i_;
            arr.push_back(scalar(t.size() > 1 ? t.substr(2) : ""));
        }
        return arr;
    }

    json block(bool folded, size_t ind) {
        std::vector<std::string> body;
        size_t bi = 0;
        while (i_ < l_.size()) {
            const std::string& ln = l_[i_];
            if (trim(ln).empty()) { body.emplace_back(); ++i_; continue; }
            size_t li = indentOf(ln);
            if (li <= ind) break;
            if (bi == 0) bi = li;
            body.push_back(ln.size() > bi ? ln.substr(std::min(bi, li)) : "");
            ++i_;
        }
        while (!body.empty() && body.back().empty()) body.pop_back();
        std::string out;
        for (size_t k = 0; k < body.size(); ++k) {
            out += body[k];
            if (k + 1 < body.size())
                out += (folded && !body[k].empty() && !body[k + 1].empty()) ? " " : "\n";
        }
        if (!body.empty()) out += "\n";
        return out;
    }
};

} // namespace

json parseFrontmatter(std::string_view text, bool& ok) {
    ok = false;
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    std::vector<std::string> lines;
    {
        std::string s(text), ln;
        std::istringstream in(s);
        while (std::getline(in, ln)) {
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            lines.push_back(ln);
        }
    }
    if (lines.empty() || trim(lines[0]) != "---") return json::object();
    size_t end = 1;
    while (end < lines.size() && trim(lines[end]) != "---") ++end;
    if (end >= lines.size()) return json::object();
    std::vector<std::string> fm(lines.begin() + 1, lines.begin() + end);
    for (auto& l : fm)  // tabs are not YAML indentation; treat as one space
        for (auto& c : l) if (c == '\t') c = ' ';
    ok = true;
    return Reader(std::move(fm)).map(0);
}

} // namespace icmg::mcp::skills
