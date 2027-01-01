// 2026-11-03: see bm25_tokenize.hpp.
#include "bm25_tokenize.hpp"
#include <cstdlib>
#include <unordered_set>

namespace icmg::imem {

namespace {
// Same list the python ablation used (C:/Temp/membench/bm25abl.py).
const std::unordered_set<std::string>& stopwords() {
    static const std::unordered_set<std::string> s = {
        "a", "an", "the", "and", "or", "but", "if", "of", "to", "in", "on", "at", "by",
        "for", "with", "from", "as", "is", "are", "was", "were", "be", "been", "being",
        "am", "do", "does", "did", "have", "has", "had", "i", "me", "my", "we", "our",
        "you", "your", "he", "she", "it", "its", "they", "them", "their", "this", "that",
        "these", "those", "what", "which", "who", "whom", "when", "where", "why", "how",
        "can", "could", "would", "should", "will", "shall", "may", "might", "must", "not",
        "no", "so", "than", "too", "very", "just", "about", "into", "over", "under",
        "again", "then", "there", "here", "all", "any", "some", "such", "only", "own",
        "same", "other", "more", "most", "s", "t", "don"};
    return s;
}

size_t longestStopword() {
    size_t n = 0;
    for (const auto& w : stopwords()) n = n > w.size() ? n : w.size();
    return n;
}
}  // namespace

bool isBm25Stopword(const std::string& lowerToken) {
    static const size_t longest = longestStopword();   // most words skip the hash
    return lowerToken.size() <= longest && stopwords().count(lowerToken) > 0;
}

bool bm25WordTokenizerFromEnv() {
    const char* e = std::getenv(kBm25TokenizerEnv);
    return !(e && std::string(e) == kBm25TokenizerLegacy);
}

std::vector<std::string> wordTokenize(const std::string& text) {
    std::vector<std::string> out;
    forEachWord(text, [&](const std::string& w) { out.push_back(w); });
    return out;
}

}  // namespace icmg::imem
