#pragma once

// ============================================================================
// The files that define a game's things: one type of file for each kind.
// ============================================================================
//
//   assets/gameplay/weapons/rifle.weapon
//     weapon rifle
//       name Assault Rifle
//       ...
//     end
//
// A file of its own holds one thing; a .skilltree holds one whole tree, all its
// skills in their order. The id is the one in the text, so a file can have any
// name. Older `.items` files hold any number of blocks of any kind and still load.
//
// definition_types() is the one list of the kinds. Whoever asks "is this such a
// file", "which ones are there", "what does a new one look like" asks it: the
// loader, the asset browser, the Items window, the online game's check that both
// sides have the same things. A new kind is one more row. What such a thing has for
// fields its description says (definition_text.h): `fields`.
//
// What counts when a thing is there twice: a file of its own before a block in an
// .items file, else the last one in the order of definition_files(). A tree's own
// file counts for the whole tree.

#include "gameplay_enemy.h"
#include "gameplay_item_file.h"
#include "gameplay_loot.h"
#include "gameplay_mode.h"
#include "gameplay_building.h"
#include "gameplay_behavior.h"
#include "gameplay_dialogue.h"
#include "gameplay_factions.h"
#include "gameplay_quests.h"
#include "gameplay_social.h"
#include "gameplay_vehicles.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::ecs {

/// Things of one kind, as read from text.
class DefinitionList {
public:
    virtual ~DefinitionList() = default;
    /// Adds every block of this kind in the text, in order (also one that is here already).
    virtual void read(const std::string& text) = 0;
    virtual std::size_t size() const = 0;
    virtual const std::string& id(std::size_t i) const = 0;     // the thing's (a skill's: its tree's)
    virtual const std::string& part(std::size_t i) const = 0;   // which part of the thing (a skill's id), else ""
    /// Every field the same?
    virtual bool same(std::size_t i, const DefinitionList& other, std::size_t j) const = 0;
    virtual void add(const DefinitionList& from, std::size_t i) = 0;
    /// Into the game's catalog. What was there under these ids goes to `replaced`.
    virtual void put_in_game(DefinitionList& replaced) const = 0;
    /// Out of it again, and what they replaced back in. One that somebody else
    /// has registered anew since then stays.
    virtual void take_from_game(const DefinitionList& replaced) const = 0;
    virtual bool in_game(const std::string& id) const = 0;
};

namespace detail {
/// `Read` reads the blocks of one kind from a text, `Catalog` is where the game looks them up.
template <auto Read, auto Catalog>
class DefinitionListOf final : public DefinitionList {
    using Defs = std::remove_reference_t<decltype(Catalog())>;
    using Def  = typename Defs::value_type;

public:
    void read(const std::string& text) override {
        for (auto& d : Read(text)) defs_.push_back(std::move(d));
    }
    std::size_t size() const override { return defs_.size(); }
    const std::string& id(std::size_t i) const override { return id_of(defs_[i]); }
    const std::string& part(std::size_t i) const override { return part_of(defs_[i]); }
    bool same(std::size_t i, const DefinitionList& other, std::size_t j) const override { return defs_[i] == of(other).defs_[j]; }
    void add(const DefinitionList& from, std::size_t i) override { defs_.push_back(of(from).defs_[i]); }
    void put_in_game(DefinitionList& replaced) const override {
        for (const Def& d : defs_) {
            const auto at = find(Catalog(), d);
            if (at == Catalog().end()) { Catalog().push_back(d); continue; }
            Defs& was = static_cast<DefinitionListOf&>(replaced).defs_;
            if (find(was, d) == was.end()) was.push_back(*at);
            *at = d;
        }
    }
    void take_from_game(const DefinitionList& replaced) const override {
        const Defs& was = of(replaced).defs_;
        for (const Def& d : defs_) {
            const auto at = find(Catalog(), d);
            if (at == Catalog().end() || !(*at == d)) continue;
            const auto before = find(was, d);
            if (before != was.end()) *at = *before;
            else                     Catalog().erase(at);
        }
    }
    bool in_game(const std::string& id) const override {
        return std::any_of(Catalog().begin(), Catalog().end(), [&](const Def& d) { return id_of(d) == id; });
    }

private:
    static const DefinitionListOf& of(const DefinitionList& l) { return static_cast<const DefinitionListOf&>(l); }
    static const std::string& id_of(const Def& d) {
        if constexpr (requires { d.id; }) return d.id;
        else                              return d.first;       // a skill: its tree
    }
    static const std::string& part_of(const Def& d) {
        static const std::string whole;
        if constexpr (requires { d.id; }) return whole;
        else                              return d.second.id;
    }
    template <class In> static auto find(In& in, const Def& d) {
        return std::find_if(in.begin(), in.end(), [&](const Def& x) { return id_of(x) == id_of(d) && part_of(x) == part_of(d); });
    }
    Defs defs_;
};
template <auto Read, auto Catalog>
std::unique_ptr<DefinitionList> definition_list() { return std::make_unique<DefinitionListOf<Read, Catalog>>(); }
/// Everything of a kind that the game has.
template <auto Catalog>
void each_in_game(const std::function<void(const void*)>& fn) { for (const auto& d : Catalog()) fn(&d); }
}  // namespace detail

struct DefinitionType {
    const char* word;       // what its blocks begin with: `weapon rifle`
    const char* ending;     // of a file that holds one of them
    const char* label;
    const char* plural;
    const char* folder;     // under assets/gameplay: where a new one goes
    const char* icon;       // the two letters on its picture in the asset browser
    float       color[3];
    const char* starter;    // the text of a new one; {id} is its id
    std::unique_ptr<DefinitionList> (*list)();
    const def::Fields& (*fields)();
    void (*each)(const std::function<void(const void*)>& fn);     // in the game now
    const char* whole = nullptr;          // a thing of several blocks: the line that says which one a block belongs to ...
    const char* whole_unnamed = nullptr;  // ... and which it is without such a line
};

inline const std::vector<DefinitionType>& definition_types() {
    using detail::definition_list;
    using detail::each_in_game;
    static const std::vector<DefinitionType> types = {
        {"item", ".item", "Item", "Items", "items", "It", {0.95f, 0.80f, 0.40f},
         "item {id}\n  name New Item\n  kind consumable          # misc|weapon|armor|consumable|material|currency\n"
         "  max_stack 10\n  weight 0.1\n  on_use Health 25\nend\n",
         &definition_list<&parse_items_text, &item_registry>, &item_fields, &each_in_game<&item_registry>},
        {"weapon", ".weapon", "Weapon", "Weapons", "weapons", "We", {0.95f, 0.50f, 0.40f},
         "weapon {id}\n  name New Weapon\n  fire auto                # semi | auto | burst\n  damage 20 kinetic\n  rpm 600\n"
         "  magazine 30\n  reload 1.8\n  spread 0.6\n  bloom 0.35 5\n  recoil 0.8 0.4\n  aim 0.75 0.3\n  tracer 3\n"
         "  impact 0.12\n  flash\nend\n",
         &definition_list<&parse_weapons_text, &weapon_registry>, &weapon_fields, &each_in_game<&weapon_registry>},
        {"ability", ".ability", "Ability", "Abilities", "abilities", "Ab", {0.60f, 0.65f, 1.00f},
         "ability {id}\n  name New Ability\n  cooldown 3\n  target aimed\n  range 30\n  damage 35 fire\nend\n",
         &definition_list<&parse_abilities_text, &ability_def_registry>, &ability_fields, &each_in_game<&ability_def_registry>},
        {"status", ".status", "Status", "Statuses", "statuses", "St", {0.55f, 0.90f, 0.60f},
         "status {id}\n  name New Status\n  duration 5\n  stacks 1\n  mod Speed -1\nend\n",
         &definition_list<&parse_statuses_text, &status_def_registry>, &status_fields, &each_in_game<&status_def_registry>},
        {"perk", ".perk", "Perk", "Perks", "perks", "Pe", {0.90f, 0.60f, 0.95f},
         "perk {id}\n  name New Perk\n  mod Damage 10\nend\n",
         &definition_list<&parse_perks_text, &perk_def_registry>, &perk_fields, &each_in_game<&perk_def_registry>},
        {"skill", ".skilltree", "Skill tree", "Skill trees", "skilltrees", "Tr", {0.45f, 0.85f, 0.80f},
         "skill {id}_first\n  name First Skill\n  tree {id}\n  cost 1\n  grant Health 25\nend\n\n"
         "skill {id}_second\n  name Second Skill\n  tree {id}\n  cost 1\n  requires {id}_first\nend\n",
         &definition_list<&parse_skills_text, &skill_def_registry>, &skill_fields, &each_in_game<&skill_def_registry>, "tree", "default"},
        {"moveset", ".moveset", "Moveset", "Movesets", "movesets", "Mo", {0.85f, 0.70f, 0.55f},
         "moveset {id}\n  name New Moveset\n  attack light1\n    input light\n    clip Sword_Light_1\n    hit 0.25 0.40\n"
         "    cancel 0.55\n    finish 0.90\n    stamina 12\nend\n",
         &definition_list<&parse_movesets_text, &moveset_registry>, &moveset_fields, &each_in_game<&moveset_registry>},
        {"effect", ".effect", "Effect", "Effects", "effects", "Ef", {1.00f, 0.65f, 0.75f},
         "effect {id}\n  layer sparks count 12 life 0.2 0.5 speed 2 6 spread 180 size 0.05 0.02 color 5 3 1.2 1 to 2 0.5 0.1 0 gravity 9.8\nend\n",
         &definition_list<&schizo::vfx::parse_effects_text, &schizo::vfx::effect_registry>, &schizo::vfx::effect_fields, &each_in_game<&schizo::vfx::effect_registry>},
        {"enemy", ".enemy", "Enemy", "Enemies", "enemies", "En", {0.90f, 0.35f, 0.35f},
         "enemy {id}\n  name New Enemy\n  health 100\n  speed 3.5\n  sight 20 100\n  tag team.enemy\nend\n",
         &definition_list<&parse_enemies_text, &enemy_def_registry>, &enemy_fields, &each_in_game<&enemy_def_registry>},
        {"loot", ".loot", "Loot table", "Loot tables", "loot", "Lo", {0.80f, 0.75f, 0.35f},
         "loot {id}\n  name New Loot\n  rolls 1\nend\n",
         &definition_list<&parse_loot_text, &loot_def_registry>, &loot_fields, &each_in_game<&loot_def_registry>},
        {"gamemode", ".gamemode", "Game mode", "Game modes", "gamemodes", "Gm", {0.50f, 0.80f, 0.95f},
         "gamemode {id}\n  name New Mode\n  players 4\n  respawn 6\n  wipe 8\nend\n",
         &definition_list<&parse_game_modes_text, &game_mode_registry>, &game_mode_fields, &each_in_game<&game_mode_registry>},
        {"quest", ".quest", "Quest", "Quests", "quests", "Qu", {0.98f, 0.85f, 0.55f},
         "quest {id}\n  name New Quest\n  about What there is to do, and why.\n  goal Defeat three enemies\n    on died\n    of team.enemy\n    count 3\n  money 50\nend\n",
         &definition_list<&parse_quests_text, &quest_registry>, &quest_fields, &each_in_game<&quest_registry>},
        {"recipe", ".recipe", "Recipe", "Recipes", "recipes", "Re", {0.75f, 0.60f, 0.45f},
         "recipe {id}\n  name New Recipe\nend\n",
         &definition_list<&parse_recipes_text, &recipe_registry>, &recipe_fields, &each_in_game<&recipe_registry>},
        {"shop", ".shop", "Shop", "Shops", "shops", "Sh", {0.60f, 0.85f, 0.45f},
         "shop {id}\n  name New Shop\n  buys 0.5\nend\n",
         &definition_list<&parse_shops_text, &shop_registry>, &shop_fields, &each_in_game<&shop_registry>},
        {"building", ".building", "Building", "Buildings", "buildings", "Bu", {0.70f, 0.70f, 0.80f},
         "building {id}\n  name New Building\n  grid 1\nend\n",
         &definition_list<&parse_buildings_text, &buildable_registry>, &building_fields, &each_in_game<&buildable_registry>},
        {"vehicle", ".vehicle", "Vehicle", "Vehicles", "vehicles", "Ve", {0.95f, 0.60f, 0.35f},
         "vehicle {id}\n  name New Vehicle\nend\n",
         &definition_list<&parse_vehicles_text, &vehicle_registry>, &vehicle_fields, &each_in_game<&vehicle_registry>},
        {"race_track", ".track", "Race Track", "Race Tracks", "tracks", "Tr", {0.95f, 0.85f, 0.35f},
         "race_track {id}\n  name New Track\n  laps 3\nend\n",
         &definition_list<&parse_tracks_text, &track_registry>, &track_fields, &each_in_game<&track_registry>},
        {"faction", ".faction", "Faction", "Factions", "factions", "Fa", {0.80f, 0.55f, 0.90f},
         "faction {id}\n  name New Faction\nend\n",
         &definition_list<&parse_factions_text, &faction_registry>, &faction_fields, &each_in_game<&faction_registry>},
        {"dialogue", ".dialogue", "Dialogue", "Dialogues", "dialogues", "Di", {0.55f, 0.80f, 0.95f},
         "dialogue {id}\n  name New Dialogue\n  line hello\n    says Hello.\nend\n",
         &definition_list<&parse_dialogues_text, &dialogue_registry>, &dialogue_fields, &each_in_game<&dialogue_registry>},
        {"behavior", ".behavior", "Behavior", "Behaviors", "behaviors", "Bh", {0.95f, 0.60f, 0.45f},
         "behavior {id}\n  name New Behavior\n"
         "  step fight\n    if senses, from_home below leash\n    does chase\n"
         "  step too_far\n    begins_if alarmed, from_home above leash\n    does forget 4, go_home, calm\n"
         "  step hunt\n    if alarmed\n    does chase, search 4 6, go_home, calm\n"
         "  step idle\n    does patrol\nend\n",
         &definition_list<&parse_behaviors_text, &behavior_registry>, &behavior_fields, &each_in_game<&behavior_registry>},
        {"board", ".board", "Leaderboard", "Leaderboards", "boards", "Lb", {0.95f, 0.80f, 0.35f},
         "board {id}\n  name New Leaderboard\n  best highest\nend\n",
         &definition_list<&parse_boards_text, &board_registry>, &board_fields, &each_in_game<&board_registry>},
    };
    return types;
}

/// The older files with any number of blocks in them.
inline constexpr const char* kItemsExtension = ".items";
/// Where a project's definitions are.
inline constexpr const char* kGameplayFolder = "assets/gameplay";

inline bool begins_definition(const std::string& word, bool in_block) {
    if (in_block && def::detail::is_line_elsewhere(word)) return false;
    const auto& types = definition_types();
    return std::any_of(types.begin(), types.end(), [&](const DefinitionType& t) { return word == t.word; });
}

// ---- files -----------------------------------------------------------------------------

inline std::string lower_ending(const std::filesystem::path& p) {
    const auto u = p.extension().u8string();
    std::string e(u.begin(), u.end());
    for (char& c : e) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return e;
}
inline bool is_items_file(const std::filesystem::path& p) { return lower_ending(p) == kItemsExtension; }
/// What a file of its own defines, by its ending. Null: it is no such file.
inline const DefinitionType* definition_type_of(const std::filesystem::path& p) {
    const std::string e = lower_ending(p);
    for (const DefinitionType& t : definition_types()) if (e == t.ending) return &t;
    return nullptr;
}
inline bool is_definition_file(const std::filesystem::path& p) { return is_items_file(p) || definition_type_of(p); }

/// A path to show, and to sort by: the same on every machine.
inline std::string shown_path(const std::filesystem::path& p) {
    const auto u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}

/// All definition files under a folder, in the order they count: the .items files
/// first, then those with a thing of their own, each by path.
inline std::vector<std::filesystem::path> definition_files(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    std::vector<std::pair<std::string, fs::path>> found;
    std::error_code ec, one;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
        if (is_definition_file(it->path()) && it->is_regular_file(one))
            found.emplace_back((is_items_file(it->path()) ? "0" : "1") + shown_path(it->path().lexically_relative(dir)), it->path());
    std::sort(found.begin(), found.end());
    std::vector<fs::path> out;
    for (auto& f : found) out.push_back(std::move(f.second));
    return out;
}

inline bool read_definition_file(const std::filesystem::path& p, std::string& text) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    text = ss.str();
    return true;
}

// ---- what a folder defines --------------------------------------------------------------

struct Definitions {
    struct From { std::size_t file = 0, nth = 0; };   // files[file], its nth block of this kind
    struct Kind {
        std::unique_ptr<DefinitionList> list;         // what counts
        std::vector<From> from;                       // where each of them is written
    };
    struct Unused { std::size_t kind; std::string id, part; From from; std::size_t by; };   // files[by] has it too, and counts

    std::vector<std::filesystem::path> files;
    std::vector<Kind>        kinds;                   // as in definition_types()
    std::vector<Unused>      unused;
    std::vector<std::string> warnings;                // for the log

    std::size_t count() const {
        std::size_t n = 0;
        for (const Kind& k : kinds) n += k.list->size();
        return n;
    }
};

/// `weapon 'rifle'`, `skill 'fire' of tree 'mage'`.
inline std::string definition_name(const DefinitionType& t, const std::string& id, const std::string& part) {
    return std::string(t.word) + " '" + (part.empty() ? id : part) + "'" + (part.empty() ? "" : std::string(" of ") + t.whole + " '" + id + "'");
}

/// Reads all definition files of a folder, and changes nothing in the game. `leave_out`:
/// as if these files were not there.
inline Definitions read_definitions(const std::filesystem::path& dir, const std::vector<std::filesystem::path>& leave_out = {}) {
    const auto& types = definition_types();
    Definitions out;
    for (auto& p : definition_files(dir))
        if (std::find(leave_out.begin(), leave_out.end(), p) == leave_out.end()) out.files.push_back(std::move(p));

    struct Found { const DefinitionList* in; Definitions::From from; bool counts; };
    std::vector<std::vector<Found>> found(types.size());                                        // of each kind, in order
    std::vector<std::unordered_map<std::string, std::vector<std::size_t>>> things(types.size());   // id: where in `found`
    std::vector<std::unique_ptr<DefinitionList>> texts;
    std::set<std::string> said;
    auto name = [&](std::size_t file) { return shown_path(out.files[file].lexically_relative(dir)); };
    auto warn = [&](std::string w) { if (said.insert(w).second) out.warnings.push_back(std::move(w)); };

    for (std::size_t file = 0; file < out.files.size(); ++file) {
        std::string text;
        if (!read_definition_file(out.files[file], text)) { warn(name(file) + " cannot be read"); continue; }
        const DefinitionType* own = definition_type_of(out.files[file]);
        std::set<std::string> held;
        for (std::size_t k = 0; k < types.size(); ++k) {
            if (text.find(types[k].word) == std::string::npos) continue;   // most files hold one kind
            const DefinitionList& in = *texts.emplace_back(types[k].list());
            texts.back()->read(text);
            for (std::size_t i = 0; i < in.size(); ++i) {
                const std::string& id = in.id(i);
                const std::string  what = definition_name(types[k], id, in.part(i));
                std::vector<std::size_t>& here = things[k][id];
                Found* place = nullptr;
                for (const std::size_t at : here) {
                    Found& f = found[k][at];
                    if (!f.counts) continue;
                    const bool same_part = f.in->part(f.from.nth) == in.part(i);
                    // (A file of its own is about the whole thing: what other files say of it does not count.)
                    if (!same_part && (!own || f.from.file == file)) continue;
                    out.unused.push_back({k, id, f.in->part(f.from.nth), f.from, file});
                    if (f.from.file == file) warn(what + " is in " + name(file) + " twice: the last one counts");
                    else if (!own || definition_type_of(out.files[f.from.file]))
                        warn((own ? std::string(types[k].label) + " '" + id + "'" : what) + " is in " + name(f.from.file) + " and in " +
                             name(file) + ": the one in " + name(file) + " counts");
                    if (same_part && !own) place = &f;
                    else                   f.counts = false;
                }
                if (place) *place = {&in, {file, i}, true};     // where the first one was, as ever
                else {
                    here.push_back(found[k].size());
                    found[k].push_back({&in, {file, i}, true});
                }
                held.insert(std::string(types[k].word) + " " + id);
                if (own && &types[k] != own) warn(name(file) + " also holds " + what + ": it should have a file of its own");
            }
        }
        if (own && held.empty()) warn(name(file) + " holds nothing that reads as `" + own->word + " <id>` ... `end`");
        else if (own && held.size() > 1) warn(name(file) + " holds more than one thing: each should have a file of its own");
    }
    for (std::size_t k = 0; k < types.size(); ++k) {
        Definitions::Kind kind{types[k].list(), {}};
        for (const Found& f : found[k]) {
            if (!f.counts) continue;
            kind.list->add(*f.in, f.from.nth);
            kind.from.push_back(f.from);
        }
        out.kinds.push_back(std::move(kind));
    }
    return out;
}

/// The first thing that `a` and `b` do not define the same, field by field, or "".
/// The order counts only within a thing (the skills of a tree).
inline std::string definitions_differ(const Definitions& a, const Definitions& b) {
    const auto& types = definition_types();
    for (std::size_t k = 0; k < types.size(); ++k) {
        const DefinitionList &x = *a.kinds[k].list, &y = *b.kinds[k].list;
        auto by_thing = [](const DefinitionList& l) {
            std::map<std::string, std::vector<std::size_t>> m;
            for (std::size_t i = 0; i < l.size(); ++i) m[l.id(i)].push_back(i);
            return m;
        };
        const auto in_a = by_thing(x), in_b = by_thing(y);
        for (const auto& [id, parts] : in_a) {
            const auto other = in_b.find(id);
            for (std::size_t i = 0; i < parts.size(); ++i)
                if (other == in_b.end() || i >= other->second.size() || !x.same(parts[i], y, other->second[i]))
                    return definition_name(types[k], id, x.part(parts[i]));
            if (other->second.size() > parts.size()) return definition_name(types[k], id, y.part(other->second[parts.size()]));
        }
        for (const auto& [id, parts] : in_b)
            if (!in_a.count(id)) return definition_name(types[k], id, y.part(parts[0]));
    }
    return {};
}

// ---- into the game ----------------------------------------------------------------------

/// Registers everything a text defines. Returns how many.
inline int register_items_text(const std::string& text) {
    int n = 0;
    for (const DefinitionType& t : definition_types()) {
        const auto list = t.list(), replaced = t.list();
        list->read(text);
        list->put_in_game(*replaced);
        n += static_cast<int>(list->size());
    }
    ++definitions_version();
    return n;
}

/// Registers what the definition files of a folder define, and reads its rules. Called
/// again, it first takes back what it registered the last time: a thing whose file or
/// block is gone is gone from the game too, and one that code had registered under that
/// id is back. Returns how many there are; `warnings` gets what the log should say.
inline int load_items_dir(const std::string& dir, std::vector<std::string>* warnings = nullptr) {
    namespace fs = std::filesystem;
    struct Loaded { std::vector<std::unique_ptr<DefinitionList>> put, replaced; };
    static std::map<std::string, Loaded> all;
    std::ifstream stat_file(fs::path(dir) / "stat_rules.cfg");
    load_stat_rules(stat_file);
    std::ifstream gear_file(fs::path(dir) / "gear_rules.cfg");
    load_gear_rules(gear_file);

    Loaded& last = all[dir];
    for (std::size_t k = 0; k < last.put.size(); ++k) last.put[k]->take_from_game(*last.replaced[k]);
    last = {};
    Definitions now = read_definitions(dir);
    for (std::size_t k = 0; k < now.kinds.size(); ++k) {
        last.replaced.push_back(definition_types()[k].list());
        now.kinds[k].list->put_in_game(*last.replaced.back());
        last.put.push_back(std::move(now.kinds[k].list));
    }
    ++definitions_version();
    int n = 0;
    for (const auto& list : last.put) n += static_cast<int>(list->size());
    // (A dialogue names quests, items and its own lines in words: said here, not when the player gets there.)
    for (const auto& d : dialogue_registry())
        for (const auto& wrong : dialogue_problems(d)) now.warnings.push_back("dialogue '" + d.id + "', " + wrong);
    for (const auto& d : behavior_registry())
        for (const auto& wrong : behavior_problems(d)) now.warnings.push_back("behavior '" + d.id + "', " + wrong);
    if (warnings) *warnings = std::move(now.warnings);
    return n;
}

}  // namespace schizo::ecs

#include "gameplay_definition_doc.h"   // a file as a document: its blocks, and what they say
