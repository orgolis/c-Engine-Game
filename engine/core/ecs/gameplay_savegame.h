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

// A save made in Play: where the player stands and looks, and the game state
// (every entity with a SaveId -- the player and the world flags among them).
struct PlaySave {
    bool      has_player = false;
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};   // the player's
    glm::quat camera{1.0f, 0.0f, 0.0f, 0.0f};     // the camera's, relative to the player (the look up/down)
    double    play_time = 0.0;
    SaveGame  game;

    std::string to_text() const {
        char buf[256];
        std::string s = "GWSPLAY 1\n";
        std::snprintf(buf, sizeof buf, "TIME %.9g\n", play_time);
        s += buf;
        if (has_player) {
            std::snprintf(buf, sizeof buf, "PLAYER %.9g %.9g %.9g %.9g %.9g %.9g %.9g\n", position.x, position.y, position.z,
                          rotation.x, rotation.y, rotation.z, rotation.w);
            s += buf;
            std::snprintf(buf, sizeof buf, "CAMERA %.9g %.9g %.9g %.9g\n", camera.x, camera.y, camera.z, camera.w);
            s += buf;
        }
        return s + game.to_text();
    }
    static bool from_text(const std::string& text, PlaySave& out) {
        out = PlaySave{};
        std::istringstream in(text);
        std::string line;
        if (!std::getline(in, line) || line.compare(0, 9, "GWSPLAY 1") != 0) return false;
        std::string rest;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.compare(0, 9, "SAVEGAME ") == 0) {
                rest = line + "\n";
                std::string more;
                while (std::getline(in, more)) rest += more + "\n";
                break;
            }
            std::istringstream ls(line);
            std::string key;
            ls >> key;
            if (key == "TIME") ls >> out.play_time;
            else if (key == "PLAYER") {
                ls >> out.position.x >> out.position.y >> out.position.z >> out.rotation.x >> out.rotation.y >> out.rotation.z >> out.rotation.w;
                out.has_player = static_cast<bool>(ls);
            } else if (key == "CAMERA") {
                ls >> out.camera.x >> out.camera.y >> out.camera.z >> out.camera.w;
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
