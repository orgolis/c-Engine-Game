#pragma once

// ============================================================================
// A definition file open for editing: its blocks, each as it is written and as
// what it says; and which names there are to choose from.
// ============================================================================
//
// The text is the document. parse_items_doc() cuts a file into its blocks and what
// stands between them, and items_doc_to_text() puts it together again, byte for byte.
// Only a block that was changed is another text, and of it only the changed lines
// (def::change_block). A block the game cannot read stays in it as it is.
//
// DefinitionNames answers "which items are there" for a field that names one: what
// the game has loaded, and what the open file has beyond that.

#include "gameplay_definitions.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace schizo::ecs {

// ---- blocks as text ----------------------------------------------------------------------

struct DefinitionBlock {
    std::size_t kind = 0;      // in definition_types()
    std::string id, part;      // as DefinitionList has them; no id: the game does not read it
    std::string text;          // with the comment lines directly above it
    int         line = 0;      // where it begins
    std::size_t from = 0;      // where `text` is in the whole
    std::size_t above = 0;     // how much of it those comment lines are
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
            b.line  = line_number;
            b.from  = from;
            b.above = at - from;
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

// ---- a file as a document ------------------------------------------------------------------

struct ItemsDoc {
    struct Entry {
        std::size_t kind = 0;      // in definition_types()
        std::string gap;           // what stands before it: blank lines, comments of their own
        std::string above;         // the comment lines directly above it: they go where it goes
        std::string text;          // the block
        std::string written;       // the block as it was read ...
        def::Value  was;           // ... and what it said; empty: the game does not read it
        def::Value  now;           // what the form changes; then call edited()

        const DefinitionType& type() const { return definition_types()[kind]; }
        bool is(const char* word) const { return word == std::string(type().word); }
        template <class T> const T& as() const { return *static_cast<const T*>(now.get()); }
        template <class T> T&       as()       { return *static_cast<T*>(now.get()); }
        std::string id() const {
            if (now) return *type().fields().id(const_cast<void*>(now.get()));
            std::string word, id;
            std::istringstream(text) >> word >> id;
            return id;
        }
        std::string name() const {
            for (const def::Field& f : type().fields().all)
                if (now && std::string(f.line) == "name") return def::get_string(f, now.get());
            return {};
        }
        /// The text says what `now` is.
        void edited() { if (now) text = def::change_block(written, was, now); }
        /// Another text for it.
        void set_text(const std::string& t) {
            text = written = t;
            now = was = def::read_one(type().fields(), t);
        }
        void set_id(const std::string& id) {
            if (!now) return;
            *type().fields().id(now.get()) = id;
            edited();
        }
    };
    std::vector<Entry> entries;
    std::string tail;              // what stands behind the last one

    std::string line_end() const {
        const auto dos = [](const std::string& s) { return s.find("\r\n") != std::string::npos; };
        return dos(tail) || (!entries.empty() && dos(entries.front().text)) ? "\r\n" : "\n";
    }
    /// Puts an entry in, a blank line before it. What it stands before goes on as it was.
    void insert(std::size_t at, Entry e) {
        if (const std::string nl = line_end(); nl != "\n" && e.text.find('\r') == std::string::npos) {
            const auto dos = [](std::string& s) {
                std::string out;
                for (const char c : s) { if (c == '\n') out += '\r'; out += c; }
                s = std::move(out);
            };
            dos(e.above);
            std::string t = e.text;
            dos(t);
            e.set_text(t);
        }
        at = std::min(at, entries.size());
        if (at == entries.size()) {
            e.gap = std::move(tail);
            tail.clear();
        } else if (at == 0) {      // the comments at the top stay there
            e.gap = std::move(entries[0].gap);
            entries[0].gap.clear();
        } else {
            e.gap.clear();
        }
        if (at > 0) {
            std::string& last = entries[at - 1].text;
            if (!last.ends_with('\n')) last += line_end();
        }
        if (!e.gap.empty() && !e.gap.ends_with('\n')) e.gap += line_end();
        const std::size_t text = e.gap.find_last_not_of("\r\n");
        const std::size_t ends = static_cast<std::size_t>(std::count(e.gap.begin() + static_cast<std::ptrdiff_t>(text == std::string::npos ? 0 : text), e.gap.end(), '\n'));
        if ((at > 0 || text != std::string::npos) && ends < (text == std::string::npos ? 1u : 2u)) e.gap += line_end();
        if (at < entries.size() && entries[at].gap.find('\n') == std::string::npos) entries[at].gap = line_end() + entries[at].gap;
        entries.insert(entries.begin() + static_cast<std::ptrdiff_t>(at), std::move(e));
    }
    /// Takes one out, with the comment directly above it. Other comments stay.
    void erase(std::size_t at) {
        std::string gap = std::move(entries[at].gap);
        entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(at));
        std::string& next = at < entries.size() ? entries[at].gap : tail;
        if (gap.find_first_not_of(" \t\r\n") != std::string::npos) next = gap + next;
        else if (at == 0) next.erase(0, std::min(next.find_first_not_of("\r\n"), next.size()));
    }
    /// Two change places; what stands between stays where it is.
    void swap(std::size_t a, std::size_t b) {
        std::swap(entries[a], entries[b]);
        std::swap(entries[a].gap, entries[b].gap);
        for (const std::size_t i : {a, b}) if (i + 1 < entries.size() && !entries[i].text.ends_with('\n')) entries[i].text += line_end();
    }
};

inline ItemsDoc parse_items_doc(const std::string& text) {
    ItemsDoc doc;
    std::size_t at = 0;
    for (const DefinitionBlock& b : cut_definitions(text)) {
        ItemsDoc::Entry e;
        e.kind  = b.kind;
        e.gap   = text.substr(at, b.from - at);
        e.above = b.text.substr(0, b.above);
        e.set_text(b.text.substr(b.above));
        at = b.from + b.text.size();
        doc.entries.push_back(std::move(e));
    }
    doc.tail = text.substr(at);
    return doc;
}
inline std::string items_doc_to_text(const ItemsDoc& doc) {
    std::string s;
    for (const ItemsDoc::Entry& e : doc.entries) s += e.gap + e.above + e.text;
    return s + doc.tail;
}

// ---- names ---------------------------------------------------------------------------------

/// What a field that names something can name. The kinds are the `names("...")` of the
/// descriptions: a word of definition_types() is a thing of that type. Of others there is
/// no list (an attribute, a tag, a clip): then these are the ones in use anywhere.
class DefinitionNames {
public:
    DefinitionNames() = default;
    /// `open`: a document whose things count, too, saved or not.
    explicit DefinitionNames(const ItemsDoc* open) : open_(open) {}

    /// `thing`: what the name is in; a move is one of the same moveset.
    const std::set<std::string>& of(const std::string& kind, const void* moveset = nullptr) {
        if (kind == "move") {
            moves_.clear();
            if (moveset) for (const MeleeMove& m : static_cast<const MovesetDef*>(moveset)->moves) if (m.kind == MeleeMove::Kind::Attack) moves_.insert(m.id);
            return moves_;
        }
        if (!read_) read();
        return names_[kind];
    }
    /// It names nothing there is. Where any word can be right, none is missing.
    bool missing(const std::string& kind, const std::string& name, const void* moveset = nullptr) {
        if (name.empty()) return false;
        if (kind == "image" || kind == "model" || kind == "prefab" || kind == "scene" || kind == "sound") {
            const auto [at, fresh] = files_.try_emplace(name, false);
            std::error_code ec;
            if (fresh) at->second = std::filesystem::exists(std::filesystem::path(std::u8string(name.begin(), name.end())), ec);
            return !at->second;
        }
        return (kind == "move" || is_type(kind)) && !of(kind, moveset).count(name);
    }
    static bool is_type(const std::string& kind) {
        const auto& types = definition_types();
        return std::any_of(types.begin(), types.end(), [&](const DefinitionType& t) { return kind == t.word; });
    }

private:
    void read() {
        read_ = true;
        for (const char* w : {"Health", "Mana", "Stamina", "Damage", "DamageTaken", "MoveSpeed", "Armor"}) names_["attribute"].insert(w);
        for (const char* w : {"kinetic", "physical", "explosive", "fire", "cold", "shock", "poison", "magic"}) names_["damage type"].insert(w);
        for (const char* w : {"status.stunned", "status.disarmed", "status.hidden"}) names_["tag"].insert(w);
        names_["damage type or heal"].insert("heal");
        names_["label or all"].insert("all");
        for (const DefinitionType& t : definition_types()) {
            const def::Fields& f = t.fields();
            t.each([&](const void* thing) { add(t, f, thing); });
        }
        if (open_)
            for (const ItemsDoc::Entry& e : open_->entries) if (e.now) add(e.type(), e.type().fields(), e.now.get());
        for (const auto& e : schizo::vfx::builtin_effect_registry()) names_["effect"].insert(e.id);
        for (const char* w : {"damage type or heal", "label or all"}) {
            const std::string all = w, of = all.substr(0, all.find(" or "));
            names_[of].insert(names_[all].begin(), names_[all].end());
            names_[all] = names_[of];
        }
        names_["label"].erase("all");
        names_["damage type"].erase("heal");
        for (const std::string& e : names_["effect"]) {
            for (const char* stage : {"_windup", "_cast", "_trail", "_beam", "_hit", "_area", "_self", "_zone"})
                if (e.size() > std::string(stage).size() && e.ends_with(stage)) names_["effects of"].insert(e.substr(0, e.size() - std::string(stage).size()));
            names_["effect on"].insert(e.ends_with("_on") ? e.substr(0, e.size() - 3) : e);
        }
    }
    void add(const DefinitionType& t, const def::Fields& f, const void* thing) {
        if (const std::string& id = *f.id(const_cast<void*>(thing)); !id.empty()) names_[t.word].insert(id);
        def::for_each_name(f, thing, [&](const def::Field& field, const std::string& name) {
            const std::string kind = field.names_a;
            if (kind != "move" && !is_type(kind)) names_[kind].insert(name);
        });
    }

    const ItemsDoc* open_ = nullptr;
    bool read_ = false;
    std::map<std::string, std::set<std::string>> names_;
    std::set<std::string> moves_;
    std::map<std::string, bool> files_;
};

/// The names a thing uses that nothing has: "ammunition item: ammo_9mm".
inline std::vector<std::string> missing_names(const DefinitionType& type, const void* thing, DefinitionNames& names) {
    std::vector<std::string> out;
    const void* moveset = type.word == std::string("moveset") ? thing : nullptr;
    def::for_each_name(type.fields(), thing, [&](const def::Field& f, const std::string& name) {
        if (names.missing(f.names_a, name, moveset)) out.push_back(std::string(f.name) + ": " + name);
    });
    return out;
}

}  // namespace schizo::ecs
