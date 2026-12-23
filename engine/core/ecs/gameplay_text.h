#pragma once

// ============================================================================
// GameplayText — change one thing in a gameplay file or a saved game, and
// nothing else (gws project).
// ============================================================================
//
// A tool that loads such a file into a world and writes the world back writes
// what IT makes of the file: a scene's file came back as a saved game, with a Save
// Id for every object, and without what the tool does not know. Here the file
// stays text, and a change is a change of one line.
//
// Both kinds have the same form: a heading for each object, then a line for each
// of its components ("<name>\t<hex>").
//
//     OBJECT x4556123987 off     a scene's .gameplay file: the object's permanent ID
//     ENTITY 5 off               the same up to 0.9.48: its place in the scene
//     ENTITY 500                 a saved game: its Save Id

#include "authorable_components.h"
#include "component_serialize.h"
#include "world.h"
#include "../assets/permanent_id.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace schizo::ecs {

class GameplayText {
public:
    struct Object {
        uint64_t key = 0;
        bool     off = false;
        size_t   line = 0;            // its heading
        size_t   end = 0;             // past the last line that belongs to it
    };

    explicit GameplayText(const std::string& text) {
        size_t from = 0;
        for (size_t nl; (nl = text.find('\n', from)) != std::string::npos; from = nl + 1) lines_.push_back(text.substr(from, nl - from));
        if (from < text.size()) lines_.push_back(text.substr(from));    // the last line has no end: it gets one
        lines_.push_back("");
        if (lines_.size() > 1 && lines_[0].ends_with('\r')) cr_ = "\r";
        index();
    }
    std::string text() const {
        std::string s;
        for (size_t i = 0; i < lines_.size(); ++i) s += (i ? "\n" : "") + lines_[i];
        return s;
    }

    const std::vector<Object>& objects() const { return objects_; }
    const Object* find(uint64_t key) const {
        for (const Object& o : objects_) if (o.key == key) return &o;
        return nullptr;
    }
    /// A saved game, not the file of a scene.
    bool saved_game() const { return head("SAVEGAME ") != std::string::npos; }
    /// A scene's file that names its objects by their permanent IDs.
    bool permanent_ids() const { return head("GAMEPLAY_VERSION=") != std::string::npos; }
    /// Why it must not be read or changed here; empty when it may.
    std::string problem() const {
        if (const size_t i = head("GAMEPLAY_VERSION="); i != std::string::npos && std::atoi(lines_[i].c_str() + 17) > gws::assets::kSceneFormat)
            return "it was saved by a newer version of the engine";
        for (const std::string& l : lines_)
            if (l.starts_with("<<<<<<< ")) return "it has a merge conflict that nobody has resolved yet: look for <<<<<<< in the file";
        return {};
    }

    std::vector<std::string> components(const Object& o) const {
        std::vector<std::string> names;
        for (size_t i = o.line + 1; i < o.end; ++i)
            if (const size_t tab = lines_[i].find('\t'); tab != std::string::npos) names.push_back(lines_[i].substr(0, tab));
        return names;
    }
    bool read(uint64_t key, std::string_view component, std::vector<uint8_t>& bytes) const {
        const size_t i = line_of(key, component);
        if (i == 0) return false;
        bytes = from_hex(plain(i).substr(component.size() + 1));
        return true;
    }
    /// The component's line, changed or new. A new one goes where the editor would
    /// write it.
    void write(uint64_t key, const std::string& component, const std::vector<uint8_t>& bytes) {
        const Object* o = find(key);
        if (!o) return;
        const std::string line = component + "\t" + to_hex(bytes) + cr_;
        if (const size_t i = line_of(key, component)) { lines_[i] = line; return; }
        size_t at = o->line + 1;
        while (at < o->end && (lines_[at].find('\t') == std::string::npos || place(lines_[at].substr(0, lines_[at].find('\t'))) < place(component))) ++at;
        lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(at), line);
        index();
    }
    /// Takes the component's line out. An object of a scene that has no other goes
    /// with it: the editor writes only objects that have components.
    bool remove(uint64_t key, std::string_view component) {
        const size_t i = line_of(key, component);
        if (i == 0) return false;
        lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(i));
        index();
        if (const Object* o = find(key); o && o->end == o->line + 1) lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(o->line));
        index();
        return true;
    }
    /// A heading for an object of the scene that has had no components so far, in
    /// front of the first of `later`: those that come after it in the scene.
    void add_object(uint64_t key, bool off, const std::vector<uint64_t>& later) {
        size_t at = lines_.size() - 1;
        for (auto k = later.rbegin(); k != later.rend(); ++k)
            if (const Object* o = find(*k)) at = o->line;
        lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(at), (permanent_ids() ? "OBJECT x" : "ENTITY ") + std::to_string(key) + (off ? " off" : "") + cr_);
        index();
    }

private:
    // The line in front of the first object that starts like this, or npos.
    size_t head(std::string_view start) const {
        for (size_t i = 0; i < (objects_.empty() ? lines_.size() : objects_[0].line); ++i)
            if (lines_[i].starts_with(start)) return i;
        return std::string::npos;
    }
    std::string plain(size_t i) const {
        std::string l = lines_[i];
        if (l.ends_with('\r')) l.pop_back();
        return l;
    }
    size_t line_of(uint64_t key, std::string_view component) const {
        if (const Object* o = find(key))
            for (size_t i = o->line + 1; i < o->end; ++i)
                if (lines_[i].starts_with(component) && lines_[i].size() > component.size() && lines_[i][component.size()] == '\t') return i;
        return 0;
    }
    // In the order of the registry, as the editor writes them; what it does not know last.
    static size_t place(std::string_view component) {
        const auto& all = authorable_components();
        size_t i = 0;
        while (i < all.size() && component != all[i].name) ++i;
        return i;
    }
    void index() {
        objects_.clear();
        for (size_t i = 0; i < lines_.size(); ++i) {
            const std::string l = plain(i);
            const bool object = l.starts_with("OBJECT x");
            if (object || l.starts_with("ENTITY ")) {
                Object o;
                char* end = nullptr;
                o.key = std::strtoull(l.c_str() + (object ? 8 : 7), &end, 10);
                o.off = std::string_view(end) == " off";
                o.line = i;
                o.end = i + 1;
                objects_.push_back(o);
            } else if (!objects_.empty() && !l.empty() && l[0] != '#') {
                objects_.back().end = i + 1;
            }
        }
    }

    std::vector<std::string> lines_;    // without their "\n", with a "\r" they have
    std::vector<Object>      objects_;
    std::string              cr_;
};

/// A component as a new object has it, in bytes.
inline std::vector<uint8_t> default_component_bytes(const AuthorableComponent& ct) {
    World w;
    const Entity e = w.create();
    ct.add(w, e);
    return serialize_authorable(ct, ct.get(w, e));
}

/// One reflected field of a component that is given as bytes, from text. Numbers,
/// true/false, and vectors as "1,2,3". What a newer version has put behind the
/// fields known here stays. False with the reason in `why`.
inline bool set_component_field(const AuthorableComponent& ct, std::vector<uint8_t>& bytes, const std::string& field, const std::string& value, std::string& why) {
    if (!ct.type) { why = "this component has no fields that can be set one by one"; return false; }
    World w;
    const Entity e = w.create();
    ct.add(w, e);
    void* c = ct.get(w, e);
    deserialize_authorable(ct, c, bytes.data(), bytes.size());
    const std::vector<uint8_t> before = serialize_authorable(ct, c);

    const gws::reflect::FieldInfo* f = nullptr;
    for (const auto& known : ct.type->fields) if (field == known.name) f = &known;
    if (!f) {
        why = "it has no field \"" + field + "\". Its fields:";
        for (const auto& known : ct.type->fields) why += std::string(" ") + known.name;
        return false;
    }
    char* const at = static_cast<char*>(c) + f->offset;
    const auto is = [&]<typename T>(T*) { return f->type_id == gws::reflect::type_id_of<T>(); };
    const char* p = value.c_str();
    char* end = nullptr;
    const auto whole = [&]<typename T>(T*) {
        if (!is(static_cast<T*>(nullptr))) return false;
        if constexpr (std::is_signed_v<T>) *reinterpret_cast<T*>(at) = static_cast<T>(std::strtoll(p, &end, 10));
        else                               *reinterpret_cast<T*>(at) = static_cast<T>(std::strtoull(p, &end, 10));
        return true;
    };
    const auto floats = [&](int n) {
        for (int i = 0; i < n; ++i) {
            reinterpret_cast<float*>(at)[i] = std::strtof(p, &end);
            if (end == p || (i + 1 < n && *end != ',')) { end = const_cast<char*>(value.c_str()); return true; }
            p = end + 1;
        }
        return true;
    };
    bool known = true;
    if (is(static_cast<bool*>(nullptr))) {
        const bool yes = value == "true" || value == "1", no = value == "false" || value == "0";
        if (yes || no) { *reinterpret_cast<bool*>(at) = yes; end = const_cast<char*>(p) + value.size(); }
        else end = const_cast<char*>(p);
    }
    else if (is(static_cast<float*>(nullptr)))     floats(1);
    else if (is(static_cast<glm::vec2*>(nullptr))) floats(2);
    else if (is(static_cast<glm::vec3*>(nullptr))) floats(3);
    else if (is(static_cast<glm::vec4*>(nullptr))) floats(4);
    else if (is(static_cast<double*>(nullptr)))    *reinterpret_cast<double*>(at) = std::strtod(p, &end);
    else known = whole(static_cast<int32_t*>(nullptr)) || whole(static_cast<uint32_t*>(nullptr)) || whole(static_cast<int64_t*>(nullptr)) || whole(static_cast<uint64_t*>(nullptr)) ||
                 whole(static_cast<int16_t*>(nullptr)) || whole(static_cast<uint16_t*>(nullptr)) || whole(static_cast<int8_t*>(nullptr)) || whole(static_cast<uint8_t*>(nullptr));
    if (!known) { why = "\"" + field + "\" is of a kind that cannot be set from here"; return false; }
    if (value.empty() || end == value.c_str() || *end != '\0') { why = "\"" + value + "\" does not fit \"" + field + "\""; return false; }

    std::vector<uint8_t> after = serialize_authorable(ct, c);
    if (bytes.size() > before.size()) after.insert(after.end(), bytes.begin() + static_cast<std::ptrdiff_t>(before.size()), bytes.end());
    bytes = std::move(after);
    return true;
}

}  // namespace schizo::ecs
