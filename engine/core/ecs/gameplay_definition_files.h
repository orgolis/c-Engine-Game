#pragma once

// ============================================================================
// Making and changing definition files (gameplay_definitions.h): an .items file
// split into one file for each thing, a file for a new thing, a copy that is a
// thing of its own. For tools; a running game only reads.
// ============================================================================
//
// The blocks are cut out of the text as they are written, comments and all, and
// never go through the writers of the Items window. No existing file is ever
// overwritten here.

#include "gameplay_definitions.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace schizo::ecs {

// ---- blocks as text ----------------------------------------------------------------------

struct DefinitionBlock {
    std::size_t kind = 0;      // in definition_types()
    std::string id, part;      // as DefinitionList has them; no id: the game does not read it
    std::string text;          // with the comment lines directly above it
    int         line = 0;      // where it begins
};

/// The blocks of a text, in order, each as it is written.
inline std::vector<DefinitionBlock> cut_definitions(const std::string& text) {
    const auto& types = definition_types();
    std::vector<DefinitionBlock> out;
    constexpr std::size_t none = std::string::npos;
    std::size_t begin = none, comments = none;       // of the open block; of the comment lines directly above this line
    auto close = [&](std::size_t end) {
        if (begin == none) return;
        out.back().text = text.substr(begin, end - begin);
        const auto one = types[out.back().kind].list();
        one->read(out.back().text);
        if (one->size() == 1) { out.back().id = one->id(0); out.back().part = one->part(0); }
        begin = none;
    };
    int line_number = 0;
    for (std::size_t at = 0, next; at < text.size(); at = next) {
        next = text.find('\n', at);
        next = next == none ? text.size() : next + 1;
        ++line_number;
        std::string word;
        std::istringstream(text.substr(at, next - at)) >> word;
        if (begins_definition(word, begin != none)) {
            const std::size_t from = comments != none ? comments : at;
            close(from);                             // one that has no `end`
            DefinitionBlock b;
            while (word != types[b.kind].word) ++b.kind;
            b.line = line_number;
            out.push_back(std::move(b));
            begin = from;
            comments = none;
        } else if (word == "end" && begin != none) {
            close(next);
            comments = none;
        } else if (!word.empty() && word[0] == '#') {
            if (comments == none) comments = at;
        } else {
            comments = none;
        }
    }
    close(text.size());
    return out;
}

/// The same text for another thing: its id (a tree: the `tree` line of every skill).
inline std::string with_definition_id(const DefinitionType& type, const std::string& text, const std::string& id) {
    std::string out;
    bool inside = false, named = false;
    std::string line_end = "\n";
    auto set_value = [&](std::string line, const char* word) {     // the word after `word`
        const std::size_t stop = line.find_last_not_of("\r\n") + 1;
        std::size_t a = line.find(word) + std::string(word).size();
        a = std::min(stop, line.find_first_not_of(" \t", a));
        const std::size_t b = std::min(stop, line.find_first_of(" \t\r\n", a));
        const std::string before = line.substr(0, a);
        return before + (before.empty() || before.back() == ' ' || before.back() == '\t' ? "" : " ") + id + line.substr(b);
    };
    auto name_it = [&] {      // a skill without a `tree` line belongs to a tree too
        if (inside && type.whole && !named) {
            if (!out.empty() && out.back() != '\n') out += line_end;
            out += std::string("  ") + type.whole + " " + id + line_end;
        }
        inside = false;
    };
    for (std::size_t at = 0, next; at < text.size(); at = next) {
        next = text.find('\n', at);
        next = next == std::string::npos ? text.size() : next + 1;
        std::string line = text.substr(at, next - at), word;
        std::istringstream(line) >> word;
        if (word == type.word && !(inside && !begins_definition(word, true))) {
            name_it();
            inside = true;
            named  = false;
            line_end = line.size() > 1 && line[line.size() - 2] == '\r' ? "\r\n" : "\n";
            if (!type.whole) line = set_value(line, type.word);
        } else if (inside && word == "end") {
            name_it();
        } else if (inside && type.whole && word == type.whole) {
            line  = set_value(line, type.whole);
            named = true;
        }
        out += line;
    }
    name_it();
    return out;
}

// ---- names ---------------------------------------------------------------------------------

inline std::filesystem::path path_of(const std::string& utf8) { return std::filesystem::path(std::u8string(utf8.begin(), utf8.end())); }

/// An id as a file name that every system takes: what a name cannot have becomes `_`.
inline std::string file_name_for_id(std::string id) {
    for (char& c : id)
        if (static_cast<unsigned char>(c) < 0x20 || std::string("<>:\"/\\|?*").find(c) != std::string::npos) c = '_';
    if (id.empty()) id = "_";
    if (id.front() == '.') id.front() = '_';
    if (id.back() == '.') id.back() = '_';
    // Windows keeps these names to itself, also with an ending.
    const std::size_t dot = id.find('.');
    std::string stem = id.substr(0, dot);
    for (char& c : stem) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const std::set<std::string> devices = {"CON", "PRN", "AUX", "NUL"};
    const bool port = stem.size() == 4 && (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0) && std::isdigit(static_cast<unsigned char>(stem[3]));
    if (devices.count(stem) || port) id.insert(stem.size(), "_");
    return id;
}

/// The id a file's name stands for: "rifle - Copy (2).weapon" is rifle_Copy_2.
inline std::string id_for_file(const std::filesystem::path& file) {
    std::string name = shown_path(file.filename());
    if (const DefinitionType* t = definition_type_of(file)) name.resize(name.size() - std::string(t->ending).size());
    for (char& c : name) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 0x80 && !std::isalnum(u) && c != '_' && c != '-' && c != '.') c = ' ';
    }
    std::string id, word;
    for (std::istringstream words(name); words >> word;)
        if (word != "-") id += (id.empty() ? "" : "_") + word;
    return id.empty() ? "new" : id;
}

/// `wanted`, or with a number behind it when a thing of this kind has that id: one in
/// `there`, or one the game has.
inline std::string free_definition_id(const DefinitionType& type, const std::string& wanted, const Definitions& there) {
    std::size_t k = 0;
    while (definition_types()[k].word != std::string(type.word)) ++k;
    const DefinitionList& list = *there.kinds[k].list;
    auto taken = [&](const std::string& id) {
        for (std::size_t i = 0; i < list.size(); ++i) if (list.id(i) == id) return true;
        return list.in_game(id);
    };
    std::string id = wanted;
    for (int n = 2; taken(id); ++n) id = wanted + "_" + std::to_string(n);
    return id;
}

/// The text of a new file of this kind.
inline std::string new_definition_text(const DefinitionType& type, const std::string& id) {
    std::string s = type.starter;
    for (std::size_t at = 0; (at = s.find("{id}", at)) != std::string::npos; at += id.size()) s.replace(at, 4, id);
    return s;
}

// ---- writing files -------------------------------------------------------------------------

struct DefinitionFile { std::size_t kind; std::string id, text; std::filesystem::path path; };

namespace detail {
inline std::string lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

/// Gives each its path, <folder of its kind>/<id>.<ending>. Two ids that would be one file
/// (one in capitals; a sign that a name cannot have) get a number. Returns a file that
/// is in the way, or an empty path.
inline std::filesystem::path name_definition_files(const std::filesystem::path& dir, std::vector<DefinitionFile>& files) {
    namespace fs = std::filesystem;
    std::map<std::string, fs::path> there;                   // in small letters: they are one name on Windows
    std::set<std::string> mine;
    auto key = [](const DefinitionFile& f, const std::string& name) { return lower_ascii(definition_types()[f.kind].folder + ("/" + name + definition_types()[f.kind].ending)); };
    for (const DefinitionType& t : definition_types()) {
        std::error_code ec;
        for (fs::directory_iterator it(dir / t.folder, ec), end; !ec && it != end; it.increment(ec))
            there.emplace(lower_ascii(std::string(t.folder) + "/" + shown_path(it->path().filename())), it->path());
    }
    auto take = [&](DefinitionFile& f, const std::string& name) {
        mine.insert(key(f, name));
        const DefinitionType& t = definition_types()[f.kind];
        f.path = dir / t.folder / path_of(name + t.ending);
    };
    for (DefinitionFile& f : files) {                        // first those that are called as they are
        const std::string name = file_name_for_id(f.id);
        if (name != f.id || mine.count(key(f, name))) continue;
        if (const auto at = there.find(key(f, name)); at != there.end()) return at->second;
        take(f, name);
    }
    for (DefinitionFile& f : files) {
        if (!f.path.empty()) continue;
        const std::string name = file_name_for_id(f.id);
        std::string numbered = name;
        for (int n = 2; mine.count(key(f, numbered)) || there.count(key(f, numbered)); ++n) numbered = name + "_" + std::to_string(n);
        take(f, numbered);
    }
    return {};
}

/// Files that are taken away again unless they are kept.
struct WrittenFiles {
    std::vector<std::filesystem::path> files, folders;
    bool kept = false;
    bool write(const std::filesystem::path& p, const std::string& text) {
        namespace fs = std::filesystem;
        std::error_code ec;
        if (fs::exists(p, ec)) return false;
        for (fs::path d = p.parent_path(); !d.empty() && !fs::exists(d, ec); d = d.parent_path()) folders.push_back(d);
        fs::create_directories(p.parent_path(), ec);
        std::ofstream f(p, std::ios::binary);
        if (!f) return false;
        files.push_back(p);
        f << text;
        f.close();
        return !f.fail();
    }
    ~WrittenFiles() {
        if (kept) return;
        std::error_code ec;
        for (const auto& f : files) std::filesystem::remove(f, ec);
        std::sort(folders.begin(), folders.end());
        for (auto f = folders.rbegin(); f != folders.rend(); ++f) std::filesystem::remove(*f, ec);   // only an empty one goes
    }
};
}  // namespace detail

struct SplitResult {
    bool                     done = false;
    std::string              why;           // not done: the reason. Everything is as it was
    std::size_t              things = 0;    // now in files of their own
    std::vector<std::string> not_taken;     // blocks another file overrides, or the game cannot read
    std::vector<std::filesystem::path> written, put_away;   // the new files; what the .items files are now
};

/// Makes a file of its own for each thing in these .items files (none named: in all of
/// the folder's), reads everything back, and only if the game gets exactly the same
/// from it are the .items files put away, as `<name>.items.bak`. `dir` is the project's
/// assets/gameplay.
inline SplitResult split_items_files(const std::filesystem::path& dir, const std::vector<std::filesystem::path>& which = {}) {
    namespace fs = std::filesystem;
    const auto& types = definition_types();
    SplitResult out;
    auto no = [&](std::string why) { out = {}; out.why = std::move(why); return out; };
    detail::WrittenFiles written;
    std::vector<std::pair<fs::path, fs::path>> moved;
    std::error_code ec;
    try {
        const Definitions before = read_definitions(dir);
        auto name = [&](const fs::path& p) { return shown_path(p.lexically_relative(dir)); };
        std::vector<char> chosen(before.files.size(), 0);
        for (std::size_t i = 0; i < before.files.size(); ++i) chosen[i] = which.empty() && is_items_file(before.files[i]);
        for (const fs::path& w : which) {
            bool found = false;
            for (std::size_t i = 0; i < before.files.size(); ++i)
                if (is_items_file(before.files[i]) && fs::equivalent(w, before.files[i], ec)) { chosen[i] = 1; found = true; }
            if (!found) return no(shown_path(w.filename()) + " is not an .items file in " + shown_path(dir) + ", so the game does not read it.");
        }

        // The blocks as text, and beside each the one the readers found.
        std::vector<std::vector<std::vector<const DefinitionBlock*>>> nth(before.files.size());   // [file][kind][nth]
        std::vector<std::vector<DefinitionBlock>> blocks(before.files.size());
        std::vector<fs::path> sources;
        for (std::size_t i = 0; i < before.files.size(); ++i) {
            if (!chosen[i]) continue;
            sources.push_back(before.files[i]);
            std::string text;
            if (!read_definition_file(before.files[i], text)) return no(name(before.files[i]) + " cannot be read.");
            blocks[i] = cut_definitions(text);
            nth[i].resize(types.size());
            for (const DefinitionBlock& b : blocks[i]) {
                if (!b.id.empty()) nth[i][b.kind].push_back(&b);
                else out.not_taken.push_back(std::string(types[b.kind].word) + " without an id in line " + std::to_string(b.line) + " of " + name(before.files[i]) + ": the game does not read it");
            }
            for (std::size_t k = 0; k < types.size(); ++k) {
                const auto list = types[k].list();
                list->read(text);
                bool same = list->size() == nth[i][k].size();
                for (std::size_t n = 0; same && n < list->size(); ++n) same = list->id(n) == nth[i][k][n]->id && list->part(n) == nth[i][k][n]->part;
                if (!same) return no(name(before.files[i]) + ": its " + types[k].word + " blocks cannot be told apart. Is an `end` missing?");
            }
        }
        if (sources.empty()) return no("There is no .items file in " + shown_path(dir) + ".");

        // What counts goes into the new files; what does not would count there, and change the game.
        std::vector<DefinitionFile> files;
        for (std::size_t k = 0; k < types.size(); ++k) {
            const auto& kind = before.kinds[k];
            std::map<std::string, std::size_t> file_of;
            std::map<std::string, std::size_t> elsewhere;                // a tree: a file that is not split and has skills of it
            for (std::size_t i = 0; i < kind.from.size(); ++i)
                if (!chosen[kind.from[i].file]) elsewhere.emplace(kind.list->id(i), kind.from[i].file);
            for (std::size_t i = 0; i < kind.from.size(); ++i) {
                const auto from = kind.from[i];
                const std::string& id = kind.list->id(i);
                if (!chosen[from.file]) continue;
                if (const auto other = elsewhere.find(id); other != elsewhere.end())
                    return no(std::string(types[k].label) + " '" + id + "' is in " + name(before.files[from.file]) + " and in " + name(before.files[other->second]) + ". Split all .items files at once.");
                const auto [at, fresh] = file_of.try_emplace(id, files.size());
                if (fresh) files.push_back({k, id, {}, {}});
                std::string& text = files[at->second].text;
                if (!text.empty()) text += "\n";
                text += nth[from.file][k][from.nth]->text;
                if (text.back() != '\n') text += "\n";
            }
        }
        for (const auto& u : before.unused)
            if (chosen[u.from.file])
                out.not_taken.push_back(definition_name(types[u.kind], u.id, u.part) + " of " + name(before.files[u.from.file]) + ": " +
                                        (u.by == u.from.file ? "it is there again further down" : name(before.files[u.by]) + " has it too") + ", and that one counts");
        if (files.empty() && out.not_taken.empty()) return no("There is nothing in it to split.");

        const fs::path in_the_way = detail::name_definition_files(dir, files);
        if (!in_the_way.empty()) return no(name(in_the_way) + " is there already. Rename or delete it first.");
        for (const DefinitionFile& f : files)
            if (!written.write(f.path, f.text)) return no(name(f.path) + " could not be written.");

        const std::string differs = definitions_differ(before, read_definitions(dir, sources));
        if (!differs.empty()) return no(differs + " would not be the same afterwards.");

        for (const fs::path& s : sources) {
            fs::path to = s;
            to += ".bak";
            for (int n = 2; fs::exists(to, ec); ++n) { to = s; to += ".bak_" + std::to_string(n); }
            fs::rename(s, to, ec);
            if (ec) {
                for (const auto& [was, is] : moved) fs::rename(is, was, ec);
                return no(name(s) + " could not be put away.");
            }
            moved.emplace_back(s, to);
        }
        out.done   = true;
        out.things = files.size();
        out.written = written.files;
        for (const auto& m : moved) out.put_away.push_back(m.second);
        written.kept = true;
        return out;
    } catch (const std::exception& e) {      // a name the system does not take
        for (const auto& [was, is] : moved) fs::rename(is, was, ec);
        return no(e.what());
    }
}

/// Writes each thing of a text into a file of its own, but not one the folder defines
/// already, and overwrites nothing. Returns the new files; empty: nothing was missing, or
/// it did not work (then nothing is written).
inline std::vector<std::filesystem::path> write_definitions(const std::filesystem::path& dir, const std::string& text) {
    const Definitions there = read_definitions(dir);
    std::vector<DefinitionFile> files;
    for (const DefinitionBlock& b : cut_definitions(text)) {
        const DefinitionList& list = *there.kinds[b.kind].list;
        bool has = b.id.empty();
        for (std::size_t i = 0; i < list.size() && !has; ++i) has = list.id(i) == b.id;
        if (has) continue;
        auto at = std::find_if(files.begin(), files.end(), [&](const DefinitionFile& f) { return f.kind == b.kind && f.id == b.id; });
        if (at == files.end()) at = files.insert(files.end(), {b.kind, b.id, {}, {}});
        at->text += (at->text.empty() ? "" : "\n") + b.text;
    }
    detail::WrittenFiles written;
    if (!detail::name_definition_files(dir, files).empty()) return {};
    for (const DefinitionFile& f : files)
        if (!written.write(f.path, f.text)) return {};
    written.kept = true;
    return written.files;
}

/// After a file, or a folder with files in it, was copied: each copied definition gets an
/// id of its own, made from its new file name, so it is a new thing and not the old one
/// twice. `dir` is the project's assets/gameplay. Returns "<file>: <new id>" for each.
inline std::vector<std::string> give_copies_their_own_ids(const std::filesystem::path& dir, const std::vector<std::filesystem::path>& copies) {
    namespace fs = std::filesystem;
    std::vector<fs::path> files;
    std::error_code ec;
    for (const fs::path& c : copies) {
        if (!fs::is_directory(c, ec)) { if (definition_type_of(c)) files.push_back(c); continue; }
        for (auto& f : definition_files(c)) if (definition_type_of(f)) files.push_back(std::move(f));
    }
    std::vector<std::string> said;
    std::vector<fs::path> to_do = files;
    for (const fs::path& there : definition_files(dir))       // as the folder names it
        for (const fs::path& f : files) if (fs::equivalent(there, f, ec)) to_do.push_back(there);
    for (const fs::path& f : files) {
        const DefinitionType& type = *definition_type_of(f);
        std::string text;
        if (!read_definition_file(f, text)) continue;
        const Definitions there = read_definitions(dir, to_do);   // the ones done are among them
        const std::string id = free_definition_id(type, id_for_file(f), there);
        std::ofstream out(f, std::ios::binary | std::ios::trunc);
        out << with_definition_id(type, text, id);
        out.close();
        std::erase_if(to_do, [&](const fs::path& p) { return p == f || fs::equivalent(p, f, ec); });
        if (!out.fail()) said.push_back(shown_path(f.filename()) + ": " + id);
    }
    return said;
}

}  // namespace schizo::ecs
