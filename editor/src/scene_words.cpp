#include "scene_words.h"

#include "component_inspector.h"
#include "field_edits.h"
#include "prefab_copies.h"        // words_for_own

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace schizo::editor {

namespace {

template <class One>
void each_line(std::string_view text, One&& one) {
    while (!text.empty()) {
        const std::size_t end = text.find('\n');
        std::string_view  line = text.substr(0, end);
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        one(line);
    }
}

struct Object {
    std::string id, name, parent, settings;
    std::vector<std::string> gameplay;      // "Health<tab>bytes"
};
struct Parsed {
    std::string                                  header;
    std::vector<Object>                          objects;
    std::unordered_map<std::string, std::size_t> by_id;
    const Object* find(const std::string& id) const {
        const auto at = by_id.find(id);
        return at == by_id.end() ? nullptr : &objects[at->second];
    }
};

Parsed parse(const FileVersion& v) {
    Parsed out;
    Object* now = nullptr;
    each_line(v.text, [&](std::string_view line) {
        if (line.starts_with("[ENTITY_")) {
            now = &out.objects.emplace_back();
            now->id = std::string(line.substr(8, line.size() - 9));
            return;
        }
        if (!line.empty() && line[0] == '[') { now = nullptr; return; }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) return;
        const std::string_view key = line.substr(0, eq), value = line.substr(eq + 1);
        if (!now) {
            // (how many there are, and the format: nobody has changed these)
            if (key != "ENTITY_COUNT" && !key.ends_with("_VERSION")) out.header += std::string(line) + "\n";
        } else if (key == "ID")           now->id = value;
        else if (key == "NAME")           now->name = value;
        else if (key == "PARENT_ID")      now->parent = value;
        else if (key == "COMPONENT")      now->gameplay.emplace_back(value);
        else if (!key.starts_with("PREFAB_OWN") && !key.starts_with("PREFAB_GONE")) now->settings += std::string(line) + "\n";
    });
    for (std::size_t i = 0; i < out.objects.size(); ++i) out.by_id.emplace(out.objects[i].id, i);
    now = nullptr;
    each_line(v.gameplay, [&](std::string_view line) {
        if (line.empty() || line[0] == '#') return;
        if (line.starts_with("OBJECT ") || line.starts_with("ENTITY ")) {
            const std::string id(line.substr(7, line.find(' ', 7) - 7));
            const auto        at = line[0] == 'O' ? out.by_id.find(id) : out.by_id.end();
            now = at == out.by_id.end() ? nullptr : &out.objects[at->second];
        } else if (now) {
            now->gameplay.emplace_back(line);
        }
    });
    return out;
}

/// What to call it when it is counted: a light, a terrain, an object.
std::string kind_of(const Object& o) {
    static constexpr std::pair<std::string_view, std::string_view> kinds[] = {
        {"HAS_LIGHT=1", "light"}, {"HAS_TERRAIN=1", "terrain"}, {"HAS_CAMERA=1", "camera"}, {"HAS_WATER=1", "water"}, {"LIGHT_TYPE=", "light"},
        {"TERRAIN_RESOLUTION=", "terrain"}, {"WATER_TYPE=", "water"}};
    for (const auto& [line, kind] : kinds)
        if (o.settings.starts_with(line) || o.settings.find("\n" + std::string(line)) != std::string::npos) return std::string(kind);
    return "object";
}

std::string value_of(const std::string& lines) {
    const std::size_t eq = lines.find('='), end = lines.find('\n');
    return eq == std::string::npos || end != lines.size() - 1 ? std::string() : lines.substr(eq + 1, end - eq - 1);
}

/// "light intensity 800 to 1200"; without the values when they are long or several.
std::string words_of(const FieldChange& c) {
    if (c.key == "TRANSFORM_POS") return "moved";
    if (c.key == "TRANSFORM_ROT") return "turned";
    if (c.key == "TRANSFORM_SCALE") return "scaled";
    if (c.key == "ACTIVE") return value_of(c.after) == "1" ? "switched on" : "switched off";
    if (c.key.starts_with("HAS_")) {
        std::string what = c.key.substr(4);
        for (char& x : what) x = x == '_' ? ' ' : static_cast<char>(x >= 'A' && x <= 'Z' ? x + 32 : x);
        return value_of(c.after) == "1" ? "has " + what + " now" : "has no " + what + " any more";
    }
    std::string       words = words_for_own(c.key);
    const std::string was = value_of(c.before), is = value_of(c.after);
    if (was.size() + is.size() < 40 && was.find(',') == std::string::npos && is.find(',') == std::string::npos && !was.empty() && !is.empty()) words += " " + was + " to " + is;
    return words;
}

std::string list_of(const std::vector<std::string>& words) {
    std::string out;
    for (std::size_t i = 0; i < words.size() && i < 6; ++i) out += (i ? ", " : "") + words[i];
    if (words.size() > 6) out += " and " + std::to_string(words.size() - 6) + " more";
    return out;
}

std::string counted(std::size_t n, const std::string& kind, const char* what) {
    const bool many = n != 1 && kind != "water";
    return std::to_string(n) + " " + kind + (many ? "s " : " ") + what;
}

FileDifference objects_differ(const FileVersion& before, const FileVersion& after) {
    const Parsed was = parse(before), is = parse(after);
    FileDifference out;
    std::map<std::string, std::size_t> added, gone, changed;      // by kind
    const auto below = [](const Parsed& p, const Object& o, const Parsed& other) {      // it hangs on one that is new, or gone, itself
        return !o.parent.empty() && p.find(o.parent) && !other.find(o.parent);
    };
    for (const Object& o : is.objects) {
        const Object* old = was.find(o.id);
        if (!old) {
            ++added[kind_of(o)];
            if (!below(is, o, was)) {
                const auto hangs = std::count_if(is.objects.begin(), is.objects.end(), [&](const Object& c) { return c.parent == o.id; });
                out.all.push_back({o.name, hangs ? "added, with " + std::to_string(hangs) + " below it" : "added"});
            }
            continue;
        }
        std::vector<std::string> words;
        if (old->name != o.name) words.push_back("was called " + old->name);
        if (old->parent != o.parent) {
            const Object* p = is.find(o.parent);
            words.push_back(p ? "hangs on " + p->name : "hangs on nothing");
        }
        // Of a component that is new or gone, only that it is.
        const FieldChanges       fields = changed_fields(old->settings, o.settings);
        std::vector<std::string> whole;
        for (const FieldChange& c : fields) if (c.key.starts_with("HAS_")) whole.push_back(c.key.substr(4) + "_");
        for (const FieldChange& c : fields)
            if (std::none_of(whole.begin(), whole.end(), [&](const std::string& w) { return c.key.starts_with(w); })) words.push_back(words_of(c));
        if (old->gameplay != o.gameplay)
            for (const std::string& own : own_components(component_state(old->gameplay), component_state(o.gameplay))) words.push_back(words_for_own(own));
        if (words.empty()) continue;
        ++changed[kind_of(o)];
        out.all.push_back({o.name, list_of(words)});
    }
    for (const Object& o : was.objects)
        if (!is.find(o.id)) {
            ++gone[kind_of(o)];
            if (!below(was, o, is)) out.all.push_back({o.name, "deleted"});
        }
    std::vector<std::string> head;
    for (const FieldChange& c : changed_fields(was.header, is.header)) head.push_back(words_of(c));
    if (!head.empty()) out.all.insert(out.all.begin(), {std::string(), list_of(head)});
    const auto put = [&](const std::map<std::string, std::size_t>& n, const char* what) {
        for (const auto& [kind, count] : n) out.in_short += (out.in_short.empty() ? "" : ", ") + counted(count, kind, what);
    };
    put(added, "added");
    put(gone, "deleted");
    put(changed, "changed");
    if (!head.empty()) out.in_short += out.in_short.empty() ? "the scene's own settings changed" : ", and the scene's own settings";
    return out;
}

/// Files of lines that begin with a word: materials, data types, settings.
FileDifference lines_differ(const std::string& before, const std::string& after) {
    std::map<std::string, int> count;
    each_line(before, [&](std::string_view l) { --count[std::string(l)]; });
    each_line(after, [&](std::string_view l) { ++count[std::string(l)]; });
    std::size_t more = 0, less = 0;
    FileDifference out;
    const auto word = [](const std::string& l) { const auto a = l.find_first_not_of(" \t"); return a == std::string::npos ? std::string() : l.substr(a, l.find_first_of("= \t", a) - a); };
    std::map<std::string, std::pair<std::string, std::string>> by_word;      // was, is
    for (const auto& [line, n] : count) {
        if (n == 0 || line.empty()) continue;
        (n > 0 ? more : less) += static_cast<std::size_t>(n > 0 ? n : -n);
        auto& w = by_word[word(line)];
        (n > 0 ? w.second : w.first) = line;
    }
    for (const auto& [name, w] : by_word) {
        if (out.all.size() == 50) break;
        const auto rest = [&](const std::string& l) { const auto a = l.find(name); return a == std::string::npos || a + name.size() >= l.size() ? std::string() : l.substr(a + name.size() + 1); };
        const std::string was = rest(w.first), is = rest(w.second);
        out.all.push_back({{}, name + (w.first.empty() ? " " + is + ": new" : w.second.empty() ? " " + was + ": gone" : was.size() + is.size() < 80 ? " " + was + " to " + is : " changed")});
    }
    if (more || less) out.in_short = more == less ? std::to_string(more) + (more == 1 ? " line changed" : " lines changed")
                                                  : std::to_string(more) + " new lines, " + std::to_string(less) + " taken out";
    return out;
}

}  // namespace

FileDifference difference_of(const std::string& path, const FileVersion& before, const FileVersion& after) {
    const auto ends = [&](std::string_view e) { return path.size() > e.size() && path.compare(path.size() - e.size(), e.size(), e) == 0; };
    const bool objects = ends(".scene") || ends(".prefab");
    const auto binary  = [](const std::string& t) { return std::string_view(t).substr(0, 4096).find('\0') != std::string_view::npos; };
    FileDifference out;
    if (binary(before.text) || binary(after.text)) out.in_short = before.text == after.text ? "" : "another file";
    else if (objects)                              out = objects_differ(before, after);
    else                                           out = lines_differ(before.text, after.text);
    if (before.text.empty() && !after.text.empty()) out.in_short = "new" + (objects && !out.in_short.empty() ? ": " + out.in_short : std::string());
    else if (after.text.empty() && !before.text.empty()) { out.in_short = "deleted"; out.all.clear(); }
    if (out.in_short.empty()) out.in_short = "no difference";
    return out;
}

}  // namespace schizo::editor
