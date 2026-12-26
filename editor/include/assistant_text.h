#pragma once
// ============================================================================
// What an AI assistant sends to the editor (assistant_link.h), taken apart. No scene
// and no editor in here: assistant_check reads all of it.
//
// A request is one line, `find name=Lamp near=10,0,5,30`, and for `do` blocks below it
// that look like those in a scene file:
//
//     do
//     [SET #12]
//     LIGHT_INTENSITY=5
//     [ADD]
//     NAME=Crate
//     MODEL=assets/models/crate.glb
//     AT=4,0,2
// ============================================================================

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace schizo::editor::assistant {

inline std::string trimmed(std::string_view s) {
    const auto from = s.find_first_not_of(" \t\r\n");
    if (from == std::string_view::npos) return {};
    return std::string(s.substr(from, s.find_last_not_of(" \t\r\n") - from + 1));
}

/// Words with spaces between them; name="Old Lamp" is one, without its quotes.
inline std::vector<std::string> words_of(std::string_view line) {
    std::vector<std::string> out;
    std::string word;
    bool quoted = false, any = false;
    for (const char c : line) {
        if (c == '"') { quoted = !quoted; any = true; continue; }
        if (!quoted && (c == ' ' || c == '\t' || c == '\r')) {
            if (any) out.push_back(std::exchange(word, {}));
            any = false;
            continue;
        }
        word += c;
        any = true;
    }
    if (any) out.push_back(std::move(word));
    return out;
}

/// Exactly `n` finite numbers with commas or spaces between them.
inline bool numbers(const std::string& text, int n, float* out) {
    const char* p = text.c_str();
    for (int i = 0; i < n; ++i) {
        while (*p == ' ' || (i > 0 && *p == ',')) ++p;
        char* end = nullptr;
        out[i] = std::strtof(p, &end);
        if (end == p || !std::isfinite(out[i])) return false;
        p = end;
    }
    while (*p == ' ') ++p;
    return *p == '\0';
}

/// Whether two values say the same: 3 and 3.0, 0.1 and 0.100000001, but not Lamp and lamp.
inline bool same_value(const std::string& a, const std::string& b) {
    if (a == b) return true;
    const char *p = a.c_str(), *q = b.c_str();
    while (*p || *q) {
        char *pe = nullptr, *qe = nullptr;
        const double x = std::strtod(p, &pe), y = std::strtod(q, &qe);
        if ((pe != p) != (qe != q)) return false;
        if (pe != p) {
            if (!(std::abs(x - y) <= 1e-5 * std::max(1.0, std::max(std::abs(x), std::abs(y))))) return false;
            p = pe;
            q = qe;
        } else if (*p++ != *q++) return false;
    }
    return true;
}

struct Request {
    std::string              verb;     // "find"
    std::string              rest;     // the line after it, as it was
    std::vector<std::string> words;    // and in words
    std::string              body;     // what stands below
};
inline Request request_of(const std::string& text) {
    Request r;
    const auto end = text.find('\n');
    const std::string line = trimmed(std::string_view(text).substr(0, end));
    if (end != std::string::npos) r.body = text.substr(end + 1);
    const auto space = line.find_first_of(" \t");
    r.verb = line.substr(0, space);
    if (space != std::string::npos) r.rest = trimmed(std::string_view(line).substr(space));
    r.words = words_of(r.rest);
    return r;
}

struct Line {
    std::string key, value;
};
struct Block {
    enum class What { Set, Add, Copy, Prefab, Delete, Scene } what = What::Set;
    std::string       who;       // what stands behind the word in the brackets
    std::vector<Line> lines;
    int               at = 0;    // which line of the text it begins in
    const std::string* find(std::string_view key) const {
        for (const Line& l : lines) if (l.key == key) return &l.value;
        return nullptr;
    }
};

/// Empty when all is well, otherwise what is wrong and where.
inline std::string blocks_of(const std::string& text, std::vector<Block>& out) {
    using What = Block::What;
    static constexpr std::pair<std::string_view, What> kWords[] = {
        {"SET", What::Set}, {"ADD", What::Add}, {"COPY", What::Copy}, {"PREFAB", What::Prefab}, {"DELETE", What::Delete}, {"SCENE", What::Scene}};
    int n = 0;
    for (std::size_t from = 0; from < text.size();) {
        const auto end = std::min(text.find('\n', from), text.size());
        const std::string line = trimmed(std::string_view(text).substr(from, end - from));
        from = end + 1;
        ++n;
        const std::string here = "line " + std::to_string(n) + ": ";
        if (line.empty() || line[0] == ';') continue;
        if (line[0] == '[') {
            if (line.back() != ']') return here + "a block begins with [SET #12], and this has no ] at its end";
            const std::string head = trimmed(std::string_view(line).substr(1, line.size() - 2));
            const auto space = head.find(' ');
            const std::string word = head.substr(0, space);
            const auto* it = std::find_if(std::begin(kWords), std::end(kWords), [&](const auto& w) { return w.first == word; });
            if (it == std::end(kWords)) return here + "there is no [" + word + "]. There are SET, ADD, COPY, PREFAB, DELETE and SCENE";
            Block b;
            b.what = it->second;
            b.at = n;
            if (space != std::string::npos) b.who = trimmed(std::string_view(head).substr(space));
            const bool needs = b.what == What::Set || b.what == What::Copy || b.what == What::Prefab || b.what == What::Delete;
            if (needs && b.who.empty()) return here + "[" + word + "] of what? [" + word + (b.what == What::Prefab ? " assets/prefabs/House.prefab]" : " #12]");
            if (!needs && !b.who.empty()) return here + "[" + word + "] stands alone; what it is like comes in the lines below";
            out.push_back(std::move(b));
            continue;
        }
        if (out.empty()) return here + "before the first block, as [SET #12]";
        const auto equals = line.find('=');
        if (equals == std::string::npos || equals == 0) return here + "\"" + line + "\" is no KEY=value";
        out.back().lines.push_back({trimmed(std::string_view(line).substr(0, equals)), trimmed(std::string_view(line).substr(equals + 1))});
    }
    if (out.empty()) return "there is nothing to do: blocks as [SET #12] come below the word do";
    return {};
}

}  // namespace schizo::editor::assistant
