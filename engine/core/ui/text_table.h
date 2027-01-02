#pragma once

// The texts of a game, each under a name, in one file per language: `texts/<language>.txt` in the
// project. A line is `id = text`; `#` starts a comment, `\n` is a new line:
//
//     # texts/en.txt
//     menu.resume = Resume
//     hud.ammo    = {player.ammo} of {player.reserve}
//
// Whatever the game shows may say `{text.menu.resume}`: a `.ui` file, the name of an item, a line of
// a script. What a language does not have is taken from the first one, so that a half translated game
// still says something. Without a table everything is shown as it is written. What the engine itself
// says (`engine.*`, engine_texts.h) is there in any case.

#include "ui/engine_texts.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::ui {

class TextTable {
public:
    using Texts = std::unordered_map<std::string, std::string>;

    /// The lines of a file. What cannot be read is named in `errors` and left out.
    static Texts parse(std::string_view file, std::vector<std::string>* errors = nullptr) {
        Texts out;
        if (file.starts_with("\xEF\xBB\xBF")) file.remove_prefix(3);      // some editors begin a file with it
        for (int number = 1; !file.empty(); ++number) {
            const std::size_t end = std::min(file.find('\n'), file.size());
            const std::string_view line = trimmed(file.substr(0, end));
            file.remove_prefix(std::min(end + 1, file.size()));
            if (line.empty() || line.front() == '#') continue;
            const std::size_t eq = line.find('=');
            const std::string id(trimmed(line.substr(0, std::min(eq, line.size()))));
            const auto wrong = [&](const std::string& what) { if (errors) errors->push_back("line " + std::to_string(number) + ": " + what); };
            if (eq == std::string_view::npos || id.empty()) { wrong("not `id = text`"); continue; }
            if (id.find_first_of("{} \t") != std::string::npos) { wrong("'" + id + "' cannot be a name: no spaces and braces"); continue; }
            if (!out.emplace(id, unescaped(trimmed(line.substr(eq + 1)))).second) wrong("'" + id + "' is there twice, the first one counts");
        }
        return out;
    }

    /// `first`: the language that has everything; `chosen` may lack some. `language`: what the player
    /// reads, for the engine's own texts.
    void set(Texts first, Texts chosen, std::string_view language = {}) {
        first_  = std::move(first);
        chosen_ = std::move(chosen);
        engine_ = engine_texts(language);
        static int next = 0;
        state_ = ++next;
    }
    /// Another number whenever the texts are others.
    int state() const { return state_; }

    const std::string* find(const std::string& id) const {
        if (const auto it = chosen_.find(id); it != chosen_.end()) return &it->second;
        const bool own = id.starts_with("engine.");
        if (own && engine_) if (const auto it = engine_->find(id); it != engine_->end()) return &it->second;
        if (const auto it = first_.find(id); it != first_.end()) return &it->second;
        if (!own) return nullptr;
        const auto& english = *engine_texts("en");
        const auto it = english.find(id);
        return it != english.end() ? &it->second : nullptr;
    }

    /// The same with every `{text.<id>}` replaced. Other braces stay, they are for whoever shows it. A name
    /// that no table has is shown as it is, so that it can be found. `{text.<id>:a|b}` puts a and b where
    /// that text says {0} and {1}.
    std::string filled(std::string_view s) const { return filled(s, 0); }
    /// The same in place; next to nothing for a text without one.
    void fill(std::string& s) const { if (s.find(kMark) != std::string::npos) s = filled(s, 0); }

    /// A text of the engine with {0}, {1}, ... filled in.
    std::string with(const std::string& id, const std::vector<std::string_view>& what) const {
        const std::string* text = find(id);
        return schizo::ui::with(text ? std::string_view(*text) : std::string_view(id), what);
    }

    /// Those of the first language that the chosen one does not have, in order.
    std::vector<std::string> missing() const {
        std::vector<std::string> out;
        for (const auto& [id, text] : first_)
            if (!chosen_.contains(id)) out.push_back(id);
        std::sort(out.begin(), out.end());
        return out;
    }
    bool empty() const { return first_.empty() && chosen_.empty(); }

private:
    static constexpr std::string_view kMark = "{text.";

    std::string filled(std::string_view s, int depth) const {
        std::string out;
        for (std::size_t at; (at = s.find(kMark)) != std::string_view::npos;) {
            // Its end: what it is given ({text.engine.pick_up:{text.item.torch}}) may have braces of its own.
            std::size_t end = at + kMark.size();
            for (int open = 1; end < s.size(); ++end)
                if (s[end] == '{') ++open;
                else if (s[end] == '}' && --open == 0) break;
            if (end >= s.size()) break;
            out += s.substr(0, at);
            std::string_view whole = s.substr(at + kMark.size(), end - at - kMark.size());
            const std::size_t colon = std::min(whole.find(':'), whole.size());
            const std::string id(whole.substr(0, colon));
            const std::string* text = find(id);
            std::vector<std::string> what;
            if (colon < whole.size() && depth < 4) {
                whole.remove_prefix(colon + 1);
                for (int open = 0;;) {
                    std::size_t to = 0;
                    for (; to < whole.size() && (whole[to] != '|' || open > 0); ++to) open += whole[to] == '{' ? 1 : whole[to] == '}' ? -1 : 0;
                    what.push_back(filled(whole.substr(0, to), depth + 1));
                    if (to >= whole.size()) break;
                    whole.remove_prefix(to + 1);
                }
            }
            if (!text || depth >= 4) out += id;
            else if (what.empty()) out += filled(*text, depth + 1);      // a text may use another
            else out += schizo::ui::with(filled(*text, depth + 1), {what.begin(), what.end()});
            s.remove_prefix(end + 1);
        }
        out += s;
        return out;
    }
    static std::string_view trimmed(std::string_view s) {
        const std::size_t a = s.find_first_not_of(" \t\r");
        return a == std::string_view::npos ? std::string_view{} : s.substr(a, s.find_last_not_of(" \t\r") - a + 1);
    }
    static std::string unescaped(std::string_view s) {
        std::string out;
        for (std::size_t i = 0; i < s.size(); ++i) {
            if (s[i] == '\\' && i + 1 < s.size() && (s[i + 1] == 'n' || s[i + 1] == '\\')) out += s[++i] == 'n' ? '\n' : '\\';
            else out += s[i];
        }
        return out;
    }

    Texts first_, chosen_;
    const Texts* engine_ = nullptr;      // the engine's own, in the language that is chosen
    int   state_ = 0;
};

}  // namespace schizo::ui
