#pragma once
// Shape of a shell command line: which command really produces the output?
//
// Used by the Tkil detector (pick a filter) and by the savings gap report (name
// the command). Pure string work, no execution. It is a classifier, not a shell
// parser: when unsure it leaves text unsplit, which ends in the Default filter.
#include <cctype>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace icmg::tkil {

using Pipeline = std::vector<std::string>;  // stages of `a | b | c`

inline std::string trimSpace(const std::string& s) {
    const char* ws = " \t\r\n";
    auto b = s.find_first_not_of(ws);
    if (b == std::string::npos) return "";
    return s.substr(b, s.find_last_not_of(ws) - b + 1);
}

inline std::string lowerAscii(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

inline bool isOneOf(const std::string& word, std::initializer_list<const char*> names) {
    for (auto* n : names) if (word == n) return true;
    return false;
}

// Index just past the quoted run that opens at s[i] (i must be on a quote).
inline std::size_t skipQuoted(const std::string& s, std::size_t i) {
    const char q = s[i++];
    while (i < s.size() && s[i] != q) i += (q == '"' && s[i] == '\\') ? 2 : 1;
    return i < s.size() ? i + 1 : s.size();
}

// `"C:\...\bash.exe" -lc "<inner>"` -> inner, with the outer quoting undone.
// Returns false when the command is not a shell called with -c.
inline bool unwrapShellC(const std::string& command, std::string& inner) {
    const std::string s = trimSpace(command);
    if (s.empty()) return false;
    std::size_t i;
    std::string prog;
    if (s[0] == '"') {  // a Windows path: backslashes are not escapes here
        i = s.find('"', 1);
        if (i == std::string::npos) return false;
        prog = s.substr(1, i - 1);
        ++i;
    } else {
        i = s.find(' ');
        if (i == std::string::npos) return false;
        prog = s.substr(0, i);
    }
    prog = lowerAscii(prog.substr(prog.find_last_of("/\\") + 1));
    if (prog.size() > 4 && prog.compare(prog.size() - 4, 4, ".exe") == 0) prog.resize(prog.size() - 4);
    if (!isOneOf(prog, {"bash", "sh", "zsh", "dash"})) return false;

    for (;;) {  // flags up to the one that carries c (-c, -lc)
        i = s.find_first_not_of(' ', i);
        if (i == std::string::npos || s[i] != '-') return false;
        std::size_t e = s.find(' ', i);
        if (e == std::string::npos) return false;
        const std::string flag = s.substr(i, e - i);
        i = e;
        if (flag.size() > 1 && flag[1] != '-' && flag.back() == 'c') break;
    }
    i = s.find_first_not_of(' ', i);
    if (i == std::string::npos) return false;
    inner.clear();
    if (s[i] == '\'') {
        inner = s.substr(i + 1, s.find('\'', i + 1) - i - 1);
    } else if (s[i] == '"') {
        for (++i; i < s.size() && s[i] != '"'; ++i) {
            if (s[i] == '\\' && i + 1 < s.size() &&
                (s[i + 1] == '"' || s[i + 1] == '\\' || s[i + 1] == '$' || s[i + 1] == '`')) ++i;
            inner += s[i];
        }
    } else {
        inner = s.substr(i);
    }
    inner = trimSpace(inner);
    return !inner.empty();
}

// Split on top-level `;` `&&` `||` newline into pipelines, and those on `|`.
// Quotes, (...) / $(...) and everything after a heredoc `<<` stay unsplit.
inline std::vector<Pipeline> splitPipelines(const std::string& s) {
    std::vector<Pipeline> out;
    Pipeline cur;
    std::string stage;
    int depth = 0;
    auto endStage = [&] {
        stage = trimSpace(stage);
        if (!stage.empty()) cur.push_back(stage);
        stage.clear();
    };
    auto endPipeline = [&] {
        endStage();
        if (!cur.empty()) out.push_back(cur);
        cur.clear();
    };
    for (std::size_t i = 0; i < s.size();) {
        const char c = s[i];
        const char n = i + 1 < s.size() ? s[i + 1] : '\0';
        if (c == '\'' || c == '"') {
            const std::size_t e = skipQuoted(s, i);
            stage.append(s, i, e - i);
            i = e;
            continue;
        }
        if (c == '\\') { stage.append(s, i, 2); i += 2; continue; }
        if (c == '<' && n == '<') {
            if (i + 2 < s.size() && s[i + 2] == '<') { stage += "<<<"; i += 3; continue; }
            stage.append(s, i, std::string::npos);
            break;
        }
        if (c == '(') ++depth;
        if (c == ')' && depth > 0) --depth;
        if (depth == 0) {
            if (c == ';' || c == '\n') { endPipeline(); ++i; continue; }
            if ((c == '&' && n == '&') || (c == '|' && n == '|')) { endPipeline(); i += 2; continue; }
            if (c == '|') { endStage(); i += (n == '&') ? 2 : 1; continue; }
        }
        stage += c;
        ++i;
    }
    endPipeline();
    return out;
}

// `A=1`, `A="x y" B=$(cmd)`: assignments with no command behind them.
inline bool isAssignmentOnly(const std::string& stage) {
    std::size_t i = 0;
    while (i < stage.size()) {
        const std::size_t start = i;
        while (i < stage.size() && (std::isalnum((unsigned char)stage[i]) || stage[i] == '_')) ++i;
        if (i == start || std::isdigit((unsigned char)stage[start]) || i >= stage.size() || stage[i] != '=')
            return false;
        int depth = 0;
        while (i < stage.size() && (depth > 0 || !std::isspace((unsigned char)stage[i]))) {
            if (stage[i] == '"' || stage[i] == '\'') { i = skipQuoted(stage, i); continue; }
            if (stage[i] == '(') ++depth;
            if (stage[i] == ')') --depth;
            ++i;
        }
        while (i < stage.size() && std::isspace((unsigned char)stage[i])) ++i;
    }
    return !stage.empty();
}

inline std::string firstWord(const std::string& stage) {
    return stage.substr(0, stage.find_first_of(" \t\r\n"));
}

// Setup steps and separators: they say nothing about which filter fits.
inline bool isSetupStep(const Pipeline& p) {
    return p.size() == 1 &&
           (isOneOf(firstWord(p[0]), {"cd", "pushd", "popd", "export", "set", "unset", "source", ".",
                                      "true", ":", "mkdir", "sleep", "echo", "printf"}) ||
            isAssignmentOnly(p[0]));
}

// The stage whose output is printed: the last one that is not a plain
// pass-through such as head or tee.
inline const std::string& outputStage(const Pipeline& p) {
    for (std::size_t i = p.size(); i-- > 1;)
        if (!isOneOf(firstWord(p[i]), {"head", "tail", "cat", "tee", "less", "more"})) return p[i];
    return p[0];
}

// `git -C <path> -c k=v --no-pager status` -> `git status`.
inline std::string normalizeGitFlags(const std::string& cmd) {
    if (lowerAscii(cmd.substr(0, 4)) != "git ") return cmd;
    std::string rest = trimSpace(cmd.substr(4));
    auto starts = [&](const char* p) { return rest.rfind(p, 0) == 0; };
    auto dropWord = [&] {
        std::size_t i = 0;
        while (i < rest.size() && rest[i] != ' ')
            i = (rest[i] == '"' || rest[i] == '\'') ? skipQuoted(rest, i) : i + 1;
        rest = trimSpace(rest.substr(i));
    };
    while (!rest.empty() && rest[0] == '-') {
        if (starts("-C ") || starts("-c ")) { dropWord(); dropWord(); }
        else if (starts("--git-dir=") || starts("--work-tree=") || starts("--namespace=") ||
                 starts("--paginate") || starts("--no-pager") || starts("--literal-pathspecs") ||
                 starts("--bare") || starts("-p ") || rest == "-p") dropWord();
        else break;  // unknown flag: stop normalizing
    }
    return rest.empty() ? cmd : "git " + rest;
}

}  // namespace icmg::tkil
