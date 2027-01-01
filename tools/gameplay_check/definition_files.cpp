// gameplay_check: a file for each thing a game defines (ecs/gameplay_definitions.h),
// and the split of an old .items file into them (ecs/gameplay_definition_files.h).

#include "ecs/gameplay_definition_files.h"
#include "ecs/gameplay_enemy_body.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ecs = schizo::ecs;
namespace fs = std::filesystem;

namespace {

// Every key of an item, a weapon and an ability with a value that is not what it is
// without the line; two trees and a skill without one; an id in two spellings; one that
// is no file name.
const char* kItems = R"(# What the test game has.

# The potion.
# It heals.
item df_potion
  name Potion   of   Health
  kind consumable
  rarity 2
  max_stack unlimited
  weight 0.1
  value 12.5
  slot belt
  set df_set
  tag item.one
  mod Armor 3
  on_use Health 25
  about Heals. # and more
  icon assets/icons/potion red.png
  casts df_bolt
  affix Armor 1 2 of Iron
end
weapon df_gun
  name Gun
  icon assets/icons/gun.png
  fire burst
  burst 4
  damage 7 fire
  rpm 333
  draw 0.7
  pellets 3
  reload 1.25
  spread 0.3
  bloom 0.1 2 3
  recoil 0.2 0.3
  aim 0.5 0.6 0.7
  range 77
  projectile 40
  tracer 0 0.1 0.2 0.3
  impact 0.2
  flash
  ammo df_rounds
  model assets/models/gun.glb
  view 1 2 3 4 5 6
  hold pistol
  grip hand_r 1 2 3 4 5 6
  moveset df_moves
  blade 1 2 3 4 5 6
  camera orbit
  magazine 17
end
weapon df_blade
  melee 3 90
  magazine 2
  rated Range range 40 10 60
  camera third
end

weapon DF_Gun
  damage 1
end
item df:what?
  name No file name
end

ability df_bolt
  name Bolt
  cost Mana 5
  cooldown 2
  charges 3
  cast 0.5
  still
  channel 0 0.2
  target aimed
  range 11
  radius 4
  damage 9 cold
  self Speed 2 3
  effect Speed -3 3
  require state.a
  block state.b
  vfx ice
  speed 20
  arc 9.8
  spread 1
  knockdown 2
  falloff 1.5
  force -3
  shake 0.4
  move dash 4 2
  inflict df_burning 2
  self_status df_burning
  angle 33
  zone 0 0.25
  zone_hits allies
  signal_only
  spawn_lifetime 4
  spawn_limit 5
  spawn_health 6
  spawn_hurtbox 0.7 0.8
  spawn_offset 1 2
  recasts 0 1.23456789
  report_impact
  recharge_stat A
  damage_stat B
  labels one two
  about What it does
end
ability df_wall
  target area
  spawn_prefab assets/prefabs/a wall.prefab
end

# Two trees, mixed.
skill df_fire
  tree df_mage
  cost 2
end
skill df_axe
  tree df_fighter
end
skill df_loose
  name In no tree
end
# After fire.
skill df_blaze
  tree df_mage
  requires df_fire
  grant Damage 5
  pos 1 2
end
status df_burning
  duration 4
  tick 0.5 3 fire
  at 3 burst df_bolt
end
perk df_perk
  mod Damage 10
  when kill ability
    do heal 5
end
moveset df_moves
  name Two  hands
  attack light1
    clip A
    hit 0.1 0.2
end
effect df_bolt_trail
  light 1 0.5 0.2 8 6 0.05
  layer core rate 90 life 0.1 size 0.4 0.1 color 4 1.8 0.5 1 texture assets/fx/a.png 4 4
end
)";

void put(const fs::path& p, const std::string& text) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream(p, std::ios::binary) << text;
}

/// Every file of a folder with what is in it.
std::map<std::string, std::string> all_files(const fs::path& dir) {
    std::map<std::string, std::string> out;
    for (const auto& e : fs::recursive_directory_iterator(dir))
        if (e.is_regular_file()) ecs::read_definition_file(e.path(), out[ecs::shown_path(e.path().lexically_relative(dir))]);
        else out[ecs::shown_path(e.path().lexically_relative(dir)) + "/"];
    return out;
}

bool has(const std::vector<std::string>& lines, const char* a, const char* b = "") {
    for (const auto& l : lines) if (l.find(a) != std::string::npos && l.find(b) != std::string::npos) return true;
    return false;
}

// ---- every field of every type ----------------------------------------------------------

using schizo::def::Field;
using schizo::def::Fields;
using schizo::def::Value;

void fill(const Fields& F, void* thing, int variant, int word);

/// Another value than the one it has: `n` makes each field's its own.
void set_other(const Fields& F, std::size_t i, void* thing, int n, int variant, int word) {
    const Field& f = F.all[i];
    void* p = f.at(thing);
    const auto in_range = [&](float v) { return f.clamped ? f.high * 0.25f + 0.001f * v : v; };
    switch (f.type) {
        case Field::Type::Number: *static_cast<float*>(p) = in_range(static_cast<float>(n) + 0.25f); break;
        case Field::Type::Whole:  *static_cast<int*>(p) = n + 2; break;
        case Field::Type::Switch: *static_cast<bool*>(p) = !*static_cast<bool*>(p); break;
        case Field::Type::Word:   schizo::def::set_string(f, thing, f.choices.empty() ? "word" + std::to_string(n) : f.choices.back().word); break;
        case Field::Type::Text:   schizo::def::set_string(f, thing, f.get ? "ability label l" + std::to_string(n) + " id i1" : "Some text, # no comment " + std::to_string(n)); break;
        case Field::Type::Choice: schizo::def::set_choice(f, p, i == 0 ? variant : static_cast<int>(f.choices.size()) - 1); break;
        case Field::Type::Vector: *static_cast<glm::vec3*>(p) = {n + 0.5f, n + 1.5f, -n - 0.125f}; break;
        case Field::Type::Color:  *static_cast<glm::vec4*>(p) = {n + 0.5f, 0.25f, 0.125f, 0.75f}; break;
        case Field::Type::Colors: f.set_colors(thing, {{1, 2, 3, 0.5f}, {4, 5, 6, 0.25f}, {7, 8, 9, 0.125f}}); break;
        case Field::Type::Struct: fill(f.of(), p, variant, word); break;
        case Field::Type::List: {
            const auto& l = f.list;
            // One of each word, of each thing the first value can be; at least two.
            std::size_t many = std::max<std::size_t>(2, l.words.size());
            const Fields* inner = l.of ? &l.of() : nullptr;
            while (inner && inner->all[0].line[0] == '\0') {
                many = std::max(many, inner->all[0].type == Field::Type::Choice ? inner->all[0].choices.size() : 0);
                const Field& last = inner->all[inner->all.size() - 1];
                inner = last.type == Field::Type::Struct ? &last.of() : nullptr;
            }
            for (std::size_t k = 0; k < many; ++k) {
                void* one = l.insert(p, l.size(p));
                if (!l.of) { *static_cast<std::string*>(one) = "w" + std::to_string(n) + "_" + std::to_string(k); continue; }
                const int w = l.words.empty() ? 0 : static_cast<int>(k % l.words.size());
                if (l.begin) l.begin(one, w);
                fill(l.of(), one, static_cast<int>(k), w);
            }
        }
    }
    if (f.also) f.also(thing);
}
void fill(const Fields& F, void* thing, int variant, int word) {
    int n = 0;
    for (std::size_t i = 0; i < F.all.size(); ++i) {
        ++n;
        const Field& f = F.all[i];
        if (!f.hidden && (!f.here || f.here(thing, word)) && (!f.shown || f.shown(thing))) set_other(F, i, thing, n, variant, word);
    }
    if (F.finish) F.finish(thing);
}

struct Any { template <class T> operator T() const; };
template <class T, std::size_t... I> constexpr bool takes(std::index_sequence<I...>) { return requires { T{((void)I, Any{})...}; }; }
/// How many members a struct has (each of an array).
template <class T, std::size_t N = 90> constexpr std::size_t members() {
    if constexpr (N == 0 || takes<T>(std::make_index_sequence<N>{})) return N;
    else return members<T, N - 1>();
}
/// ... and how many a description has. A member that a line has parts of counts for each.
std::size_t described(const Fields& F) {
    const Value v(F);
    std::set<const void*> at;
    for (const Field& f : F.all) at.insert(f.at(const_cast<void*>(v.get())));
    return at.size();
}

void check_fields(void (*check)(const char*, bool)) {
    std::string wrong, silent;
    for (const auto& t : ecs::definition_types()) {
        const Fields& F = t.fields();
        Value v(F);
        *F.id(v.get()) = "all_of_it";
        if (F.begin) F.begin(v.get());
        const Value fresh = v;
        fill(F, v.get(), 1, 0);
        const std::string text = schizo::def::block_text(F, v.get());
        if (!(schizo::def::read_one(F, text) == v)) wrong += std::string(" ") + t.word;
        if (!(schizo::def::read_one(F, schizo::def::change_block(schizo::def::block_text(F, fresh.get()), fresh, v)) == v)) wrong += std::string(" ") + t.word + "(changed)";
        // Each by itself: one that is not written would be the default when read. One that the
        // form shows only with another (a blade's reach) with the first other that makes it show,
        // or the first two (an arc: something that is aimed, and flies).
        for (std::size_t i = 0; i < F.all.size(); ++i) {
            Value one = fresh;
            if (F.all[i].hidden) continue;
            const auto shown = F.all[i].shown;
            for (std::size_t first = 0; shown && !shown(one.get()) && first <= F.all.size(); ++first) {
                Value base = fresh;
                if (first > 0) {
                    if (F.all[first - 1].hidden || first - 1 == i) continue;
                    set_other(F, first - 1, base.get(), 2, 1, 0);
                }
                for (std::size_t with = 0; !shown(one.get()) && with < F.all.size(); ++with) {
                    const Field& w = F.all[with];
                    for (std::size_t choice = 0; !w.hidden && with != i && !shown(one.get()) && choice < std::max<std::size_t>(1, w.choices.size()); ++choice) {
                        one = base;
                        if (w.type == Field::Type::Choice) schizo::def::set_choice(w, w.at(one.get()), static_cast<int>(choice));
                        else set_other(F, with, one.get(), 2, 1, 0);
                    }
                }
            }
            if (shown && !shown(one.get())) { silent += std::string(" ") + t.word + "." + F.all[i].name + "(never shown)"; continue; }
            const Value before = one;
            set_other(F, i, one.get(), 3, 1, 0);
            if (F.finish) F.finish(one.get());
            if (one == before || !(schizo::def::read_one(F, schizo::def::block_text(F, one.get())) == one)) silent += std::string(" ") + t.word + "." + F.all[i].name;
        }
    }
    check(("definition fields: every field of every type, written and read, is the same" + (wrong.empty() ? "" : " -- not" + wrong)).c_str(), wrong.empty());
    check(("definition fields: each field alone, too" + (silent.empty() ? "" : " -- not" + silent)).c_str(), silent.empty());

    // A new member of one of these needs an entry in its description. (+: the id, a kind the
    // word of the line says, an array; -: a member whose two values are two entries)
    std::string missing;
    const auto all_there = [&](const char* name, std::size_t has, std::size_t in_description, int besides) {
        if (has != in_description + static_cast<std::size_t>(besides)) missing += std::string(" ") + name + " (" + std::to_string(has) + " members, " + std::to_string(in_description) + " described)";
    };
    all_there("ItemDef", members<ecs::ItemDef>(), described(ecs::item_fields()), 1);
    all_there("WeaponDef", members<ecs::WeaponDef>(), described(ecs::weapon_fields()), 1);
    all_there("AbilityDef", members<ecs::AbilityDef>(), described(ecs::ability_fields()), 1);
    all_there("StatusDef", members<ecs::StatusDef>(), described(ecs::status_fields()), 1);
    all_there("StatusTrigger", members<ecs::StatusTrigger>(), described(ecs::status_trigger_fields()), 1);
    all_there("TriggerAction", members<ecs::TriggerAction>(), described(ecs::trigger_action_fields()), 0);
    all_there("PerkDef", members<ecs::PerkDef>(), described(ecs::perk_fields()), 1);
    all_there("PerkTrigger", members<ecs::PerkTrigger>(), described(ecs::perk_trigger_fields()), 0);
    all_there("SkillNode", members<ecs::SkillNode>(), described(ecs::skill_fields()) - 1, 1);
    all_there("MovesetDef", members<ecs::MovesetDef>(), described(ecs::moveset_fields()), 1);
    all_there("MeleeMove", members<ecs::MeleeMove>() + 3, described(ecs::melee_move_fields()), 1);
    all_there("EnemyDef", members<ecs::EnemyDef>(), described(ecs::enemy_fields()), 1);
    all_there("LootDef", members<ecs::LootDef>(), described(ecs::loot_fields()), 1);
    all_there("GameModeDef", members<ecs::GameModeDef>(), described(ecs::game_mode_fields()), 1);
    all_there("QuestDef", members<ecs::QuestDef>(), described(ecs::quest_fields()), 1);
    all_there("QuestGoal", members<ecs::QuestGoal>(), described(ecs::quest_goal_fields()), 0);
    all_there("RecipeDef", members<ecs::RecipeDef>(), described(ecs::recipe_fields()), 1);
    all_there("ItemStack", members<ecs::ItemStack>(), described(ecs::item_stack_fields()), 0);
    all_there("ShopDef", members<ecs::ShopDef>(), described(ecs::shop_fields()), 1);
    all_there("BuildableDef", members<ecs::BuildableDef>(), described(ecs::building_fields()), 1);
    all_there("VehicleDef", members<ecs::VehicleDef>(), described(ecs::vehicle_fields()), 1);
    all_there("RaceTrack", members<ecs::RaceTrack>(), described(ecs::track_fields()), 1);
    all_there("FactionDef", members<ecs::FactionDef>(), described(ecs::faction_fields()), 1);
    all_there("BoardDef", members<ecs::BoardDef>(), described(ecs::board_fields()), 1);
    all_there("DialogueDef", members<ecs::DialogueDef>(), described(ecs::dialogue_fields()), 1);
    all_there("DialogueLine", members<ecs::DialogueLine>(), described(ecs::dialogue_line_fields()), 0);
    all_there("DialogueChoice", members<ecs::DialogueChoice>(), described(ecs::dialogue_choice_fields()), 0);
    all_there("BehaviorDef", members<ecs::BehaviorDef>(), described(ecs::behavior_fields()), 1);
    all_there("BehaviorStep", members<ecs::BehaviorStep>(), described(ecs::behavior_step_fields()), 0);
    all_there("VendorEntry", members<ecs::VendorEntry>(), described(ecs::vendor_entry_fields()), 0);
    all_there("DropEntry", members<ecs::DropEntry>(), described(ecs::drop_fields()), 0);
    all_there("EffectLayer", members<schizo::vfx::EffectLayer>(), described(schizo::vfx::effect_layer_fields()), 6);
    check(("definition fields: no member of a definition is without a description" + (missing.empty() ? "" : " -- but" + missing)).c_str(), missing.empty());
}

/// Changing a file in the Items window: what is not changed stays as it is written.
void check_document(void (*check)(const char*, bool)) {
    const std::string text =
        "# About this file.\n\n# The gun.\nweapon dd_gun   # mine\n\tname  Old Gun\n  damage   20 fire  # a lot\n  # slow\n  rpm 300\n"
        "  from_a_later_version 7\n  ammo dd_rounds\nend\n\n# Nobody's comment.\n\n"
        "status dd_wet\n  duration 5   # s\n  at 3 burst dd_blast\n  mod Speed -1\n  mod Armor 2 # rust\nend\n\nitem\n  name No id\nend\n"
        "effect dd_glow\n  layer core   count 2  life 0.1 0.2   size 1   # small\n  layer rim    count 1\nend\n# The end.";
    ecs::ItemsDoc doc = ecs::parse_items_doc(text);
    const bool same = doc.entries.size() == 4 && ecs::items_doc_to_text(doc) == text;
    check("items doc: nothing changed, every byte is the same, also of a block that does not read", same);
    if (!same) return;

    auto& gun = doc.entries[0];
    gun.as<ecs::WeaponDef>().damage = 25;
    gun.as<ecs::WeaponDef>().reload_time = 3;
    gun.edited();
    auto& wet = doc.entries[1];
    wet.as<ecs::StatusDef>().mods.erase(wet.as<ecs::StatusDef>().mods.begin());
    wet.as<ecs::StatusDef>().triggers[0].value = 4;
    wet.edited();
    auto& glow = doc.entries[3];
    glow.as<schizo::vfx::EffectDef>().layers[0].count = 5;
    glow.edited();
    std::string expected = text;
    const auto put_in = [&](const std::string& from, const std::string& to) { expected.replace(expected.find(from), from.size(), to); };
    put_in("damage   20 fire  # a lot", "damage 25 fire  # a lot");
    put_in("  rpm 300\n", "  rpm 300\n  reload 3\n");
    put_in("  mod Speed -1\n", "");
    put_in("at 3 burst", "at 4 burst");
    put_in("core   count 2", "core   count 5");
    const std::string now = ecs::items_doc_to_text(doc);
    if (now != expected) std::cout << "    it is now:\n" << now << "\n";
    check("items doc: a change touches its own lines only; comments, spacing and what this version does not know stay", now == expected);

    // What the comment behind a line says is never taken for a value that was left out.
    ecs::ItemsDoc other = ecs::parse_items_doc("ability dd_a\n  damage 9 fire # hot\nend\n");
    other.entries[0].as<ecs::AbilityDef>().damage_type = "magic";
    other.entries[0].edited();
    const std::string plain = ecs::items_doc_to_text(other);
    check("items doc: a value that becomes the default does not turn a comment into one",
          ecs::parse_abilities_text(plain).at(0).damage_type == "magic" && plain.find("# hot") != std::string::npos);

    doc.swap(0, 1);
    doc.erase(1);
    const std::string moved = ecs::items_doc_to_text(doc);
    check("items doc: moved and deleted, other comments stay where they are",
          moved.rfind("# About this file.\n\nstatus dd_wet\n", 0) == 0 && moved.find("dd_gun") == std::string::npos && moved.find("# The gun.") == std::string::npos &&
          moved.find("# Nobody's comment.\n") != std::string::npos && moved.ends_with("# The end."));
}

/// A field that names another thing has what there is of that type, and says when there is no such thing.
void check_names(void (*check)(const char*, bool)) {
    ecs::register_items_text("item dn_rounds\nend\nability dn_bolt\nend\nweapon dn_gun\nend\n");
    const ecs::ItemsDoc open = ecs::parse_items_doc(
        "weapon dn_new\n  ammo dn_shells\n  moveset dn_moves\nend\nitem dn_shells\nend\n"
        "status dn_on\n  at 2 burst dn_bolt\n  expire apply dn_of\n  tag any.word\nend\nability dn_put\n  inflict dn_on\nend\n"
        "moveset dn_two\n  attack a\n  attack b\n    after a\n  attack c\n    after z\nend\n");
    ecs::DefinitionNames names(&open);
    const auto wrong = [&](std::size_t i) { return ecs::missing_names(open.entries[i].type(), open.entries[i].now.get(), names); };
    const auto& items = names.of("item");
    check("names: a weapon's ammo is one of the items, those of the open file too; an attack of a status one of the abilities",
          items.count("dn_rounds") && items.count("dn_shells") && !items.count("dn_gun") && !items.count("dn_bolt") &&
          names.of("ability").count("dn_bolt") && names.of("ability").count("dn_put") && !names.of("ability").count("dn_rounds"));
    check("names: one that nothing has is found, in a list and in what it holds too; a free word is never wrong",
          wrong(0) == std::vector<std::string>{"moveset: dn_moves"} && wrong(1).empty() && wrong(2) == std::vector<std::string>{"status: dn_of"} &&
          wrong(3).empty() && wrong(4) == std::vector<std::string>{"after: z"});
}

/// An enemy type gives what its object does not have; the fallen drop what their loot table says.
void check_enemies(void (*check)(const char*, bool)) {
    ecs::register_items_text("item de_coin\n  max_stack 99\nend\nitem de_gem\nend\nloot de_loot\n  rolls 3\n  drop de_coin count 2 4\nend\n"
                             "enemy de_wolf\n  health 60\n  stat Armor 5\n  stat Damage 20\n  tag team.enemy\n  moves de_bite\n  damage 12\n  drops de_loot\n  corpse 1\nend\n");
    ecs::World w;
    const auto* wolf = ecs::find_enemy("de_wolf");
    const ecs::Entity plain = w.create(), own = w.create();
    ecs::AttributeSet tough;
    tough.define("Health", 200.0f, 0.0f, 200.0f);
    w.add<ecs::AttributeSet>(own, tough);
    ecs::Mortal mortal;
    mortal.loot.push_back({"de_gem", 1.0f, 1.0f, 1, 1});
    w.add<ecs::Mortal>(own, mortal);
    ecs::GameplayTags friendly;
    friendly.add("team.player");
    w.add<ecs::GameplayTags>(own, friendly);
    for (int twice = 0; twice < 2; ++twice) for (const auto e : {plain, own}) ecs::give_enemy_body(w, e, wolf);
    const auto stat = [&](ecs::Entity e, const char* name) { return w.get<ecs::AttributeSet>(e).get(name, -1.0f); };
    check("enemy type: its health, attributes, side, bite and death are on an object that has none",
          stat(plain, "Health") == 60 && stat(plain, "Armor") == 5 && stat(plain, "Damage") == 20 && w.get<ecs::GameplayTags>(plain).has("team.enemy") &&
              w.get<ecs::MeleeFighter>(plain).damage == 12 && w.has<ecs::CombatActor>(plain) && ecs::given_by_type(w, plain, "Mortal"));
    check("enemy type: what the object has itself counts",
          stat(own, "Health") == 200 && stat(own, "Armor") == 5 && !w.get<ecs::GameplayTags>(own).has("team.enemy") && w.get<ecs::Mortal>(own).table.empty() &&
              !ecs::given_by_type(w, own, "Mortal") && !ecs::given_by_type(w, own, "Attributes"));

    for (const auto e : {plain, own}) w.get<ecs::AttributeSet>(e).set("Health", 0.0f);
    ecs::Rng rng(3);
    std::vector<ecs::LifeEvent> events;
    ecs::tick_life(w, 0.1f, nullptr, rng, events);
    bool coins = false, gem = false;
    for (const auto& ev : events) {
        const auto all = [&](const char* id, int least, int most) {
            return std::all_of(ev.loot.begin(), ev.loot.end(), [&](const auto& i) { return i.def_id == id && i.quantity >= least && i.quantity <= most; });
        };
        if (ev.entity == plain) coins = ev.loot.size() == 3 && all("de_coin", 2, 4);
        if (ev.entity == own)   gem   = ev.loot.size() == 1 && all("de_gem", 1, 1);
    }
    check("loot table: the fallen drop what it says, one with a list of its own drops that", events.size() == 2 && coins && gem);

    // A Mortal without a table is written as ever; with one it is read again.
    std::vector<std::uint8_t> before, after;
    ecs::serialize_mortal(&w.get<ecs::Mortal>(own), before);
    ecs::serialize_mortal(&w.get<ecs::Mortal>(plain), after);
    ecs::Mortal back;
    ecs::deserialize_mortal(&back, after.data(), after.size());
    check("loot table: a Mortal keeps its name in a file, and without one its bytes are the old ones",
          before[0] == 1 && after[0] == 3 && back.table == "de_loot" && back.corpse_time == 1.0f);
}

/// A mode of the config has the rules of its type, and what the config says counts before them.
void check_game_modes(void (*check)(const char*, bool)) {
    using Lines = std::map<std::string, std::string>;
    const auto mode = [](const Lines& lines) {
        return ecs::game_mode_of([&](const char* word) -> const std::string* {
            const auto it = lines.find(word);
            return it == lines.end() ? nullptr : &it->second;
        });
    };
    const auto say = [](const char* rounds) {
        ecs::register_items_text(std::string("gamemode de_duel\n  name Duel of Two\n  scene scenes/a.scene\n  guest_offset 3 0 -1\n  rounds ") + rounds + "\n  arena 54\n  health 150\nend\n");
    };
    say("3");
    const ecs::GameModeDef typed = mode({{"type", "de_duel"}}), own = mode({{"type", "de_duel"}, {"rounds_to_win", "1"}, {"title", "Quick"}});
    check("game mode: a mode of the config has the rules of its type, a line of its own counts before them",
          typed.name == "Duel of Two" && typed.scene == "scenes/a.scene" && typed.rounds_to_win == 3 && typed.guest_offset.z == -1.0f && typed.players == 2 &&
              own.rounds_to_win == 1 && own.name == "Quick" && own.health == 150 && own.arena_radius == 54.0f);
    say("5");
    check("game mode: a number changed in the file is that of the modes without their own",
          mode({{"type", "de_duel"}}).rounds_to_win == 5 && mode({{"type", "de_duel"}, {"rounds_to_win", "1"}}).rounds_to_win == 1);
    const ecs::GameModeDef old = mode({{"scene", "scenes/b.scene"}, {"title", "Raid"}, {"objective", "Win"}, {"players", "99"}, {"rounds_to_win", "2"}, {"health", "120"},
                                       {"skill_points", "4"}, {"arena_radius", "12"}, {"respawn_seconds", "6"}, {"wipe_seconds", "8"}, {"guest_offset", "3,0,1.5"},
                                       {"victory_flag", "won"}, {"victory_text", "Done"}});
    ecs::GameModeDef same;
    same.scene = "scenes/b.scene"; same.name = "Raid"; same.objective = "Win"; same.players = 32; same.rounds_to_win = 2; same.health = 120;
    same.skill_points = 4; same.arena_radius = 12; same.respawn_seconds = 6; same.wipe_seconds = 8; same.guest_offset.x = 3; same.guest_offset.z = 1.5f;
    same.victory_flag = "won"; same.victory_text = "Done";
    check("game mode: one without a type is as the config says", old == same && mode({}) == ecs::GameModeDef{});
}

}  // namespace

void check_definition_files(void (*check)(const char*, bool)) {
    check_fields(check);
    check_document(check);
    check_names(check);
    check_enemies(check);
    check_game_modes(check);
    const fs::path root = fs::temp_directory_path() / "gws_definition_files";
    std::error_code ec;
    fs::remove_all(root, ec);

    // The writers lose nothing the readers read.
    {
        std::string unix_text = kItems, written;
        const ecs::ItemsDoc doc = ecs::parse_items_doc(unix_text);
        const fs::path a = root / "read", b = root / "written";
        put(a / "all.items", unix_text);
        for (const auto& e : doc.entries) written += schizo::def::block_text(e.type().fields(), e.now.get());
        put(b / "all.items", written);
        const auto x = ecs::read_definitions(a), y = ecs::read_definitions(b);
        const std::string differs = ecs::definitions_differ(x, y);
        check(("definition files: written anew, every field is as it was" + (differs.empty() ? "" : " -- not " + differs)).c_str(),
              x.count() == 15 && differs.empty());
        const auto guns = ecs::parse_weapons_text(ecs::weapon_def_text(ecs::parse_weapons_text(kItems)[0]));
        const auto items = ecs::parse_items_text(ecs::item_def_text(ecs::parse_items_text(kItems)[0]));
        check("definition files: a camera weapon keeps its magazine, and icons are written",
              guns.size() == 1 && guns[0].camera == "orbit" && guns[0].mag_size == 17 && guns[0].icon == "assets/icons/gun.png" &&
              items.size() == 1 && items[0].icon == "assets/icons/potion red.png");
    }

    // The split: once with line ends as on Unix, once as on Windows.
    for (const bool windows : {false, true}) {
        std::string text = kItems;
        if (windows)
            for (std::size_t i = 0; (i = text.find('\n', i)) != std::string::npos; i += 2) text.insert(i, "\r");
        const fs::path dir = root / (windows ? "windows" : "unix");
        put(dir / "all.items", text);
        const ecs::Definitions before = ecs::read_definitions(dir);
        const ecs::SplitResult r = ecs::split_items_files(dir);
        const ecs::Definitions after = ecs::read_definitions(dir);
        const auto now = all_files(dir);
        std::string expected = "# The potion.\n# It heals.\nitem df_potion\n";
        if (windows) expected = "# The potion.\r\n# It heals.\r\nitem df_potion\r\n";
        check(windows ? "split: the same with Windows line ends" : "split: one file for each thing, and every struct is the same",
              r.done && r.why.empty() && r.things == 14 && r.written.size() == 14 && before.count() == 15 && after.count() == 15 &&
              ecs::definitions_differ(before, after).empty() && after.warnings.empty());
        check("split: named after the ids; a twin in capitals and an id that is no file name get a readable one",
              now.count("weapons/df_gun.weapon") && now.count("weapons/DF_Gun_2.weapon") && now.count("items/df_what_.item") &&
              now.count("statuses/df_burning.status") && now.count("perks/df_perk.perk") && now.count("movesets/df_moves.moveset") &&
              now.count("effects/df_bolt_trail.effect") && now.count("abilities/df_bolt.ability") &&
              now.count("skilltrees/df_mage.skilltree") && now.count("skilltrees/df_fighter.skilltree") && now.count("skilltrees/default.skilltree"));
        check("split: the text as it was written, with the comment above it; the old file is put away",
              now.at("items/df_potion.item").rfind(expected, 0) == 0 && now.at("skilltrees/df_mage.skilltree").find("# After fire.") != std::string::npos &&
              !now.count("all.items") && now.at("all.items.bak") == text);
    }

    // A file in the way: refused, and nothing is touched.
    {
        const fs::path dir = root / "in_the_way";
        put(dir / "all.items", kItems);
        put(dir / "weapons/DF_GUN.weapon", "weapon something_else\nend\n");
        const auto was = all_files(dir);
        const ecs::SplitResult r = ecs::split_items_files(dir);
        check("split: a file is there already -- it says which, and leaves everything as it was",
              !r.done && r.why.find("weapons/DF_GUN.weapon") != std::string::npos && all_files(dir) == was);
    }

    // The same id in several files.
    {
        const fs::path dir = root / "twice";
        put(dir / "b.items", "weapon x\n  damage 2\nend\nskill one\n  tree t\nend\n");
        put(dir / "a.items", "weapon x\n  damage 1\nend\nweapon y\n  damage 1\nend\nskill two\n  tree t\nend\n");
        put(dir / "z/own.weapon", "weapon y\n  damage 9\nend\n");
        const ecs::Definitions d = ecs::read_definitions(dir);
        auto damage = [](const ecs::Definitions& from, const char* id) {
            (void)from;
            const auto* w = ecs::find_weapon(id);
            return w ? w->damage : -1.0f;
        };
        std::vector<std::string> warnings;
        const int n = ecs::load_items_dir(dir.string(), &warnings);
        check("load: .items files by path, the last one counts and the log names both; a thing's own file counts before them",
              d.files.size() == 3 && ecs::shown_path(d.files[0].filename()) == "a.items" && ecs::shown_path(d.files[2].filename()) == "own.weapon" &&
              n == 4 && damage(d, "x") == 2.0f && damage(d, "y") == 9.0f && warnings.size() == 1 && has(warnings, "a.items", "b.items") &&
              ecs::skill_tree_named("t").nodes.size() == 2 && ecs::skill_tree_named("t").nodes[0].id == "two");

        const auto was = all_files(dir);
        const ecs::SplitResult half = ecs::split_items_files(dir, {dir / "a.items"});
        check("split: a tree that another file has skills of is not torn apart", !half.done && has({half.why}, "'t'", "b.items") && all_files(dir) == was);
        const ecs::SplitResult r = ecs::split_items_files(dir);
        check("split: a definition that another file overrides is not made to count, and it is named",
              r.done && r.things == 2 && r.not_taken.size() == 2 && has(r.not_taken, "'x'", "b.items") && has(r.not_taken, "'y'", "own.weapon") &&
              ecs::definitions_differ(d, ecs::read_definitions(dir)).empty());

        put(dir / "z/again.weapon", "weapon y\n  damage 3\nend\n");
        ecs::load_items_dir(dir.string(), &warnings);
        check("load: two files of their own with one id -- the log names both", damage(d, "y") == 9.0f && warnings.size() == 1 && has(warnings, "again.weapon", "own.weapon"));
    }

    // Loaded again, what is no longer in a file is gone, and what code had registered is back.
    {
        const fs::path dir = root / "again";
        ecs::WeaponDef built_in;
        built_in.id = "df_builtin"; built_in.damage = 5.0f;
        ecs::register_weapon(built_in);
        put(dir / "weapons/df_builtin.weapon", "weapon df_builtin\n  damage 50\nend\n");
        put(dir / "weapons/df_gone.weapon", "weapon df_gone\nend\n");
        put(dir / "old.items", "perk df_gone\nend\nperk df_stays\nend\n");
        ecs::load_items_dir(dir.string());
        const bool there = ecs::find_weapon("df_gone") && ecs::find_perk_def("df_gone") && ecs::find_weapon("df_builtin")->damage == 50.0f;
        fs::remove(dir / "weapons/df_gone.weapon");
        fs::remove(dir / "weapons/df_builtin.weapon");
        put(dir / "old.items", "perk df_stays\nend\n");
        ecs::load_items_dir(dir.string());
        check("load again: a deleted file's thing and a deleted block's are gone, a built-in one is back",
              there && !ecs::find_weapon("df_gone") && !ecs::find_perk_def("df_gone") && ecs::find_perk_def("df_stays") &&
              ecs::find_weapon("df_builtin") && ecs::find_weapon("df_builtin")->damage == 5.0f);
        fs::remove_all(dir, ec);
        ecs::load_items_dir(dir.string());
        check("load again: the folder is gone, and with it what it defined", !ecs::find_perk_def("df_stays"));
    }

    // Copies are things of their own, and the starters of new files read as one thing.
    {
        const fs::path dir = root / "copies";
        put(dir / "weapons/gun.weapon", "# A gun.\nweapon gun   # the first\n  damage 3\nend\n");
        put(dir / "weapons/gun - Copy (2).weapon", "# A gun.\nweapon gun   # the first\n  damage 3\nend\n");
        put(dir / "more/gun.weapon", "weapon gun\n  damage 3\nend\n");
        const std::string tree = "skill a\n  tree old\nend\nskill b\nend\n";
        put(dir / "skilltrees/old.skilltree", tree);
        put(dir / "skilltrees/new.skilltree", tree);
        const auto said = ecs::give_copies_their_own_ids(dir, {dir / "weapons/gun - Copy (2).weapon", dir / "more", dir / "skilltrees/new.skilltree"});
        const auto files = all_files(dir);
        const ecs::Definitions d = ecs::read_definitions(dir);
        const ecs::DefinitionList& trees = *d.kinds[5].list;
        check("a copied file is a new thing: its id is made from its name, the rest stays",
              said.size() == 3 && files.at("weapons/gun - Copy (2).weapon") == "# A gun.\nweapon gun_Copy_2   # the first\n  damage 3\nend\n" &&
              files.at("more/gun.weapon") == "weapon gun_2\n  damage 3\nend\n" && d.kinds[1].list->size() == 3 &&
              files.at("skilltrees/new.skilltree") == "skill a\n  tree new\nend\nskill b\n  tree new\nend\n" && trees.size() == 4 &&
              files.at("skilltrees/old.skilltree") == tree);

        bool one_each = true;
        for (const ecs::DefinitionType& t : ecs::definition_types()) {
            const fs::path p = root / "new" / (std::string("my_own") + t.ending);
            put(p, ecs::new_definition_text(t, ecs::id_for_file(p)));
        }
        const ecs::Definitions fresh = ecs::read_definitions(root / "new");
        for (const auto& k : fresh.kinds) one_each = one_each && k.list->size() >= 1 && k.list->id(0) == "my_own";
        check("a new file of each kind holds one thing, called like the file", one_each && fresh.warnings.empty() && fresh.files.size() == ecs::definition_types().size());
    }
    fs::remove_all(root, ec);
}
