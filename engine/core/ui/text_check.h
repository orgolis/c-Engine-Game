#pragma once

// What is not translated in a project: texts a language lacks, names that no file has, and texts
// that stand in a menu itself and so are the same in every language.

#include "ui/text_table.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace schizo::ui {

struct TextCheck {
    struct Language { std::string name; std::vector<std::string> missing, other_braces; };
    std::vector<Language>    languages;      // all but the first one
    std::vector<std::string> unknown;        // "assets/ui/menu.ui, line 4: text.menu.strat"
    std::vector<std::string> fixed;          // "assets/ui/menu.ui, line 7: Start the game"
    bool empty() const { return unknown.empty() && fixed.empty() && std::all_of(languages.begin(), languages.end(), [](const Language& l) { return l.missing.empty() && l.other_braces.empty(); }); }
};

namespace text_check_detail {
/// What stands in braces in a text, in order of the letters: a translation has to have the same.
inline std::vector<std::string> braces(std::string_view s) {
    std::vector<std::string> out;
    for (std::size_t at; (at = s.find('{')) != std::string_view::npos;) {
        const std::size_t end = s.find('}', at);
        if (end == std::string_view::npos) break;
        out.emplace_back(s.substr(at, end - at + 1));
        s.remove_prefix(end + 1);
    }
    std::sort(out.begin(), out.end());
    return out;
}
/// The letters of a text outside braces and marks: whether there is something to translate.
inline bool has_words(std::string_view s) {
    int letters = 0;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char shut = s[i] == '{' ? '}' : s[i] == '<' ? '>' : '\0';
        if (shut) if (const std::size_t end = s.find(shut, i); end != std::string_view::npos) { i = end; continue; }
        if (std::isalpha(static_cast<unsigned char>(s[i])) || static_cast<unsigned char>(s[i]) >= 0x80) ++letters;
    }
    return letters >= 2;
}
}  // namespace text_check_detail

/// `tables`: the languages by name, as parsed; `first`: the one that has everything. `menus`: the
/// `.ui` files of the project, path and contents. Nothing to say without tables.
inline TextCheck check_texts(const std::map<std::string, TextTable::Texts>& tables, const std::string& first,
                             const std::vector<std::pair<std::string, std::string>>& menus) {
    using namespace text_check_detail;
    TextCheck out;
    const auto all = tables.find(first);
    if (all == tables.end()) return out;
    for (const auto& [name, texts] : tables) {
        if (name == first) continue;
        TextCheck::Language l{name, {}, {}};
        for (const auto& [id, text] : all->second) {
            const auto it = texts.find(id);
            if (it == texts.end()) l.missing.push_back(id);
            else if (braces(it->second) != braces(text)) l.other_braces.push_back(id);
        }
        std::sort(l.missing.begin(), l.missing.end());
        std::sort(l.other_braces.begin(), l.other_braces.end());
        out.languages.push_back(std::move(l));
    }
    TextTable known;
    known.set(all->second, {}, first);
    for (const auto& [path, contents] : menus) {
        std::string_view rest = contents;
        for (int number = 1; !rest.empty(); ++number) {
            const std::size_t end = std::min(rest.find('\n'), rest.size());
            const std::string_view line = rest.substr(0, end);
            rest.remove_prefix(std::min(end + 1, rest.size()));
            const std::size_t begins = line.find_first_not_of(" \t");
            if (begins == std::string_view::npos || line[begins] == '#') continue;
            const std::string where = path + ", line " + std::to_string(number) + ": ";
            for (std::size_t at = 0; (at = line.find("{text.", at)) != std::string_view::npos; at += 6) {
                const std::size_t to = line.find_first_of("}:", at);
                if (to == std::string_view::npos) break;
                if (const std::string id(line.substr(at + 6, to - at - 6)); !known.find(id)) out.unknown.push_back(where + id);
            }
            for (const std::string_view what : {"text=\"", "hint=\""})
                if (const std::size_t at = line.find(what); at != std::string_view::npos) {
                    const std::size_t from = at + what.size(), to = line.find('"', from);
                    const std::string_view text = line.substr(from, to == std::string_view::npos ? to : to - from);
                    if (has_words(text)) out.fixed.push_back(where + std::string(text));
                }
        }
    }
    return out;
}

}  // namespace schizo::ui
