// Skills over MCP: discovery, manifests, skill:// reads. See skills_ext.hpp.
#include "skills_ext.hpp"
#include "../core/atomic_file.hpp"
#include "../core/path_u8.hpp"
#include "../core/path_utils.hpp"
#include "../core/sha256.hpp"
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>
#include <system_error>

namespace icmg::mcp::skills {

namespace {

std::string readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return {};
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// Text when it is strict UTF-8 with no NUL; otherwise served as a blob.
bool isText(const std::string& s) {
    return s.find('\0') == std::string::npos && core::isValidUtf8(s);
}

std::string base64(const std::string& in) {
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((in.size() + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        unsigned v = (unsigned char)in[i] << 16 | (unsigned char)in[i + 1] << 8 | (unsigned char)in[i + 2];
        out += t[v >> 18]; out += t[(v >> 12) & 63]; out += t[(v >> 6) & 63]; out += t[v & 63];
    }
    if (i < in.size()) {
        unsigned v = (unsigned char)in[i] << 16;
        if (i + 1 < in.size()) v |= (unsigned char)in[i + 1] << 8;
        out += t[v >> 18]; out += t[(v >> 12) & 63];
        out += (i + 1 < in.size()) ? t[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

// Manifest: every regular file under the skill dir (no symlinks, no dot
// dirs/files), capped. SKILL.md first, the rest in byte order of rel path.
std::vector<SkillFile> manifest(const fs::path& dir) {
    std::vector<SkillFile> files;
    std::error_code ec;
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto& e = *it;
        std::string leaf = core::pathU8(e.path().filename());
        if (!leaf.empty() && leaf[0] == '.') {
            if (e.is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (e.is_symlink(ec)) { if (e.is_directory(ec)) it.disable_recursion_pending(); continue; }
        if (!e.is_regular_file(ec)) continue;
        std::uintmax_t sz = e.file_size(ec);
        if (ec || sz > kMaxFileBytes) { ec.clear(); continue; }
        SkillFile f;
        f.rel = core::pathU8Generic(fs::relative(e.path(), dir, ec));
        if (ec || f.rel.empty()) { ec.clear(); continue; }
        f.size = sz;
        files.push_back(std::move(f));
        if (files.size() >= kMaxFilesPerSkill) break;
    }
    std::sort(files.begin(), files.end(), [](const SkillFile& a, const SkillFile& b) {
        bool am = a.rel == kSkillFile, bm = b.rel == kSkillFile;
        if (am != bm) return am;
        return a.rel < b.rel;
    });
    for (auto& f : files) f.sha256 = core::sha256HexOfFile(dir / fs::u8path(f.rel));
    files.erase(std::remove_if(files.begin(), files.end(),
                               [](const SkillFile& f) { return f.sha256.empty(); }),
                files.end());
    return files;
}

std::optional<Skill> loadSkill(const fs::path& dir) {
    std::error_code ec;
    if (!fs::is_regular_file(dir / kSkillFile, ec)) return std::nullopt;
    bool ok = false;
    json fm = parseFrontmatter(readAll(dir / kSkillFile), ok);
    if (!ok || !fm.is_object()) return std::nullopt;
    const std::string dirName = core::pathU8(dir.filename());
    if (!validName(dirName)) return std::nullopt;
    // Claude Code rule: an omitted name defaults to the directory name; a
    // present name must match it exactly (Agent Skills spec).
    if (!fm.contains("name")) fm["name"] = dirName;
    if (!fm["name"].is_string() || fm["name"] != dirName) return std::nullopt;
    if (!fm.contains("description") || !fm["description"].is_string() ||
        fm["description"].get<std::string>().empty())
        return std::nullopt;
    Skill s;
    s.name = dirName;
    s.dir = dir;
    s.frontmatter = std::move(fm);
    s.files = manifest(dir);
    if (s.files.empty() || s.files.front().rel != kSkillFile) return std::nullopt;
    return s;
}

} // namespace

bool validName(std::string_view n) {
    if (n.empty() || n.size() > kMaxNameLen || n.front() == '-' || n.back() == '-') return false;
    for (size_t i = 0; i < n.size(); ++i) {
        char c = n[i];
        bool okc = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
        if (!okc || (c == '-' && i + 1 < n.size() && n[i + 1] == '-')) return false;
    }
    return true;
}

std::vector<fs::path> defaultRoots() {
    std::vector<fs::path> roots;
    std::error_code ec;
    fs::path cwd = fs::current_path(ec);
    if (!ec) roots.push_back(cwd / ".claude" / "skills");
    std::string home = core::homeDir();
    if (!home.empty()) roots.push_back(fs::u8path(home) / ".claude" / "skills");
    return roots;
}

std::vector<Skill> scan(const std::vector<fs::path>& roots) {
    std::vector<Skill> out;
    std::set<std::string> seen;
    for (const auto& root : roots) {
        std::error_code ec;
        if (!fs::is_directory(root, ec)) continue;
        std::vector<fs::path> dirs;
        for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_directory(ec) && !it->is_symlink(ec)) dirs.push_back(it->path());
        std::sort(dirs.begin(), dirs.end());
        for (const auto& d : dirs) {
            auto s = loadSkill(d);
            if (!s || !seen.insert(s->name).second) continue;
            out.push_back(std::move(*s));
        }
    }
    return out;
}

std::string skillUri(const Skill& s, const std::string& rel) {
    return std::string(kUriScheme) + s.name + "/" + rel;
}

std::string mimeFor(std::string_view rel) {
    auto dot = rel.rfind('.');
    std::string ext = dot == std::string_view::npos ? "" : std::string(rel.substr(dot + 1));
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (ext == "md" || ext == "markdown") return "text/markdown";
    if (ext == "json") return "application/json";
    if (ext == "yaml" || ext == "yml") return "application/yaml";
    if (ext == "py") return "text/x-python";
    if (ext == "sh") return "text/x-shellscript";
    if (ext == "js" || ext == "mjs") return "text/javascript";
    if (ext == "html" || ext == "htm") return "text/html";
    if (ext == "csv") return "text/csv";
    if (ext == "png") return "image/png";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "pdf") return "application/pdf";
    return "text/plain";
}

json entryJson(const Skill& s) {
    json res = json::array();
    for (const auto& f : s.files)
        res.push_back({{"uri", skillUri(s, f.rel)},
                       {"mimeType", mimeFor(f.rel)},
                       {"size", f.size},
                       {"digest", "sha256:" + f.sha256}});
    return {{"name", s.name},
            {"uri", skillUri(s)},
            {"description", s.frontmatter.value("description", "")},
            {"frontmatter", s.frontmatter},
            {"resources", res}};
}

json listResult(const std::vector<Skill>& skills) {
    json arr = json::array();
    for (const auto& s : skills) arr.push_back(entryJson(s));
    return {{"skills", arr}};
}

std::optional<UriParts> parseUri(const std::string& uri) {
    const std::string scheme = kUriScheme;
    if (uri.compare(0, scheme.size(), scheme) != 0) return std::nullopt;
    std::string rest = uri.substr(scheme.size());
    auto slash = rest.find('/');
    if (slash == std::string::npos) return std::nullopt;
    UriParts p{rest.substr(0, slash), rest.substr(slash + 1)};
    if (!validName(p.name) || p.rel.empty() || p.rel.find('\\') != std::string::npos ||
        p.rel.find(':') != std::string::npos || p.rel.front() == '/')
        return std::nullopt;
    size_t a = 0;
    while (a <= p.rel.size()) {
        size_t b = p.rel.find('/', a);
        if (b == std::string::npos) b = p.rel.size();
        std::string seg = p.rel.substr(a, b - a);
        if (seg.empty() || seg == "." || seg == "..") return std::nullopt;
        a = b + 1;
    }
    return p;
}

const Skill* findSkill(const std::vector<Skill>& skills, const std::string& name) {
    for (const auto& s : skills)
        if (s.name == name) return &s;
    return nullptr;
}

json readContent(const std::vector<Skill>& skills, const std::string& uri) {
    auto p = parseUri(uri);
    if (!p) throw std::invalid_argument("invalid skill uri");
    const Skill* s = findSkill(skills, p->name);
    if (!s) throw std::invalid_argument("unknown skill: " + p->name);
    auto f = std::find_if(s->files.begin(), s->files.end(),
                          [&](const SkillFile& x) { return x.rel == p->rel; });
    if (f == s->files.end()) throw std::invalid_argument("not in skill manifest: " + p->rel);
    std::string bytes = readAll(s->dir / fs::u8path(f->rel));
    json c = {{"uri", uri}, {"mimeType", mimeFor(f->rel)}};
    if (isText(bytes)) c["text"] = bytes;
    else c["blob"] = base64(bytes);
    return c;
}

} // namespace icmg::mcp::skills
