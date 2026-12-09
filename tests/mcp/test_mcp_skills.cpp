// Skills over MCP (io.modelcontextprotocol/skills, SEP-2640): skills/list,
// skills/get, skill:// resources/read. Fixture = the spec's own example, so
// digests/sizes must equal the published values byte-for-byte.
#include "../test_main.hpp"
#include "../../src/mcp/protocol.hpp"
#include "../../src/mcp/server.hpp"
#include "../../src/mcp/skills_ext.hpp"
#include "../../src/core/db.hpp"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using json = nlohmann::json;
using namespace icmg;
namespace fs = std::filesystem;
namespace sk = icmg::mcp::skills;
namespace proto = icmg::mcp::protocol;

namespace {

const char* kSkillMd =
    "---\nname: code-review\ndescription: Review code using the team's checklist.\n---\n\n"
    "# Code review\n\nRead `references/checklist.md`, then review the diff.\n";
const char* kChecklist = "# Review checklist\n\nCheck correctness, tests, and compatibility.\n";

void writeFile(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    f << s;
}

// Fresh skills root with the spec example + one invalid skill (name != dir).
fs::path makeRoot(const std::string& tag) {
    fs::path root = fs::temp_directory_path() / ("icmg_skills_" + tag) / ".claude" / "skills";
    fs::remove_all(root.parent_path().parent_path());
    writeFile(root / "code-review" / "SKILL.md", kSkillMd);
    writeFile(root / "code-review" / "references" / "checklist.md", kChecklist);
    writeFile(root / "wrong-dir" / "SKILL.md", "---\nname: other\ndescription: d\n---\n");
    writeFile(root / "no-front" / "SKILL.md", "# no frontmatter\n");
    return root;
}

json call(const fs::path& root, const json& req) {
    core::Db db(":memory:");
    mcp::McpServer server(db);
    server.setSkillRoots({root});
    std::ostringstream out;
    server.setOutput(out);
    server.handleRequest(req);
    return out.str().empty() ? json() : json::parse(out.str());
}

json req(const std::string& method, json params = json::object()) {
    params["_meta"] = {{proto::kMetaProtocolVersion, proto::kLatest}};
    return {{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", params}};
}

} // namespace

TEST("skills frontmatter: scalars, quotes, lists, nested map, block scalar") {
    bool ok = false;
    json fm = sk::parseFrontmatter(
        "---\nname: x\ndescription: \"quoted: yes\"\nallowed-tools: [Read, Grep]\n"
        "tags:\n  - a\n  - b\nmetadata:\n  author: me\n  version: 2\n"
        "long: |\n  line1\n  line2\nflag: true\n---\nbody\n", ok);
    ASSERT_TRUE(ok);
    ASSERT_EQ(fm["description"].get<std::string>(), std::string("quoted: yes"));
    ASSERT_EQ(fm["allowed-tools"].size(), (size_t)2);
    ASSERT_EQ(fm["tags"][1].get<std::string>(), std::string("b"));
    ASSERT_EQ(fm["metadata"]["author"].get<std::string>(), std::string("me"));
    ASSERT_EQ(fm["long"].get<std::string>(), std::string("line1\nline2\n"));
    ASSERT_TRUE(fm["flag"].get<bool>());
}

TEST("skills frontmatter: missing fence -> not ok") {
    bool ok = true;
    sk::parseFrontmatter("# title\n", ok);
    ASSERT_FALSE(ok);
}

TEST("skills scan: spec example manifest digests + sizes match SEP-2640") {
    auto skills = sk::scan({makeRoot("scan")});
    ASSERT_EQ(skills.size(), (size_t)1);  // wrong-dir + no-front rejected
    json e = sk::entryJson(skills[0]);
    ASSERT_EQ(e["uri"].get<std::string>(), std::string("skill://code-review/SKILL.md"));
    ASSERT_EQ(e["frontmatter"]["name"].get<std::string>(), std::string("code-review"));
    const json& r = e["resources"];
    ASSERT_EQ(r.size(), (size_t)2);
    ASSERT_EQ(r[0]["uri"].get<std::string>(), std::string("skill://code-review/SKILL.md"));
    ASSERT_EQ(r[0]["digest"].get<std::string>(),
              std::string("sha256:d2489d6c182e8df9c178563ff9f2eac7998a0c1bb1278c52a7fd5306e4259160"));
    ASSERT_EQ(r[0]["size"].get<std::uint64_t>(), (std::uint64_t)149);
    ASSERT_EQ(r[1]["uri"].get<std::string>(),
              std::string("skill://code-review/references/checklist.md"));
    ASSERT_EQ(r[1]["digest"].get<std::string>(),
              std::string("sha256:dbab2de7bf7db9cc95cb6ce681c3690b26184db39f75b958a0287ca6d9e24e20"));
    ASSERT_EQ(r[1]["size"].get<std::uint64_t>(), (std::uint64_t)65);
}

TEST("skills scan: first root wins on duplicate name") {
    fs::path a = makeRoot("dupa"), b = makeRoot("dupb");
    writeFile(b / "code-review" / "SKILL.md",
              "---\nname: code-review\ndescription: shadow\n---\n");
    auto skills = sk::scan({a, b});
    ASSERT_EQ(skills.size(), (size_t)1);
    ASSERT_EQ(skills[0].frontmatter["description"].get<std::string>(),
              std::string("Review code using the team's checklist."));
}

TEST("skills scan: name omitted -> directory name (Claude Code rule)") {
    fs::path root = makeRoot("noname");
    writeFile(root / "cpp-tips" / "SKILL.md", "---\ndescription: tips\n---\nbody\n");
    writeFile(root / "Bad_Dir" / "SKILL.md", "---\ndescription: d\n---\n");
    auto skills = sk::scan({root});
    const sk::Skill* s = sk::findSkill(skills, "cpp-tips");
    ASSERT_TRUE(s != nullptr);
    ASSERT_EQ(s->frontmatter["name"].get<std::string>(), std::string("cpp-tips"));
    ASSERT_TRUE(sk::findSkill(skills, "Bad_Dir") == nullptr);   // still must be a valid name
    ASSERT_TRUE(sk::findSkill(skills, "wrong-dir") == nullptr); // explicit mismatch still rejected
}

TEST("skills mcp: discover declares resources + skills extension") {
    json r = call(makeRoot("disc"), req("server/discover"));
    const json& caps = r["result"]["capabilities"];
    ASSERT_TRUE(caps.contains("resources"));
    ASSERT_TRUE(caps["extensions"].contains(sk::kExtensionName));
}

TEST("skills mcp: skills/list is complete + cacheable") {
    json r = call(makeRoot("list"), req("skills/list"));
    const json& res = r["result"];
    ASSERT_EQ(res["skills"].size(), (size_t)1);
    ASSERT_EQ(res["resultType"].get<std::string>(), std::string("complete"));
    ASSERT_TRUE(res.contains("ttlMs"));
    ASSERT_TRUE(res.contains("cacheScope"));
}

TEST("skills mcp: skills/get by uri; unknown -> -32602") {
    fs::path root = makeRoot("get");
    json ok = call(root, req("skills/get", {{"uri", "skill://code-review/SKILL.md"}}));
    ASSERT_EQ(ok["result"]["skill"]["frontmatter"]["name"].get<std::string>(),
              std::string("code-review"));
    ASSERT_TRUE(ok["result"].contains("ttlMs"));
    json bad = call(root, req("skills/get", {{"uri", "skill://nope/SKILL.md"}}));
    ASSERT_EQ(bad["error"]["code"].get<int>(), -32602);
}

TEST("skills mcp: resources/read serves exact bytes as text/markdown") {
    json r = call(makeRoot("read"),
                  req("resources/read", {{"uri", "skill://code-review/references/checklist.md"}}));
    const json& c = r["result"]["contents"][0];
    ASSERT_EQ(c["text"].get<std::string>(), std::string(kChecklist));
    ASSERT_EQ(c["mimeType"].get<std::string>(), std::string("text/markdown"));
}

TEST("skills mcp: traversal / unlisted file uri -> -32602") {
    fs::path root = makeRoot("trav");
    json a = call(root, req("resources/read", {{"uri", "skill://code-review/../wrong-dir/SKILL.md"}}));
    ASSERT_EQ(a["error"]["code"].get<int>(), -32602);
    json b = call(root, req("resources/read", {{"uri", "skill://code-review/missing.md"}}));
    ASSERT_EQ(b["error"]["code"].get<int>(), -32602);
}

#ifndef ICMG_MONO_TEST
int main() { return icmg::test::run_all(); }
#endif
