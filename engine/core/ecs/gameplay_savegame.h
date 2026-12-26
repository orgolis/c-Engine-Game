#pragma once

// ============================================================================
// G9 · Persistence — save / load game state (SaveId-keyed) + world flags.
// ============================================================================
//
// A SaveGame captures every entity carrying a SaveId (a stable, game-assigned
// key) as a Prefab of its authorable gameplay components (attributes, inventory,
// quests, equipment, …) and restores them by matching SaveId on load — so player
// progression and world state persist across sessions. WorldFlags is a key→int
// store for world state (chests opened, bosses killed, quest flags). Reuses the
// F4 Prefab (de)serialization, so any authorable component is saved for free.
//
// A scene's .gameplay file has the same form and is read as well (gws run). What
// names its entries is not a Save Id but the object of the scene.

#include "world.h"
#include "prefab.h"
#include "authorable_components.h"
#include "component_serialize.h"
#include "../assets/permanent_id.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::ecs {

// A stable, game-assigned key so a saved entity can be matched on load.
struct SaveId { uint64_t value = 0; };

// Which object of a scene an entity is, when it comes from the scene's .gameplay
// file: its permanent ID, or up to 0.9.48 its place in the scene.
struct SceneObject { uint64_t value = 0; };

struct SaveGame {
    /// What names the entries: a saved game's the Save Id, a scene file's the object.
    enum class By : uint8_t { SaveId, PermanentId, Place };
    By by = By::SaveId;

    // off: switched off in the scene ("OBJECT x5 off"), so it takes no part in a run.
    struct Entry { uint64_t key; Prefab prefab; bool off = false; };
    std::vector<Entry> entries;

    static SaveGame capture(World& w, By by = By::SaveId) {
        SaveGame sg;
        sg.by = by;
        const auto add = [&](Entity e, const auto& key) { sg.entries.push_back({key.value, Prefab::capture(w, e, "Save")}); };
        if (by == By::SaveId) w.each<SaveId>([&](Entity e, SaveId& s) { add(e, s); });
        else                  w.each<SceneObject>([&](Entity e, SceneObject& s) { add(e, s); });
        return sg;
    }

    // Restore onto the entities with these keys; create + key any missing ones.
    void apply(World& w) const { by == By::SaveId ? apply_by<SaveId>(w) : apply_by<SceneObject>(w); }

    /// A scene's file after a run, from what the run has made of its entries: in
    /// this order, and with what was switched off as it is here.
    SaveGame after(SaveGame run) const {
        SaveGame sg;
        sg.by = by;
        std::unordered_map<uint64_t, Entry*> made;
        for (Entry& en : run.entries) made.emplace(en.key, &en);
        for (const Entry& en : entries) {
            if (en.off) { sg.entries.push_back(en); continue; }
            const auto at = made.find(en.key);
            if (at == made.end()) continue;      // gone in the run
            sg.entries.push_back(std::move(*at->second));
            made.erase(at);
        }
        for (Entry& en : run.entries)
            if (const auto at = made.find(en.key); at != made.end() && at->second == &en) sg.entries.push_back(std::move(en));
        return sg;
    }

    std::string to_text() const {
        std::string s = by == By::SaveId        ? "SAVEGAME " + std::to_string(entries.size()) + "\n"
                        : by == By::PermanentId ? "# The gameplay components of a scene's objects, by their permanent ID\nGAMEPLAY_VERSION=" +
                                                      std::to_string(gws::assets::kSceneFormat) + "\n"
                                                : "# GameWorldshaper gameplay components (entity-index keyed)\n";
        for (const auto& en : entries) {
            s += by == By::PermanentId ? "OBJECT " + gws::assets::permanent_id_text(en.key) : "ENTITY " + std::to_string(en.key);
            s += en.off ? " off\n" : "\n";
            const std::string block = en.prefab.to_text();   // "PREFAB ...\n<comp>\t<hex>\n..."
            s += by == By::SaveId ? block : block.substr(block.find('\n') + 1);
        }
        return s;
    }
    static SaveGame from_text(const std::string& text) {
        SaveGame sg;
        sg.by = By::Place;      // until a line says what it is
        std::istringstream in(text);
        std::string line, block;
        uint64_t key = 0; bool have = false, off = false;
        auto flush = [&] {
            if (have) sg.entries.push_back({key, Prefab::from_text(block), off});
            block.clear(); have = false;
        };
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            // "OBJECT x12": the letter is part of a permanent ID.
            const bool object = line.compare(0, 8, "OBJECT x") == 0;
            if (object || line.compare(0, 7, "ENTITY ") == 0) {
                flush();
                char* end = nullptr;
                key = std::strtoull(line.c_str() + (object ? 8 : 7), &end, 10);
                off = std::string(end) == " off";
                have = true;
                if (object) sg.by = By::PermanentId;
            }
            else if (line.compare(0, 9, "SAVEGAME ") == 0) sg.by = By::SaveId;
            else if (have) { block += line; block += "\n"; }
        }
        flush();
        return sg;
    }

private:
    template <class Key>
    void apply_by(World& w) const {
        std::unordered_map<uint64_t, Entity> existing;
        w.each<Key>([&](Entity e, Key& s) { existing.emplace(s.value, e); });
        for (const auto& en : entries) {
            if (en.off) continue;
            Entity& e = existing.try_emplace(en.key, null_entity).first->second;
            if (e == null_entity) { e = w.create(); w.add<Key>(e, Key{en.key}); }
            en.prefab.apply(w, e);
        }
    }
};

// Keys the engine gives itself (a game's own SaveIds start above them).
inline constexpr uint64_t kSaveKeyWorldFlags = 1;
inline constexpr uint64_t kSaveKeyPlayer     = 2;

// A save made in Play: which scene, where the player stands and looks, what is different
// from the scene's file, and the game state (the world flags, the player, and what else has
// a Save Id and is no object of the scene).
//
//   GWSPLAY 2
//   SCENE scenes/level1.scene
//   TIME / PLAYER / CAMERA
//   OBJECT x4556123987            one that differs, by its permanent ID; below it, what does:
//    gone                         destroyed
//    place <position> <rotation> <scale>      in its parent
//    parent x12                   or "none"
//    on | off
//    gameplay                     its gameplay components are exactly these:
//    +Attributes<tab><bytes>
//    script <bytes>               what its script keeps
//   PLACED x4556123990 assets/prefabs/wolf.prefab      by this Spawner, or x0
//   PART                          its objects in the prefab's order, with the lines from above
//   LOOT <position> <tab><bytes>  a Pickup on the ground
//   SAVEGAME ...
//
// Files up to 0.9.54 (GWSPLAY 1) have no scene and no objects.
struct PlaySave {
    /// What is different about one object. What is not said is as in the scene.
    struct Object {
        uint64_t                 id = 0;
        bool                     gone = false;
        bool                     placed = false;            // position, rotation, scale
        glm::vec3                position{0.0f}, scale{1.0f};
        glm::quat                rotation{1.0f, 0.0f, 0.0f, 0.0f};
        bool                     hung = false;              // parent (0: none)
        uint64_t                 parent = 0;
        int                      on = -1;                   // 0 off, 1 on
        bool                     gameplay = false;          // `components` are all it has
        std::vector<std::string> components;                // "<name>\t<bytes>"
        std::string              script;
        bool says_something() const { return gone || placed || hung || on >= 0 || gameplay || !script.empty(); }
    };
    struct Placed { std::string prefab; uint64_t spawner = 0; std::vector<Object> parts; };
    struct Loot { glm::vec3 position{0.0f}; std::string pickup; };

    bool      has_player = false;
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};   // the player's
    glm::quat camera{1.0f, 0.0f, 0.0f, 0.0f};     // the camera's, relative to the player (the look up/down)
    double    play_time = 0.0;
    SaveGame  game;
    bool      has_world = false;                  // the scene and the three below are known
    std::string         scene;                    // empty: one that has no file yet
    std::vector<Object> objects;
    std::vector<Placed> placed;
    std::vector<Loot>   loot;

    std::string to_text() const {
        std::string s = has_world ? "GWSPLAY 2\nSCENE " + scene + "\n" : "GWSPLAY 1\n";
        const auto numbers = [&s](std::initializer_list<float> values) {
            char buf[32];
            for (const float v : values) { std::snprintf(buf, sizeof buf, " %.9g", static_cast<double>(v)); s += buf; }
            s += '\n';
        };
        const auto id = [](uint64_t v) { return gws::assets::permanent_id_text(v); };
        const auto bytes = [](const std::string& t) { return to_hex(std::vector<uint8_t>(t.begin(), t.end())); };
        const auto object = [&](const Object& o) {
            if (o.gone) { s += " gone\n"; return; }
            if (o.placed) {
                s += " place";
                numbers({o.position.x, o.position.y, o.position.z, o.rotation.x, o.rotation.y, o.rotation.z, o.rotation.w, o.scale.x, o.scale.y, o.scale.z});
            }
            if (o.hung) s += " parent " + (o.parent ? id(o.parent) : std::string("none")) + "\n";
            if (o.on >= 0) s += o.on ? " on\n" : " off\n";
            if (o.gameplay) {
                s += " gameplay\n";
                for (const auto& c : o.components) s += " +" + c + "\n";
            }
            if (!o.script.empty()) s += " script " + bytes(o.script) + "\n";
        };
        char time[48];
        std::snprintf(time, sizeof time, "TIME %.9g\n", play_time);
        s += time;
        if (has_player) {
            s += "PLAYER";
            numbers({position.x, position.y, position.z, rotation.x, rotation.y, rotation.z, rotation.w});
            s += "CAMERA";
            numbers({camera.x, camera.y, camera.z, camera.w});
        }
        for (const auto& o : objects) { s += "OBJECT " + id(o.id) + "\n"; object(o); }
        for (const auto& p : placed) {
            s += "PLACED " + id(p.spawner) + " " + p.prefab + "\n";
            for (const auto& o : p.parts) { s += "PART\n"; object(o); }
        }
        for (const auto& l : loot) {
            s += "LOOT";
            numbers({l.position.x, l.position.y, l.position.z});
            s.back() = '\t';
            s += l.pickup + "\n";
        }
        return s + game.to_text();
    }
    static bool from_text(const std::string& text, PlaySave& out) {
        out = PlaySave{};
        std::istringstream in(text);
        std::string line;
        const auto next = [&] {
            if (!std::getline(in, line)) return false;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        };
        if (!next() || (line != "GWSPLAY 1" && line != "GWSPLAY 2")) return false;
        out.has_world = line.back() == '2';
        const auto id = [](const std::string& t) -> uint64_t { return t.size() > 1 && t[0] == 'x' ? std::strtoull(t.c_str() + 1, nullptr, 10) : 0; };
        std::string rest;
        Object* object = nullptr;               // the one the lines with a blank belong to
        while (next()) {
            if (line.compare(0, 9, "SAVEGAME ") == 0) {
                rest = line + "\n";
                while (next()) rest += line + "\n";
                break;
            }
            if (line.compare(0, 2, " +") == 0) {
                if (object) object->components.push_back(line.substr(2));
                continue;
            }
            std::istringstream ls(line);
            std::string key, word;
            ls >> key;
            if (!line.empty() && line[0] == ' ') {
                if (!object) continue;
                Object& o = *object;
                if (key == "gone") o.gone = true;
                else if (key == "on" || key == "off") o.on = key == "on";
                else if (key == "gameplay") o.gameplay = true;
                else if (key == "parent") { ls >> word; o.hung = true; o.parent = id(word); }
                else if (key == "script") { ls >> word; const auto b = from_hex(word); o.script.assign(b.begin(), b.end()); }
                else if (key == "place") {
                    ls >> o.position.x >> o.position.y >> o.position.z >> o.rotation.x >> o.rotation.y >> o.rotation.z >> o.rotation.w >>
                        o.scale.x >> o.scale.y >> o.scale.z;
                    o.placed = static_cast<bool>(ls);
                }
                continue;
            }
            object = nullptr;
            if (key == "SCENE") out.scene = line.size() > 6 ? line.substr(6) : std::string();
            else if (key == "TIME") ls >> out.play_time;
            else if (key == "PLAYER") {
                ls >> out.position.x >> out.position.y >> out.position.z >> out.rotation.x >> out.rotation.y >> out.rotation.z >> out.rotation.w;
                out.has_player = static_cast<bool>(ls);
            } else if (key == "CAMERA") {
                ls >> out.camera.x >> out.camera.y >> out.camera.z >> out.camera.w;
            } else if (key == "OBJECT") {
                ls >> word;
                out.objects.emplace_back().id = id(word);
                object = &out.objects.back();
            } else if (key == "PLACED") {
                ls >> word;
                auto& p = out.placed.emplace_back();
                p.spawner = id(word);
                const size_t at = 8 + word.size();
                p.prefab = line.size() > at ? line.substr(at) : std::string();
            } else if (key == "PART" && !out.placed.empty()) {
                object = &out.placed.back().parts.emplace_back();
            } else if (key == "LOOT") {
                Loot l;
                ls >> l.position.x >> l.position.y >> l.position.z;
                if (const size_t tab = line.find('\t'); ls && tab != std::string::npos) { l.pickup = line.substr(tab + 1); out.loot.push_back(std::move(l)); }
            }
        }
        out.game = SaveGame::from_text(rest);
        return true;
    }
};

// ---------------- world flags (chests opened, bosses killed, quest flags) ----------------
struct WorldFlags { std::vector<std::pair<std::string, int>> flags; };
inline int world_flag(const WorldFlags& wf, const std::string& key) {
    for (const auto& f : wf.flags) if (f.first == key) return f.second;
    return 0;
}
inline void set_world_flag(WorldFlags& wf, const std::string& key, int value) {
    for (auto& f : wf.flags) if (f.first == key) { f.second = value; return; }
    wf.flags.push_back({key, value});
}

// ---------------- custom serialization ----------------
inline void serialize_saveid(const void* o, std::vector<uint8_t>& out) {
    detail::put_bytes(out, &static_cast<const SaveId*>(o)->value, 8);
}
inline void deserialize_saveid(void* o, const uint8_t* d, size_t n) {
    const uint8_t* p = d; detail::get_bytes(p, d + n, &static_cast<SaveId*>(o)->value, 8);
}
inline void serialize_world_flags(const void* obj, std::vector<uint8_t>& out) {
    const auto& wf = *static_cast<const WorldFlags*>(obj);
    uint32_t n = static_cast<uint32_t>(wf.flags.size()); detail::put_bytes(out, &n, 4);
    for (const auto& f : wf.flags) { detail::put_str(out, f.first); detail::put_i32(out, f.second); }
}
inline void deserialize_world_flags(void* obj, const uint8_t* data, size_t n) {
    auto& wf = *static_cast<WorldFlags*>(obj); wf.flags.clear();
    const uint8_t* p = data; const uint8_t* e = data + n;
    uint32_t nf = 0; if (!detail::get_bytes(p, e, &nf, 4)) return;
    for (uint32_t i = 0; i < nf; ++i) {
        std::string k; int32_t v = 0;
        if (!detail::get_str(p, e, k) || !detail::get_i32(p, e, v)) return;
        wf.flags.push_back({k, v});
    }
}
inline void register_persistence_components() {
    register_authorable(make_authorable_custom<SaveId>("Save Id", &serialize_saveid, &deserialize_saveid));
    register_authorable(make_authorable_custom<WorldFlags>("World Flags", &serialize_world_flags, &deserialize_world_flags));
}

}  // namespace schizo::ecs
