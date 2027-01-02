#pragma once

// The project's texts in the language the player has: `texts/<language>.txt` (ui/text_table.h
// says how a file looks). `en` is the language that has everything, or the first one by name when
// there is no English. Main opens them with the project, Play reads them again when it starts.

#include "ui/text_table.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace schizo::editor {

class GameTexts {
public:
    /// The files of a project, in its first language until another one is chosen.
    /// What cannot be read in them comes back, a line each.
    std::vector<std::string> open(const std::filesystem::path& project_dir) {
        folder_ = project_dir / "texts";
        chosen_.clear();
        return read();
    }
    std::vector<std::string> read() {
        languages_.clear();
        std::error_code ec;
        for (std::filesystem::directory_iterator it(folder_, ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".txt") languages_.push_back(it->path().stem().string());
        std::sort(languages_.begin(), languages_.end());
        if (const auto en = std::find(languages_.begin(), languages_.end(), "en"); en != languages_.end())
            std::rotate(languages_.begin(), en, en + 1);

        std::vector<std::string> errors;
        auto first = languages_.empty() ? schizo::ui::TextTable::Texts{} : file(languages_.front(), errors);
        table_.set(std::move(first), language() == first_language() ? schizo::ui::TextTable::Texts{} : file(language(), errors), language());
        return errors;
    }

    /// The first one is the one that has everything.
    const std::vector<std::string>& languages() const { return languages_; }
    /// The one that is shown; "" for a project without texts.
    std::string language() const { return has(chosen_) ? chosen_ : first_language(); }
    /// What the player chose, "" as long as they did not.
    const std::string& chosen() const { return chosen_; }
    bool choose(const std::string& language) {
        if (!has(language)) return false;
        if (chosen_ != language) { chosen_ = language; read(); }
        return true;
    }

    const schizo::ui::TextTable& table() const { return table_; }
    /// `s` as the player reads it.
    std::string shown(std::string s) const { table_.fill(s); return s; }
    /// What can be done with a thing ("Open"): the engine's own words in the player's language, others as they are.
    std::string prompt(const std::string& s) const {
        const char* id = schizo::ui::engine_text_id("engine.use.", s);
        return id ? *table_.find(id) : shown(s);
    }

private:
    std::string first_language() const { return languages_.empty() ? std::string() : languages_.front(); }
    bool has(const std::string& language) const { return std::find(languages_.begin(), languages_.end(), language) != languages_.end(); }
    schizo::ui::TextTable::Texts file(const std::string& language, std::vector<std::string>& errors) const {
        std::ifstream f(folder_ / (language + ".txt"), std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        std::vector<std::string> wrong;
        auto texts = schizo::ui::TextTable::parse(ss.str(), &wrong);
        for (const auto& w : wrong) errors.push_back("texts/" + language + ".txt, " + w);
        return texts;
    }

    std::filesystem::path    folder_;
    std::vector<std::string> languages_;
    std::string              chosen_;
    schizo::ui::TextTable    table_;
};

inline GameTexts& game_texts() { static GameTexts t; return t; }

}  // namespace schizo::editor
