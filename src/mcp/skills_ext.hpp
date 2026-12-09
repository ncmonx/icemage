#pragma once
// MCP "Skills over MCP" extension (io.modelcontextprotocol/skills, SEP-2640).
// Serves Agent Skills directories (<root>/<name>/SKILL.md + supporting files)
// through skills/list, skills/get and skill:// resources/read.
//
// Safety: a skill:// read is answered ONLY for a file that is in the skill's
// manifest (built by walking the skill dir at scan time), so ".." segments,
// absolute paths and unlisted files can never reach the filesystem.
#include "protocol.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <nlohmann/json.hpp>

namespace icmg::mcp::skills {

using json = nlohmann::json;
namespace fs = std::filesystem;

inline constexpr const char* kExtensionName = protocol::kSkillsExtension;
inline constexpr const char* kUriScheme     = "skill://";
inline constexpr const char* kSkillFile     = "SKILL.md";
inline constexpr std::size_t kMaxFilesPerSkill = 512;
inline constexpr std::uintmax_t kMaxFileBytes  = 8ull * 1024 * 1024;
inline constexpr std::size_t kMaxNameLen       = 64;

struct SkillFile {
    std::string rel;        // UTF-8, '/'-separated, relative to the skill dir
    std::uint64_t size = 0;
    std::string sha256;     // lowercase hex
};

struct Skill {
    std::string name;
    fs::path dir;
    json frontmatter;
    std::vector<SkillFile> files;  // SKILL.md first, rest sorted by rel
};

// Minimal YAML frontmatter reader for SKILL.md: scalars (plain / quoted /
// bool / int), flow lists [a, b], block lists, one-level nested maps and
// | / > block scalars. ok=false when the --- fences are missing.
json parseFrontmatter(std::string_view text, bool& ok);

// Agent Skills name rule: 1..64 of [a-z0-9-], no leading/trailing/double '-'.
bool validName(std::string_view name);

// Default roots: <cwd>/.claude/skills then ~/.claude/skills.
std::vector<fs::path> defaultRoots();

// Valid skills under the roots; the first root wins on a duplicate name.
// Rejected: no frontmatter, bad dir name, name present but != directory, no
// description. An omitted name defaults to the directory (Claude Code rule).
std::vector<Skill> scan(const std::vector<fs::path>& roots);

std::string skillUri(const Skill& s, const std::string& rel = kSkillFile);
std::string mimeFor(std::string_view rel);

json entryJson(const Skill& s);
json listResult(const std::vector<Skill>& skills);

// Split "skill://<name>/<rel>"; nullopt on a bad scheme/name/segment.
struct UriParts { std::string name, rel; };
std::optional<UriParts> parseUri(const std::string& uri);

const Skill* findSkill(const std::vector<Skill>& skills, const std::string& name);

// resources/read contents[0] for a manifest-listed file (text or base64
// blob). Throws std::invalid_argument for anything not in the manifest.
json readContent(const std::vector<Skill>& skills, const std::string& uri);

} // namespace icmg::mcp::skills
