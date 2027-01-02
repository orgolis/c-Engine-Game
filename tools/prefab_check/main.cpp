// ============================================================================
// prefab_check -- a prefab gives back the SUBTREE that was saved.
//
// The user's request was "save it with all properties and children", and each
// part of that fails quietly in its own way:
//
//   * PROPERTIES: a prefab writer that captures the entity but not its
//     components produces a file that loads, names itself correctly, and is
//     an empty box. Nothing errors.
//   * GAMEPLAY: the components of the ECS are not in the entity, and up to
//     0.9.49 a prefab was written without them: an enemy came back without
//     health and weapon. Another button wrote those and nothing else, into
//     files with the same ending. All three kinds of file have to open.
//   * CHILDREN: a writer that emits the subtree but keeps the ROOT's
//     PARENT_ID -- the id of whatever it was parented to in the scene it came
//     from -- produces a prefab that lands at the scene root anyway, because
//     the id resolves to nothing on load. It looks correct until the day that
//     id happens to exist in the target scene, and then the prefab silently
//     parents itself to a stranger.
//   * IDS: entities must get FRESH ids. Reusing the saved ones means
//     instantiating a prefab twice gives two entities claiming one id.
//
// Values here are deliberately non-default: against defaults, a writer that
// writes nothing and one that writes correctly give the same answer.
// ============================================================================
#include "scene_serializer.h"

#include "collider_component.h"
#include "ecs/gameplay_combat.h"
#include "ecs/gameplay_definitions.h"
#include "ecs/gameplay_enemy_body.h"
#include "ecs/gameplay_interaction.h"
#include "ecs/gameplay_item_file.h"
#include "ecs/gameplay_life.h"
#include "ecs/gameplay_savegame.h"
#include "ecs/gameplay_vehicles.h"
#include "ecs/gameplay_weapons.h"
#include "ecs_bridge.h"
#include "enemy_types.h"
#include "entity.h"
#include "mesh_renderer_component.h"
#include "npc_agent_component.h"
#include "particle_emitter_component.h"
#include "play_mode_changes.h"
#include "prefab_copies.h"
#include "prefab_files.h"
#include "prefab_kind.h"
#include "scene.h"
#include "transform.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace schizo;
using Object = std::shared_ptr<scene::Entity>;
using Scene  = std::shared_ptr<scene::Scene>;
using Io     = editor::SceneSerializer;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) < eps; }

std::shared_ptr<scene::Entity> find_child(const std::shared_ptr<scene::Entity>& parent,
                                          const std::string& name) {
    for (const auto& c : parent->GetChildren())
        if (c->GetName() == name) return c;
    return nullptr;
}

std::string read_all(const std::string& path) {
    std::ifstream f(path);      // as text: on Windows the lines end in CR LF
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// ---------------------------------------------------------------------------
// The gameplay components
// ---------------------------------------------------------------------------

template <typename T> T* part(editor::EcsSceneBridge& bridge, const Object& o, bool make = false) {
    const auto at = bridge.components_of(*o, make);
    if (!at) return nullptr;
    const auto e = static_cast<ecs::Entity>(at.entity);
    if (make && !at.world->has<T>(e)) at.world->add<T>(e, T{});
    return at.world->try_get<T>(e);
}

ecs::Entity entity_of(const editor::EcsSceneBridge& bridge, const Object& o) {
    return static_cast<ecs::Entity>(bridge.ecs_entity_id(o->GetTransform()));
}

// Its components as text, without the number a saved game finds it by: a copy has its own.
std::vector<std::string> components(editor::EcsSceneBridge& bridge, const Object& o) {
    auto lines = o ? bridge.components(*o) : std::vector<std::string>{"(there is no such object)"};
    std::erase_if(lines, [](const std::string& l) { return l.compare(0, 8, "Save Id\t") == 0; });
    return lines;
}

// A guard with what a fight needs, a shield that has health of its own, and a lamp that
// is switched off.
struct Fort {
    editor::EcsSceneBridge bridge;
    Scene  scene = std::make_shared<scene::Scene>("fort");
    Object guard, shield, lamp;

    Fort() {
        ecs::register_items_text("item fort_rounds\n  kind material\n  max_stack 500\nend\n"
                                 "weapon fort_rifle\n  fire auto\n  damage 7\n  magazine 6\n  rpm 240\n  spread 0\nend\n");
        bridge.sync_and_run(scene);
        guard = scene->CreateEntity("Guard");
        guard->GetTransform()->SetLocalPosition({3.0f, 0.0f, -2.0f});
        guard->AddComponent<scene::MeshRendererComponent>(scene::MeshType::Capsule, glm::vec4(0.8f, 0.3f, 0.2f, 1.0f));
        guard->AddComponent<scene::ColliderComponent>(scene::ColliderShape::Capsule);
        guard->GetNpcAgentComponent()->enabled = true;
        guard->GetNpcAgentComponent()->sight_range = 17.0f;
        shield = scene->CreateEntity("Shield");
        shield->SetParent(guard);
        lamp = scene->CreateEntity("Lamp");
        lamp->SetParent(shield);
        lamp->SetActive(false);

        auto* stats = part<ecs::AttributeSet>(bridge, guard, true);
        stats->define("Health", 80.0f, 0.0f, 80.0f).current = 60.0f;
        stats->define("resist.physical", 0.25f, -1.0f, 1.0f);
        part<ecs::GameplayTags>(bridge, guard, true)->add("team.enemy");
        auto* body = part<ecs::CombatActor>(bridge, guard, true);
        body->hurt_radius = 1.1f;
        body->hurt_height = 0.9f;
        auto* gun = part<ecs::WeaponState>(bridge, guard, true);
        gun->weapon_id = "fort_rifle";
        gun->ammo_in_mag = 5;
        gun->reserve = 12;
        auto* mortal = part<ecs::Mortal>(bridge, guard, true);
        mortal->corpse_time = 0.5f;
        mortal->loot.push_back({"fort_rounds", 1.0f, 1.0f, 3, 7});
        part<ecs::SaveId>(bridge, guard, true)->value = 41;
        part<ecs::AttributeSet>(bridge, shield, true)->define("Health", 15.0f, 0.0f, 30.0f);
        part<ecs::GameplayTags>(bridge, lamp, true)->add("light.lamp");
        // What an editor of a newer version has given it.
        guard->KeepText().components = {"Weather Sense\t0011aabb"};
        guard->KeepText().component_ends = {{"Tags", "0000803f"}};
        bridge.sync_and_run(scene);
    }
};

// The guard against somebody who stands in front of it: it shoots while it has rounds, and
// is hit until it dies. Every frame in which something changes.
std::string fight(editor::EcsSceneBridge& bridge, const Scene& scene, const Object& guard) {
    const glm::vec3 at = guard->GetTransform()->GetWorldPosition();
    const Object rival = scene->CreateEntity("Rival");
    rival->GetTransform()->SetLocalPosition(at + glm::vec3(0.0f, 0.0f, 6.0f));
    bridge.sync_and_run(scene);
    part<ecs::AttributeSet>(bridge, rival, true)->define("Health", 200.0f, 0.0f, 200.0f);
    part<ecs::CombatActor>(bridge, rival, true);
    ecs::World& w = bridge.world();
    const ecs::Entity me = entity_of(bridge, guard);
    const auto health = [&](const Object& o) {
        const auto* a = part<ecs::AttributeSet>(bridge, o);
        return a ? std::to_string(a->get("Health", -1.0f)) : std::string("none");
    };
    ecs::Rng rng(5);
    std::string story, before;
    for (int frame = 1; frame <= 240; ++frame) {
        if (auto* gun = part<ecs::WeaponState>(bridge, guard); gun && !ecs::is_dead(w, me))
            ecs::trigger_weapon(w, me, at + glm::vec3(0.0f, 1.0f, 0.0f), {0.0f, 0.0f, 1.0f}, *gun, true, true, &bridge.events(), static_cast<uint64_t>(frame));
        if (frame % 20 == 0) ecs::apply_damage(w, me, ecs::DamageInfo{12.0f, "physical"});
        bridge.update_gameplay(/*playing=*/true, /*paused=*/false, 1.0f / 60.0f);
        std::vector<ecs::LifeEvent> events;
        ecs::tick_life(w, 1.0f / 60.0f, &bridge.events(), rng, events);
        const auto* gun = part<ecs::WeaponState>(bridge, guard);
        std::string now = "guard " + health(guard) + ", rival " + health(rival) + ", rounds " + (gun ? std::to_string(gun->ammo_in_mag) : "none");
        for (const auto& ev : events) {
            if (ev.entity != me) continue;
            now += ev.kind == ecs::LifeEvent::Kind::Died ? ", it dies" : ", it is gone";
            for (const auto& item : ev.loot) now += " and leaves " + std::to_string(item.quantity) + " " + item.def_id;
        }
        if (now != before) story += std::to_string(frame) + ": " + now + "\n";
        before = now;
    }
    bridge.update_gameplay(/*playing=*/false, /*paused=*/false, 0.0f);
    return story;
}

void gameplay(const std::string& path) {
    std::printf("\nThe gameplay components:\n");
    Fort fort;
    check(Io::SavePrefab(path, fort.guard, &fort.bridge), "an enemy with a shield and a lamp is saved");
    const std::string text = read_all(path);
    {
        const Object copy = Io::LoadPrefab(path, fort.scene, &fort.bridge);
        const Object shield = copy ? find_child(copy, "Shield") : nullptr;
        const Object lamp = shield ? find_child(shield, "Lamp") : nullptr;
        check(copy && components(fort.bridge, copy) == components(fort.bridge, fort.guard) && components(fort.bridge, copy).size() == 6,
              "placed again it has them: health, side, body, weapon, death, and one that only a newer version knows");
        check(components(fort.bridge, shield) == components(fort.bridge, fort.shield) && components(fort.bridge, shield).size() == 1, "so has what hangs on it");
        check(components(fort.bridge, lamp) == components(fort.bridge, fort.lamp) && components(fort.bridge, lamp).size() == 1 && lamp && !lamp->IsActive(),
              "and what is switched off");
        const auto* agent = copy ? std::as_const(*copy).GetNpcAgentComponent() : nullptr;
        check(copy && copy->GetComponent<scene::MeshRendererComponent>() && copy->GetComponent<scene::ColliderComponent>() && agent && agent->enabled &&
                  agent->sight_range == 17.0f,
              "with its mesh, its collider and its eyes");
        const auto* own = part<ecs::SaveId>(fort.bridge, fort.guard);
        const auto* its = copy ? part<ecs::SaveId>(fort.bridge, copy) : nullptr;
        check(own && its && own->value == 41 && its->value != 41, "saved games tell the two apart");
    }
    {
        // Both start with what is in the file, each in a scene where nobody else is in the way.
        Fort original;
        editor::EcsSceneBridge bridge;
        const Scene there = std::make_shared<scene::Scene>("there");
        for (const char* name : {"Tree", "Rock", "Well"}) there->CreateEntity(name);
        bridge.sync_and_run(there);
        const Object placed = Io::LoadPrefab(path, there, &bridge);
        const std::string before = fight(original.bridge, original.scene, original.guard);
        const std::string after = placed ? fight(bridge, there, placed) : "";
        const auto said = [&](const char* what) { return before.find(what) != std::string::npos; };
        const bool whole = said("rival 193.") && said("rounds 0") && said("it dies and leaves") && said("fort_rounds") && said("it is gone");
        check(whole, "(a fight: the guard hits, runs out of rounds, dies and leaves something)");
        check(after == before, "the one that was made a prefab and placed in another scene fights the same way, frame by frame");
        if (!whole || after != before) std::printf("--- the original\n%s--- the placed one\n%s", before.c_str(), after.c_str());
    }
    {
        // On a stage of its own, as the Inspector opens it (editor/src/prefabs.cpp).
        editor::EcsSceneBridge bridge;
        const Scene stage = std::make_shared<scene::Scene>("stage");
        bridge.sync_and_run(stage);
        const Object itself = Io::OpenPrefab(path, stage, &bridge);
        bridge.sync_and_run(stage);
        check(itself && Io::SavePrefab(path, itself, &bridge) && read_all(path) == text, "opened to be edited and saved, it is the same file");
        auto* stats = itself ? part<ecs::AttributeSet>(bridge, itself) : nullptr;
        if (stats) stats->set("Health", 12.0f);
        const bool saved = itself && Io::SavePrefab(path, itself, &bridge);
        std::istringstream old_lines(text), new_lines(read_all(path));
        std::string a, b;
        int others = 0;
        while (std::getline(old_lines, a) && std::getline(new_lines, b))
            if (a != b) { ++others; if (b.compare(0, 21, "COMPONENT=Attributes\t") != 0) others += 100; }
        check(saved && others == 1, "and a change of its health is one other line in it");
        const Object placed = Io::LoadPrefab(path, fort.scene, &fort.bridge);
        const auto* now = placed ? part<ecs::AttributeSet>(fort.bridge, placed) : nullptr;
        check(now && now->get("Health") == 12.0f, "that every one placed from now on has");
    }
    {
        // The tools have no bridge.
        const Scene there = std::make_shared<scene::Scene>("text");
        std::ofstream(path) << text;
        const Object as_text = Io::OpenPrefab(path, there, nullptr);
        check(as_text && Io::SavePrefab(path, as_text, nullptr) && read_all(path) == text, "without anybody who takes them they stay with it as text");
    }
}

// ---------------------------------------------------------------------------
// Files of the versions before
// ---------------------------------------------------------------------------

void older_files(const std::string& path) {
    std::printf("\nOlder files:\n");
    editor::EcsSceneBridge bridge;
    const Scene scene = std::make_shared<scene::Scene>("scene");
    bridge.sync_and_run(scene);

    // As the button in the Inspector of 0.9.49 wrote it.
    std::ofstream(path) << "PREFAB House\n"
        "Attributes\t02000000060000004865616c7468000070420000704200000000000070420500000053706565640000a0400000a040000000000000a041\n"
        "Tags\t010000000a0000007465616d2e656e656d79\n"
        "Mortal\t01000000060000004865616c7468000080400000000001000000020000000c0000007269666c655f726f756e647300004040cdcc4c3f0f0000001e000000"
        "0d0000006865616c74685f706f74696f6e0000803f9a99193f0100000001000000\n";
    const Object house = Io::LoadPrefab(path, scene, &bridge);
    const auto mesh = house ? house->GetComponent<scene::MeshRendererComponent>() : nullptr;
    const auto box = house ? house->GetComponent<scene::ColliderComponent>() : nullptr;
    check(house && house->GetName() == "House" && mesh && mesh->GetMeshType() == scene::MeshType::Cube && mesh->GetColor() == glm::vec4(0.5f, 0.8f, 1.0f, 1.0f) &&
              box && box->GetShape() == scene::ColliderShape::Box,
          "one with gameplay components only is the cube that it was");
    const auto* stats = house ? part<ecs::AttributeSet>(bridge, house) : nullptr;
    const auto* tags = house ? part<ecs::GameplayTags>(bridge, house) : nullptr;
    const auto* mortal = house ? part<ecs::Mortal>(bridge, house) : nullptr;
    check(stats && stats->get("Health") == 60.0f && stats->get("Speed") == 5.0f && tags && tags->has("team.enemy") && mortal && mortal->corpse_time == 4.0f &&
              mortal->loot.size() == 2,
          "with these components");
    {
        editor::EcsSceneBridge own;
        const Scene stage = std::make_shared<scene::Scene>("stage");
        own.sync_and_run(stage);
        const Object itself = Io::OpenPrefab(path, stage, &own);
        check(itself && Io::SavePrefab(path, itself, &own) && read_all(path).compare(0, 12, "PREFAB_NAME=") == 0, "edited, it becomes one of today");
        const Object again = Io::LoadPrefab(path, scene, &bridge);
        check(again && house && components(bridge, again) == components(bridge, house) && again->GetComponent<scene::ColliderComponent>(), "and is still the same thing");
    }

    // As dragging an object into the asset browser wrote it, up to 0.9.48 and in 0.9.49.
    for (const char* text : {"PREFAB_NAME=Cart\nPREFAB_VERSION=1\nENTITY_COUNT=2\n\n[ENTITY_0]\nID=7\nNAME=Cart\nACTIVE=1\nTAG=vehicle\n\n"
                             "[ENTITY_1]\nID=8\nPARENT_ID=7\nNAME=Wheel\nACTIVE=1\nTAG=\n\n",
                             "PREFAB_NAME=Cart\nPREFAB_VERSION=2\nENTITY_COUNT=\n\n[ENTITY_x7]\nNAME=Cart\nID=x7\nACTIVE=1\nTAG=vehicle\n\n"
                             "[ENTITY_x8]\nNAME=Wheel\nID=x8\nACTIVE=1\nTAG=\nPARENT_ID=x7\n\n"}) {
        std::ofstream(path) << text;
        const Object cart = Io::LoadPrefab(path, scene, &bridge);
        check(cart && cart->GetTag() == "vehicle" && find_child(cart, "Wheel") && components(bridge, cart).empty(),
              std::string("one without gameplay components, of format ") + (std::string(text).find("VERSION=2") != std::string::npos ? "2" : "1") + ", opens as before");
    }

    std::ofstream(path) << "PREFAB_NAME=Two\nPREFAB_VERSION=2\nENTITY_COUNT=\n\n[ENTITY_x7]\nNAME=One\nID=x7\n\n[ENTITY_x8]\nNAME=Two\nID=x8\n\n";
    std::vector<Object> parts;
    std::string why;
    const size_t before = scene->GetEntities().size();
    const bool placed = Io::LoadPrefab(path, scene, &bridge, &parts, &why) != nullptr;
    check(!placed && !why.empty() && scene->GetEntities().size() == before, "an ability cannot place two things that do not hang together: " + why);
}

// ---------------------------------------------------------------------------
// The files of a project
// ---------------------------------------------------------------------------

void files_of_a_project() {
    std::printf("\nThe files of a project:\n");
    using editor::prefab_file_name;
    check(prefab_file_name("Light #2") == "Light _2" && prefab_file_name("a/b\\c:d") == "a_b_c_d" && prefab_file_name("Guard. ") == "Guard_" &&
              prefab_file_name("W\xC3\xA4chter") == "W\xC3\xA4chter",
          "the name of an object becomes one that a file can have");
    check(prefab_file_name("") == "Prefab" && prefab_file_name("   ") == "Prefab" && prefab_file_name("con") == "con_", "also when there is none, or Windows wants it for itself");

    namespace fs = std::filesystem;
    const fs::path project = fs::temp_directory_path() / "gws_prefab_check_project";
    std::error_code ec;
    fs::remove_all(project, ec);
    check(editor::find_prefabs(project).empty(), "a project without any has none");
    for (const char* file : {"prefabs/Old.prefab", "assets/prefabs/guard.prefab", "assets/prefabs/Archer.prefab", "assets/enemies/big/Orc.prefab",
                             "assets/enemies/Orc.txt", "scenes/Lost.prefab"}) {
        fs::create_directories((project / file).parent_path(), ec);
        std::ofstream(project / file) << "x";
    }
    fs::create_directories(project / "assets" / "folder.prefab", ec);
    std::string all;
    for (const auto& p : editor::find_prefabs(project)) all += p.label + " (" + p.path + ")\n";
    check(all == "Archer (assets/prefabs/Archer.prefab)\nenemies/big/Orc (assets/enemies/big/Orc.prefab)\nguard (assets/prefabs/guard.prefab)\n"
                 "prefabs/Old (prefabs/Old.prefab)\n",
          "From Prefab lists those in assets and in the older folder, by name");
    std::ofstream(project / "assets" / "Archer.prefab") << "x";
    all.clear();
    for (const auto& p : editor::find_prefabs(project)) all += p.label + "\n";
    check(all == "assets/Archer\nassets/prefabs/Archer\nenemies/big/Orc\nguard\nprefabs/Old\n", "two with the same name are told apart by their folders");
    fs::remove_all(project, ec);
}

}  // namespace

// ---------------------------------------------------------------------------
// Enemy types
// ---------------------------------------------------------------------------

// Three of one type, one of them with a speed and a health of its own. A number changed in
// the type's file is the number of the others, and of those in a saved scene.
void enemy_types(const std::string& path) {
    std::printf("\nEnemy types:\n");
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "gws_enemy_types";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "enemies", ec);
    const auto say = [&](const std::string& numbers) {
        std::ofstream(dir / "enemies/et_wolf.enemy") << "enemy et_wolf\n" << numbers << "  attack et_bite\n  range 2\n  tag team.enemy\n  tag et.furry\n  stat Armor 5\nend\n";
    };
    const std::string scene_file = path + ".scene";
    const auto agent = [](const Object& o) -> const scene::NpcAgentComponent& { return *std::as_const(*o).GetNpcAgentComponent(); };
    const auto health = [](editor::EcsSceneBridge& b, const Object& o) {
        const auto* a = part<ecs::AttributeSet>(b, o);
        return a ? a->get("Health", -1.0f) : -1.0f;
    };

    say("  speed 4\n  sight 30\n  health 50\n");
    editor::EcsSceneBridge bridge;
    const Scene scn = std::make_shared<scene::Scene>("wolves");
    std::vector<Object> wolves;
    bridge.sync_and_run(scn);
    bridge.load_gameplay_data(dir.string());
    for (const char* name : {"A", "B", "Own"}) {
        const Object o = wolves.emplace_back(scn->CreateEntity(name));
        o->GetNpcAgentComponent()->enabled = true;
        editor::set_enemy_type(*o->GetNpcAgentComponent(), "et_wolf");
    }
    const scene::NpcAgentComponent before = agent(wolves[2]);
    wolves[2]->GetNpcAgentComponent()->move_speed = 9.0f;
    editor::keep_edited(*wolves[2]->GetNpcAgentComponent(), before);
    bridge.sync_and_run(scn);
    part<ecs::AttributeSet>(bridge, wolves[2], true)->define("Health", 400.0f, 0.0f, 400.0f);
    part<ecs::GameplayTags>(bridge, wolves[2], true)->add("et.old");
    check(agent(wolves[0]).move_speed == 4 && agent(wolves[1]).sight_range == 30 && agent(wolves[2]).sight_range == 30 && agent(wolves[2]).move_speed == 9 &&
              agent(wolves[0]).ability == "et_bite",
          "three objects of a type have its values, one of them a speed of its own");
    const std::string as_text = Io::WriteSettings(*wolves[2]);
    check(as_text.find("NPCAGENT_TYPE=et_wolf\n") != std::string::npos && as_text.find("NPCAGENT.move_speed=9\n") != std::string::npos &&
              as_text.find("NPCAGENT.sight_range") == std::string::npos && Io::WriteSettings(*wolves[0]).find("NPCAGENT.move_speed") == std::string::npos,
          "only what is an object's own is in its text");
    check(Io::SaveScene(scene_file, scn) && bridge.save_gameplay(scn, scene_file + ".gameplay"), "the scene is saved");

    // One number in the file.
    say("  speed 6\n  sight 30\n  health 80\n");
    bridge.load_gameplay_data(dir.string());
    check(agent(wolves[0]).move_speed == 6 && agent(wolves[1]).move_speed == 6 && agent(wolves[2]).move_speed == 9, "its speed changed in the file: it is that of all but the one");
    editor::PlayModeChanges play;
    play.Capture(scn, &bridge);
    check(health(bridge, wolves[0]) == -1, "(their health is not in the scene)");
    bridge.update_gameplay(/*playing=*/true, /*paused=*/false, 0.0f);
    check(health(bridge, wolves[0]) == 80 && health(bridge, wolves[1]) == 80 && health(bridge, wolves[2]) == 400 &&
              part<ecs::AttributeSet>(bridge, wolves[2])->get("Armor") == 5 && part<ecs::GameplayTags>(bridge, wolves[2])->has("et.furry"), "so is its health in Play");
    bool offered = false;
    for (const auto& c : play.Diff(scn, &bridge).changes) offered = offered || c.component == "Attributes" || c.component == "Tags" || c.component == "Mortal";
    check(!offered, "and Stop does not ask whether to keep what the type gave");

    // A scene from the disk, with a file that has changed since.
    {
        editor::EcsSceneBridge other;
        const Scene back = Io::LoadScene(scene_file);
        if (back) other.load_gameplay(back, scene_file + ".gameplay");
        const Object a = back ? back->GetEntityByName("A") : nullptr, own = back ? back->GetEntityByName("Own") : nullptr;
        check(a && own && agent(a).move_speed == 6 && agent(own).move_speed == 9 && agent(own).own == editor::enemy_bit(editor::enemy_value_at("move_speed")),
              "a scene saved before has the new number, too, and the one its own");
        if (back) other.sync_and_run(back);
        say("  speed 7\n  sight 30\n  health 90\n");
        ecs::load_items_dir(dir.string());                // by somebody who does not know of this scene
        if (back) other.sync_and_run(back);
        if (back) other.update_gameplay(true, false, 0.0f);
        check(a && own && agent(a).move_speed == 7 && agent(own).move_speed == 9 && health(other, a) == 90 && health(other, own) == 400, "read anew by anybody, it is there with the next frame");
    }

    // Values that stand in a scene win, whatever they are; an object without a type is written as ever.
    {
        const Object plain = scn->CreateEntity("Plain");
        plain->GetNpcAgentComponent()->enabled = true;
        plain->GetNpcAgentComponent()->sight_range = 12.0f;
        const std::string old = Io::WriteSettings(*plain);
        check(old.find("NPCAGENT_TYPE") == std::string::npos && old.find("NPCAGENT.move_speed=3.5\n") != std::string::npos && old.find("NPCAGENT_TARGET=Player\n") != std::string::npos,
              "without a type every value is in the text, and no word of a type");
        editor::set_enemy_type(*plain->GetNpcAgentComponent(), "et_wolf");
        check(agent(plain).sight_range == 12 && agent(plain).move_speed == 7, "given a type, it keeps what somebody had set, and follows it in the rest");
        editor::drop_own_value(*plain->GetNpcAgentComponent(), editor::enemy_value_at("sight_range"));
        check(agent(plain).sight_range == 30, "until it is told to follow in that, too");
        editor::set_enemy_type(*plain->GetNpcAgentComponent(), "et_gone");
        check(agent(plain).sight_range == 30 && agent(plain).move_speed == 7, "a type that is not there changes nothing");
    }
    // The undo of the editor: lines of the text.
    {
        const Object o = wolves[0];
        const std::string was = Io::WriteSettings(*o);
        const scene::NpcAgentComponent from = agent(o);
        o->GetNpcAgentComponent()->patrol_radius = 2.0f;
        editor::keep_edited(*o->GetNpcAgentComponent(), from);
        const auto step = editor::changed_fields(was, Io::WriteSettings(*o));
        const bool said = Io::ChangeSettings(*o, step, /*after=*/false);
        const bool undone = said && agent(o).patrol_radius == 8 && Io::WriteSettings(*o) == was;
        const bool again = Io::ChangeSettings(*o, step, /*after=*/true);
        check(step.size() == 1 && undone && again && agent(o).patrol_radius == 2 && agent(o).move_speed == 7, "a value of its own is undone and done again");
    }

    // What the asset browser says of a prefab.
    const auto kind = [](const std::string& text) {
        std::istringstream in(text);
        const auto* k = editor::prefab_kind(in);
        return std::string(k ? k->label : "");
    };
    const auto file = [&](const Object& o) { Io::SavePrefab(path, o, &bridge); return kind(read_all(path)); };
    const Object car = scn->CreateEntity("Car"), box = scn->CreateEntity("Box"), door = scn->CreateEntity("Hatch"), lever = scn->CreateEntity("Lever");
    bridge.sync_and_run(scn);
    wolves[1]->SetParent(car);
    part<ecs::Vehicle>(bridge, car, true);
    part<ecs::Interactable>(bridge, door, true)->prompt = "Open the Door";
    part<ecs::Interactable>(bridge, lever, true)->prompt = "Pull";
    const std::string crate = file(box);
    part<ecs::Pickup>(bridge, box, true);
    check(file(wolves[0]) == "Enemy" && file(car) == "Vehicle" && crate.empty() && file(box) == "Pickup" && file(door) == "Door" && file(lever).empty() &&
              kind("NAME=Hero\nSKINNED_PATH=assets/hero.glb\n") == "Character",
          "a prefab is told by its components: enemy, vehicle, pickup, door, character, or just an object");
    {
        editor::PrefabKinds kinds;
        Io::SavePrefab(path, box, &bridge);
        const auto look = [&] { return kinds.of(path, fs::last_write_time(path), fs::file_size(path)); };
        const auto* first = look();
        for (int i = 0; i < 500 && !kinds.news(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        check(!first && look() && std::string(look()->label) == "Pickup" && !kinds.news(), "it is read beside, once, and then known");
    }
    fs::remove_all(dir, ec);
    fs::remove(scene_file, ec);
    fs::remove(scene_file + ".gameplay", ec);
    ecs::load_items_dir(dir.string());
}

// Placed prefabs follow their file: what was changed on a copy stays, everything else is the file's.
void copies_follow() {
    std::printf("\nCopies follow their file:\n");
    namespace fs = std::filesystem;
    const fs::path    dir  = fs::temp_directory_path() / "gws_prefab_copies";
    const std::string file = (dir / "Lamp Post.prefab").string(), scene_file = (dir / "street.scene").string();
    fs::remove_all(dir);
    fs::create_directories(dir);

    const auto shop = std::make_shared<scene::Scene>("workshop");
    editor::EcsSceneBridge shop_bridge;
    const Object post = shop->CreateEntity("Lamp Post"), lamp = shop->CreateEntity("Lamp"), sign = shop->CreateEntity("Sign");
    lamp->SetParent(post);
    sign->SetParent(post);
    post->AddComponent<scene::MeshRendererComponent>()->SetColor({0.5f, 0.5f, 0.5f, 1.0f});
    lamp->GetTransform()->SetLocalPosition({0.0f, 3.0f, 0.0f});
    shop_bridge.sync_and_run(shop);
    const auto save = [&](const std::function<void()>& change) {
        change();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));      // another time on the file
        return Io::SavePrefab(file, post, &shop_bridge);
    };
    check(save([] {}), "the prefab is saved");

    auto street = std::make_shared<scene::Scene>("street");
    editor::EcsSceneBridge bridge;
    bridge.sync_and_run(street);
    editor::PrefabCopies   copies;
    std::vector<Object>    posts;
    for (int i = 0; i < 20; ++i) {
        std::vector<Object> made;
        posts.push_back(Io::LoadPrefab(file, street, &bridge, &made));
        copies.link(made, file);
        posts.back()->GetTransform()->SetLocalPosition({static_cast<float>(i) * 10.0f, 0.0f, 0.0f});
        if (i % 2 == 0) posts.back()->GetComponent<scene::MeshRendererComponent>()->SetColor({static_cast<float>(i) / 20.0f, 0.0f, 1.0f, 1.0f});
    }
    check(copies.own(posts[1], &bridge).empty() && !copies.own(posts[2], &bridge).empty(), "where it stands is no difference, its colour is one");
    check(copies.follow(street, &bridge) == 0, "nothing has changed: nothing is changed");

    const auto child = [](const Object& top, const std::string& name) {
        for (const auto& c : top->GetChildren()) if (c->GetName() == name) return c;
        return Object{};
    };
    Object flag;
    check(save([&] {
        post->GetTransform()->SetLocalScale({1.0f, 2.0f, 1.0f});
        post->GetComponent<scene::MeshRendererComponent>()->SetColor({0.0f, 1.0f, 0.0f, 1.0f});
        lamp->GetTransform()->SetLocalPosition({0.0f, 4.0f, 0.0f});
        lamp->AddComponent<scene::ColliderComponent>();
        shop->RemoveEntities({sign});
        flag = shop->CreateEntity("Flag");
        flag->SetParent(post);
        shop_bridge.sync_and_run(shop);
    }), "the prefab is changed");
    check(copies.look() && copies.follow(street, &bridge) > 0, "the copies are told");
    bool same = true, own = true;
    for (int i = 0; i < 20; ++i) {
        const Object& p = posts[i];
        const auto    l = child(p, "Lamp");
        same = same && near(p->GetTransform()->GetLocalScale().y, 2.0f) && near(p->GetTransform()->GetLocalPosition().x, static_cast<float>(i) * 10.0f) &&
               l && near(l->GetTransform()->GetLocalPosition().y, 4.0f) && l->GetComponent<scene::ColliderComponent>() && !child(p, "Sign") && child(p, "Flag");
        const auto colour = p->GetComponent<scene::MeshRendererComponent>()->GetColor();
        own = own && (i % 2 ? near(colour.y, 1.0f) && near(colour.z, 0.0f) : near(colour.z, 1.0f) && near(colour.x, static_cast<float>(i) / 20.0f));
    }
    check(same, "20 copies have the new size, the moved lamp with its collider, the flag, and no sign");
    check(own, "and those with a colour of their own have kept it");

    // The scene is closed, the prefab changes, the scene is opened.
    street->RemoveEntities({child(posts[3], "Flag")});
    child(posts[4], "Lamp")->GetTransform()->SetLocalPosition({0.0f, 4.0f, 7.0f});
    for (const auto& o : street->GetEntities()) copies.note(o, &bridge);
    check(Io::SaveScene(scene_file, street), "the scene is saved");
    check(save([&] { lamp->GetTransform()->SetLocalPosition({0.0f, 5.0f, 0.0f}); }), "the prefab is changed while it is closed");
    street = Io::LoadScene(scene_file);
    editor::EcsSceneBridge again_bridge;
    editor::PrefabCopies   again;
    check(street && again.follow(street, &again_bridge) > 0, "opened, the scene follows");
    int lamps = 0, flags = 0, moved = 0;
    for (const auto& o : street->GetEntities()) {
        const auto at = o->GetTransform()->GetLocalPosition();
        if (o->GetName() == "Lamp" && near(at.y, 5.0f)) { ++lamps; moved += near(at.z, 7.0f); }
        flags += o->GetName() == "Flag";
    }
    check(lamps == 20 && moved == 1, "every lamp is as high as in the file, and the one that was pulled forward still is");
    check(flags == 19, "a flag that was taken down does not come back (" + std::to_string(flags) + ")");

    // Reset, and what is different is written into the file.
    Object two;
    for (const auto& o : street->GetEntities()) if (o->GetName() == "Lamp Post" && near(o->GetTransform()->GetLocalPosition().x, 20.0f)) two = o;
    std::string why;
    check(two && again.apply(two, {}, &again_bridge, &why), "the blue of one copy is applied to the prefab" + (why.empty() ? "" : ": " + why));
    again.look();
    again.follow(street, &again_bridge);
    int blue = 0;
    for (const auto& o : street->GetEntities())
        if (o->GetName() == "Lamp Post" && near(o->GetComponent<scene::MeshRendererComponent>()->GetColor().z, 1.0f)) ++blue;
    check(blue == 20 && again.own(two, &again_bridge).empty(), "all are blue now, and the one it came from is as the file says");
    fs::remove_all(dir);
}

int main() {
    std::printf("=== prefab_check ===\n\n");

    const std::string path =
        (std::filesystem::temp_directory_path() / "gws_prefab_check.prefab").string();

    // ---- build a subtree worth saving --------------------------------------
    {
        auto scn = std::make_shared<scene::Scene>("source");

        // A parent OUTSIDE the subtree. The prefab root is parented to it, so
        // the writer has something real to wrongly emit.
        auto outsider = scn->CreateEntity("Outsider");

        auto root = scn->CreateEntity("Cart");
        root->SetParent(outsider);
        root->SetTag("vehicle");
        root->GetTransform()->SetLocalPosition({4.0f, 0.5f, -3.0f});
        root->GetTransform()->SetLocalScale({2.0f, 2.0f, 2.0f});

        auto wheel = scn->CreateEntity("Wheel");
        wheel->SetParent(root);
        wheel->GetTransform()->SetLocalPosition({0.75f, -0.25f, 0.0f});
        wheel->SetActive(false);   // non-default, and easy to drop silently

        auto lamp = scn->CreateEntity("Lamp");
        lamp->SetParent(root);
        lamp->GetTransform()->SetLocalPosition({0.0f, 1.5f, 0.0f});

        // A grandchild: a writer that walks only one level down loses this and
        // still produces a plausible-looking prefab.
        auto flame = scn->CreateEntity("Flame");
        flame->SetParent(lamp);
        flame->GetTransform()->SetLocalPosition({0.0f, 0.2f, 0.0f});
        auto* pec = flame->GetParticleEmitterComponent();
        if (pec) {
            pec->enabled       = true;
            pec->spawn_rate    = 37.5f;
            pec->max_particles = 512;
            pec->rate_scale    = 0.25f;
        }

        check(editor::SceneSerializer::SavePrefab(path, root, nullptr), "SavePrefab reports success");
        check(std::filesystem::exists(path), "the prefab file exists");
    }

    // ---- what got written --------------------------------------------------
    {
        const std::string text = read_all(path);
        check(text.find("PREFAB_NAME=Cart") != std::string::npos,
              "the header names the root");
        size_t objects = 0;
        for (size_t at = text.find("[ENTITY_x"); at != std::string::npos; at = text.find("[ENTITY_x", at + 1)) ++objects;
        check(objects == 4, "four entities written -- root, two children and the grandchild");
        check(text.find("Outsider") == std::string::npos,
              "the entity OUTSIDE the subtree is not written");

        // The root's own PARENT_ID must be absent. Present, it would resolve to
        // nothing on load today and to a stranger the day that id exists.
        size_t parents = 0;
        for (size_t at = text.find("PARENT_ID="); at != std::string::npos;
             at = text.find("PARENT_ID=", at + 1))
            ++parents;
        check(parents == 3,
              "exactly three PARENT_ID lines -- the root's is suppressed, the children keep theirs");
    }

    // ---- instantiate into a DIFFERENT scene ---------------------------------
    {
        auto target = std::make_shared<scene::Scene>("target");
        auto decoy  = target->CreateEntity("Decoy");   // occupies an id first
        (void)decoy;

        auto root = editor::SceneSerializer::LoadPrefab(path, target, nullptr);
        check(root != nullptr, "LoadPrefab returns a root");
        if (!root) { std::printf("\n%d/%d checks passed\nFAILED\n", g_pass, g_pass + g_fail); return 1; }

        check(root->GetName() == "Cart", "the root is the entity that was saved");
        check(root->GetParent() == nullptr,
              "and it lands at the scene root, not parented to a stale id");
        check(root->GetTag() == "vehicle", "the root's tag survives");

        auto* rt = root->GetTransform();
        check(rt && near(rt->GetLocalPosition().x, 4.0f) &&
              near(rt->GetLocalPosition().y, 0.5f) && near(rt->GetLocalPosition().z, -3.0f),
              "the root's local position survives");
        check(rt && near(rt->GetLocalScale().x, 2.0f), "the root's scale survives");

        check(root->GetChildren().size() == 2, "both children are attached to the root");

        auto wheel = find_child(root, "Wheel");
        check(wheel != nullptr, "the first child is present by name");
        check(wheel && !wheel->IsActive(),
              "an INACTIVE child stays inactive -- the default is active, so this proves a write");
        check(wheel && near(wheel->GetTransform()->GetLocalPosition().x, 0.75f),
              "the child's local position survives");

        auto lamp = find_child(root, "Lamp");
        check(lamp != nullptr, "the second child is present");
        check(lamp && lamp->GetChildren().size() == 1,
              "the GRANDCHILD is present -- the walk is recursive, not one level deep");

        auto flame = lamp ? find_child(lamp, "Flame") : nullptr;
        check(flame != nullptr, "the grandchild is the right entity");
        auto* pec = flame ? flame->GetParticleEmitterComponent() : nullptr;
        check(pec != nullptr, "the grandchild kept its component");
        check(pec && pec->enabled, "the emitter is still enabled -- the default is OFF");
        check(pec && near(pec->spawn_rate, 37.5f),  "component field: spawn_rate");
        check(pec && pec->max_particles == 512u,    "component field: max_particles");
        check(pec && near(pec->rate_scale, 0.25f),  "component field: rate_scale");

        // Fresh ids. The saved root id must not have been forced onto anything.
        std::set<uint32_t> ids;
        bool unique = true;
        for (const auto& e : target->GetEntities())
            if (e && !ids.insert(e->GetId()).second) unique = false;
        check(unique, "every entity in the target scene has a distinct id");

        // Instantiate a SECOND copy: the case where reusing saved ids breaks.
        auto root2 = editor::SceneSerializer::LoadPrefab(path, target, nullptr);
        check(root2 != nullptr, "the prefab instantiates a second time");
        check(root2 && root2.get() != root.get(), "and produces a different entity");
        check(root2 && root2->GetChildren().size() == 2, "the second copy has its children too");

        ids.clear();
        unique = true;
        for (const auto& e : target->GetEntities())
            if (e && !ids.insert(e->GetId()).second) unique = false;
        check(unique, "two copies of one prefab do not collide on ids");
        check(root2 && root2->GetChildren()[0]->GetParent().get() == root2.get(),
              "the second copy's children point at the SECOND root, not the first");
    }

    // ---- the prefab itself, opened to be edited --------------------------------
    {
        std::string text = read_all(path);
        auto target = std::make_shared<scene::Scene>("copy");
        auto copy = editor::SceneSerializer::LoadPrefab(path, target, nullptr);
        check(copy && copy->GetPermanentId() == 0 && copy->GetChildren()[0]->GetPermanentId() == 0,
              "a placed one has no permanent ID yet: it gets its own when the scene is saved");

        // A line of a newer editor in its header and in an object.
        text.insert(text.find("ENTITY_COUNT="), "VARIANT_OF=wagon.prefab\n");
        text.insert(text.find("\n\n", text.find("NAME=Lamp")) + 1, "HINGE=left\n");
        std::ofstream(path) << text;
        auto stage = std::make_shared<scene::Scene>("stage");
        auto itself = editor::SceneSerializer::OpenPrefab(path, stage, nullptr);
        check(itself && itself->GetPermanentId() != 0, "opened to be edited, its objects keep the IDs of the file");
        check(itself && editor::SceneSerializer::SavePrefab(path, itself, nullptr) && read_all(path) == text,
              "so saving it gives the same file, with what a newer editor has put into it");

        std::string newer = text;
        newer.replace(newer.find("PREFAB_VERSION=2"), 16, "PREFAB_VERSION=4");
        std::ofstream(path) << newer;
        std::string why, why_not;
        check(!editor::SceneSerializer::OpenPrefab(path, stage, nullptr, &why) && why.find("newer version") != std::string::npos, "one of a newer format is not opened: " + why);
        check(!editor::SceneSerializer::SavePrefab(path, itself, nullptr, &why_not) && why_not.find("newer version") != std::string::npos && read_all(path) == newer, "nor saved over: " + why_not);
        std::ofstream(path) << text;
    }

    // ---- failure paths ------------------------------------------------------
    {
        auto scn = std::make_shared<scene::Scene>("fail");
        check(!editor::SceneSerializer::SavePrefab(path, nullptr, nullptr),
              "saving a null entity fails rather than writing an empty file");
        check(editor::SceneSerializer::LoadPrefab(
                  (std::filesystem::temp_directory_path() / "gws_no_such.prefab").string(), scn, nullptr)
                  == nullptr,
              "loading a missing prefab returns null");
        check(editor::SceneSerializer::LoadPrefab(path, nullptr, nullptr) == nullptr,
              "loading into a null scene returns null");
    }

    // ---- a single entity with no children -----------------------------------
    {
        auto scn = std::make_shared<scene::Scene>("solo");
        auto lone = scn->CreateEntity("Lone");
        lone->GetTransform()->SetLocalPosition({1.0f, 2.0f, 3.0f});
        const std::string solo =
            (std::filesystem::temp_directory_path() / "gws_prefab_solo.prefab").string();
        check(editor::SceneSerializer::SavePrefab(solo, lone, nullptr), "a childless entity saves");

        auto target = std::make_shared<scene::Scene>("solo_target");
        auto got = editor::SceneSerializer::LoadPrefab(solo, target, nullptr);
        check(got != nullptr && got->GetName() == "Lone", "and instantiates");
        check(got && got->GetChildren().empty(), "with no children invented");
        check(got && near(got->GetTransform()->GetLocalPosition().y, 2.0f),
              "and its transform intact");
        std::error_code ec;
        std::filesystem::remove(solo, ec);
    }

    gameplay(path);
    older_files(path);
    files_of_a_project();
    enemy_types(path);
    copies_follow();

    std::error_code ec;
    std::filesystem::remove(path, ec);

    std::printf("\n%d/%d checks passed\n", g_pass, g_pass + g_fail);
    if (g_fail) { std::printf("FAILED\n"); return 1; }
    std::printf("OK\n");
    return 0;
}
