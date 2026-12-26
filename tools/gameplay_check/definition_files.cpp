// gameplay_check: a file for each thing a game defines (ecs/gameplay_definitions.h),
// and the split of an old .items file into them (ecs/gameplay_definition_files.h).

#include "ecs/gameplay_definition_files.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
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

}  // namespace

void check_definition_files(void (*check)(const char*, bool)) {
    const fs::path root = fs::temp_directory_path() / "gws_definition_files";
    std::error_code ec;
    fs::remove_all(root, ec);

    // The writers lose nothing the readers read.
    {
        std::string unix_text = kItems, written;
        const ecs::ItemsDoc doc = ecs::parse_items_doc(unix_text);
        const fs::path a = root / "read", b = root / "written";
        put(a / "all.items", unix_text);
        put(b / "all.items", ecs::items_doc_to_text(doc));
        const auto x = ecs::read_definitions(a), y = ecs::read_definitions(b);
        const std::string differs = ecs::definitions_differ(x, y);
        check(("definition files: written by the Items window, every field is as it was" + (differs.empty() ? "" : " -- not " + differs)).c_str(),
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
