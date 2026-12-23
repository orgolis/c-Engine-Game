// ============================================================================
// playchanges_check — play mode must not eat your tuning pass.
//
// Verifies editor/src/play_mode_changes.cpp headless: no GPU, no window, no
// ImGui. The module was written so this is possible — the diff is pure state
// comparison over the scene and the authorable-component registry, and the UI
// only renders what it returns.
//
// What is actually being defended here is a SAFETY property as much as a
// feature. Play mode writes to live state; the whole design rests on "the
// authored scene is untouched unless a row is explicitly ticked". A regression
// that flips the default the other way would silently corrupt scenes during
// ordinary play-testing, and would be very hard to notice by hand. So the
// keep == false path is tested as carefully as the keep == true path.
//
// The other half of it is Stop: what Play switched off, destroyed, killed or put
// on an object must leave the scene's gameplay components exactly as they were
// before Play. Section 10 does what BeginPlayMode and EndPlayMode in main.cpp do.
// Section 11 is about the objects themselves (scene_snapshot.h): what was
// destroyed, made, moved, hidden, recoloured or put under another object.
// ============================================================================
#include "play_mode_changes.h"
#include "ecs_bridge.h"

#include "scene.h"
#include "scene_snapshot.h"
#include "entity.h"
#include "mesh_renderer_component.h"
#include "transform.h"

#include "ecs/world.h"
#include "ecs/components.h"
#include "ecs/authorable_components.h"
#include "ecs/gameplay_abilities.h"
#include "ecs/gameplay_ability_cast.h"
#include "ecs/gameplay_attributes.h"
#include "ecs/gameplay_effects.h"
#include "ecs/gameplay_inventory.h"
#include "ecs/gameplay_life.h"
#include "ecs/gameplay_movement.h"
#include "ecs/gameplay_status.h"
#include "ecs/gameplay_tags.h"
#include "ecs/gameplay_weapons.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <cstdint>
#include <utility>
#include <vector>

using namespace schizo;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

// Find one change row by entity name + component, or null.
const editor::PlayChange* find(const editor::PlayChangeReport& r,
                               const std::string& entity, const std::string& comp) {
    for (const auto& c : r.changes)
        if (c.entity_name == entity && c.component == comp) return &c;
    return nullptr;
}

ecs::Health* health_of(editor::EcsSceneBridge& bridge, scene::Entity* e) {
    const uint32_t id = bridge.ecs_entity_id(e->GetTransform());
    if (id == editor::kNoEcsEntity) return nullptr;
    return bridge.world().try_get<ecs::Health>(static_cast<ecs::Entity>(id));
}

using Object = std::shared_ptr<scene::Entity>;

// A component of `e`, switched off or not; null when it has none.
template <typename T>
T* component(editor::EcsSceneBridge& b, const Object& e) {
    const auto at = b.components_of(*e);
    return at ? at.world->try_get<T>(static_cast<ecs::Entity>(at.entity)) : nullptr;
}
template <typename T>
T& give(editor::EcsSceneBridge& b, const Object& e, T value = T{}) {
    const auto at = b.components_of(*e, true);
    return at.world->add<T>(static_cast<ecs::Entity>(at.entity), std::move(value));
}
// The names of everything `e` has, in the registry's order.
std::string names(editor::EcsSceneBridge& b, const Object& e) {
    std::string s;
    if (const auto at = b.components_of(*e))
        for (const auto& ct : ecs::authorable_components())
            if (ct.has(*at.world, static_cast<ecs::Entity>(at.entity))) s += (s.empty() ? "" : ", ") + std::string(ct.name);
    return s.empty() ? "nothing" : s;
}
float attribute(editor::EcsSceneBridge& b, const Object& e, const char* name) {
    const auto* a = component<ecs::AttributeSet>(b, e);
    return a ? a->get(name) : -1.0f;
}
// +5 Speed for a second, taken back when it ends.
ecs::GameplayEffect haste() {
    ecs::GameplayEffect fx;
    fx.name = "Haste";
    fx.duration_type = ecs::EffectDurationType::Duration;
    fx.duration = 1.0f;
    fx.revert_on_end = true;
    fx.modifiers.push_back({"Speed", ecs::EffectOp::Add, 5.0f});
    return fx;
}

}  // namespace

int main() {
    std::printf("=== playchanges_check ===\n\n");

    auto scn = std::make_shared<scene::Scene>("test");
    auto a   = scn->CreateEntity("Boss");
    auto b   = scn->CreateEntity("Crate");
    a->GetTransform()->SetLocalPosition({0.0f, 0.0f, 0.0f});
    b->GetTransform()->SetLocalPosition({5.0f, 0.0f, 0.0f});

    editor::EcsSceneBridge bridge;
    bridge.sync_and_run(scn);                    // creates the ECS entities

    // Give the boss a Health component to tune, as a game would.
    {
        const uint32_t id = bridge.ecs_entity_id(a->GetTransform());
        if (id == editor::kNoEcsEntity) {
            std::printf("  FAIL bridge did not map the entity — cannot continue\n");
            return 1;
        }
        bridge.world().add<ecs::Health>(static_cast<ecs::Entity>(id), ecs::Health{});
        auto* h = health_of(bridge, a.get());
        h->current = 100.0f;
        h->max     = 100.0f;
    }

    // ---- 1. a quiet play session reports nothing ---------------------------
    // The most important negative: if an idle play session produced rows, the
    // dialog would appear constantly and be trained away as noise.
    {
        editor::PlayModeChanges pc;
        pc.Capture(scn, &bridge);
        const auto r = pc.Diff(scn, &bridge);
        check(r.empty(), "no changes -> empty report");
        check(r.changes.empty(), "no spurious rows from an unchanged scene");
    }

    // ---- 2. transform edits are detected -----------------------------------
    {
        editor::PlayModeChanges pc;
        pc.Capture(scn, &bridge);
        b->GetTransform()->SetLocalPosition({5.0f, 3.5f, 0.0f});    // play moved it

        const auto r = pc.Diff(scn, &bridge);
        const auto* row = find(r, "Crate", "Transform");
        check(row != nullptr, "moved entity produces a Transform row");
        check(row && row->summary.find("moved") != std::string::npos,
              "transform summary says what happened");
        check(row && !row->keep, "rows default to keep == false (discard is the default)");
        check(find(r, "Boss", "Transform") == nullptr,
              "untouched entity produces no row");

        b->GetTransform()->SetLocalPosition({5.0f, 0.0f, 0.0f});    // restore
    }

    // ---- 3. component values are diffed field by field ---------------------
    {
        editor::PlayModeChanges pc;
        pc.Capture(scn, &bridge);
        health_of(bridge, a.get())->current = 42.0f;                 // tuned in play

        const auto r = pc.Diff(scn, &bridge);
        const auto* row = find(r, "Boss", "Health");
        check(row != nullptr, "changed component produces a row");
        check(row && row->summary.find("current") != std::string::npos,
              "summary names the field that changed");
        check(row && row->summary.find("100") != std::string::npos &&
                     row->summary.find("42")  != std::string::npos,
              "summary shows before -> after values");
    }

    // ---- 4. THE SAFETY PROPERTY: unticked rows change nothing ---------------
    {
        editor::PlayModeChanges pc;
        pc.Capture(scn, &bridge);
        health_of(bridge, a.get())->current = 7.0f;
        b->GetTransform()->SetLocalPosition({99.0f, 0.0f, 0.0f});
        auto r = pc.Diff(scn, &bridge);

        // Simulate the restore StopPlayback performs, then apply with nothing ticked.
        health_of(bridge, a.get())->current = 42.0f;
        b->GetTransform()->SetLocalPosition({5.0f, 0.0f, 0.0f});

        const size_t n = editor::PlayModeChanges::Apply(r.changes, scn, &bridge);
        check(n == 0, "Apply with no rows ticked applies nothing");
        check(std::fabs(health_of(bridge, a.get())->current - 42.0f) < 1e-4f,
              "unticked component keeps its authored value");
        check(std::fabs(b->GetTransform()->GetLocalPosition().x - 5.0f) < 1e-4f,
              "unticked transform keeps its authored value");
    }

    // ---- 5. ticked rows are applied ----------------------------------------
    {
        editor::PlayModeChanges pc;
        pc.Capture(scn, &bridge);
        health_of(bridge, a.get())->current = 63.0f;
        b->GetTransform()->SetLocalPosition({1.0f, 2.0f, 3.0f});
        auto r = pc.Diff(scn, &bridge);

        health_of(bridge, a.get())->current = 42.0f;                 // the restore
        b->GetTransform()->SetLocalPosition({5.0f, 0.0f, 0.0f});

        for (auto& c : r.changes) c.keep = true;
        const size_t n = editor::PlayModeChanges::Apply(r.changes, scn, &bridge);
        check(n == r.changes.size(), "Apply reports every ticked row");
        check(std::fabs(health_of(bridge, a.get())->current - 63.0f) < 1e-4f,
              "kept component value survives into the authored scene");
        const auto p = b->GetTransform()->GetLocalPosition();
        check(std::fabs(p.x - 1.0f) < 1e-4f && std::fabs(p.y - 2.0f) < 1e-4f,
              "kept transform survives into the authored scene");
    }

    // ---- 6. selective keep: one row in, one row out ------------------------
    // The reason the feature exists at all — an all-or-nothing keep would be no
    // better than the all-or-nothing discard it replaces.
    {
        editor::PlayModeChanges pc;
        pc.Capture(scn, &bridge);
        health_of(bridge, a.get())->current = 11.0f;
        b->GetTransform()->SetLocalPosition({8.0f, 8.0f, 8.0f});
        auto r = pc.Diff(scn, &bridge);

        health_of(bridge, a.get())->current = 63.0f;                 // the restore
        b->GetTransform()->SetLocalPosition({1.0f, 2.0f, 3.0f});

        for (auto& c : r.changes) c.keep = (c.component == "Health");
        editor::PlayModeChanges::Apply(r.changes, scn, &bridge);
        check(std::fabs(health_of(bridge, a.get())->current - 11.0f) < 1e-4f,
              "ticked row applied");
        check(std::fabs(b->GetTransform()->GetLocalPosition().x - 1.0f) < 1e-4f,
              "unticked row in the same batch NOT applied");
    }

    // ---- 7. components added / removed during play -------------------------
    {
        editor::PlayModeChanges pc;
        pc.Capture(scn, &bridge);
        const uint32_t bid = bridge.ecs_entity_id(b->GetTransform());
        bridge.world().add<ecs::Health>(static_cast<ecs::Entity>(bid), ecs::Health{});

        const auto r = pc.Diff(scn, &bridge);
        const auto* row = find(r, "Crate", "Health");
        check(row != nullptr, "component added during play is reported");
        check(row && row->summary.find("added") != std::string::npos,
              "added component says so");
    }
    {
        editor::PlayModeChanges pc;
        pc.Capture(scn, &bridge);                                    // Crate now HAS Health
        const uint32_t bid = bridge.ecs_entity_id(b->GetTransform());
        bridge.world().remove<ecs::Health>(static_cast<ecs::Entity>(bid));

        const auto r = pc.Diff(scn, &bridge);
        const auto* row = find(r, "Crate", "Health");
        check(row != nullptr, "component removed during play is reported");
        check(row && row->bytes.empty(), "removal row carries no payload");
    }

    // ---- 8. structural changes are counted, not silently dropped ------------
    // These cannot be applied as value edits. The contract is that they are
    // surfaced anyway, so the developer is never told "nothing changed" when
    // something did.
    {
        editor::PlayModeChanges pc;
        pc.Capture(scn, &bridge);
        auto spawned = scn->CreateEntity("Projectile");             // play spawned it
        (void)spawned;

        const auto r = pc.Diff(scn, &bridge);
        check(r.entities_spawned == 1, "entity spawned during play is counted");
        check(!r.empty(), "a spawn-only session still reports as non-empty");
        check(find(r, "Projectile", "Transform") == nullptr,
              "spawned entity is not offered as a keepable value row");
    }

    // ---- 9. no baseline -> no report ---------------------------------------
    // Diffing without Capture must be inert rather than treating everything as
    // new, which would offer to overwrite the whole scene.
    {
        editor::PlayModeChanges pc;
        const auto r = pc.Diff(scn, &bridge);
        check(r.empty(), "Diff without Capture returns an empty report");
        check(!pc.has_baseline(), "has_baseline() is false before Capture");
    }

    // ---- 10. Stop gives back exactly what was there before Play -------------
    std::printf("\nStop:\n");
    {
        const std::string snapshot = (std::filesystem::temp_directory_path() / "gws_playchanges_check.gameplay").string();
        auto s = std::make_shared<scene::Scene>("stop");
        editor::EcsSceneBridge br;
        ecs::GameplayEventBus& bus = br.events();
        auto make = [&](const char* name) { return s->CreateEntity(name); };
        auto id_of = [&](const Object& o) { return static_cast<ecs::Entity>(br.ecs_entity_id(o->GetTransform())); };
        auto first = make("First"), enemy = make("Enemy"), resting = make("Resting"), hasty = make("Hasty"),
             runner = make("Runner"), dummy = make("Dummy"), plain = make("Plain"), last = make("Last");
        br.sync_and_run(s);

        ecs::AttributeSet body; body.define("Health", 100.0f, 0.0f, 100.0f); body.define("Speed", 10.0f, 0.0f, 100.0f);
        give<ecs::Health>(br, first).current = 1.0f;
        give(br, enemy, body);                                       // no Tags of its own: death gives it some
        give<ecs::Mortal>(br, enemy).corpse_time = 0.0f;
        give<ecs::Health>(br, resting).current = 55.0f;
        give(br, hasty, body);
        give(br, runner, body);
        ecs::Ability dash; dash.name = "Dash";
        give<ecs::AbilitySet>(br, dummy).abilities.push_back({dash, 0.0f});
        give(br, dummy, body);
        give<ecs::Inventory>(br, last).max_slots = 6;
        resting->SetActive(false);                                   // switched off by whoever built the scene
        br.sync_and_run(s);
        auto all = [&] {
            std::string t;
            for (const auto& o : {first, enemy, resting, hasty, runner, dummy, plain, last}) t += o->GetName() + ": " + names(br, o) + "\n";
            return t;
        };
        const std::string before = all();

        // Play begins.
        editor::PlayModeChanges pc;
        pc.Capture(s, &br);
        scene::SceneSnapshot objects;
        objects.take(s);
        check(br.save_gameplay(s, snapshot, /*for_play=*/true), "Play notes what is there");

        // The enemy dies and is hidden; two get a one-second bonus, and one of them is hidden before it ends.
        component<ecs::AttributeSet>(br, enemy)->set("Health", 0.0f);
        ecs::Rng rng(1);
        std::vector<ecs::LifeEvent> life;
        for (int i = 0; i < 3; ++i) ecs::tick_life(br.world(), 0.1f, &bus, rng, life);
        check(std::any_of(life.begin(), life.end(), [](const auto& e) { return e.kind == ecs::LifeEvent::Kind::Removed; }) &&
              component<ecs::GameplayTags>(br, enemy) && component<ecs::GameplayTags>(br, enemy)->has("state.dead"), "(an enemy died in it)");
        enemy->SetActive(false);
        for (const auto& o : {hasty, runner}) ecs::apply_effect(br.world(), id_of(o), haste());
        ecs::StatusDef slow; slow.id = "slow"; slow.duration = 1.0f; slow.mods.push_back({"Speed", -3.0f});
        ecs::register_status_def(slow);
        for (const auto& o : {hasty, runner}) ecs::apply_status(br.world(), id_of(o), "slow", 1);
        check(attribute(br, hasty, "Speed") == 12.0f && attribute(br, runner, "Speed") == 12.0f, "(two are faster and slowed for a second)");
        hasty->SetActive(false);
        // One lays a fire that burns for half a minute, where everybody stands, and has a streak of hits.
        ecs::AbilityDef fire; fire.id = "fire"; fire.damage = 10.0f; fire.radius = 5.0f; fire.zone_time = 30.0f; fire.zone_period = 0.5f;
        ecs::register_ability_def(fire);
        give<ecs::AbilityZones>(br, runner).zones.push_back({"fire", glm::vec3(0.0f), 30.0f, 0.0f});
        give<ecs::GearMemory>(br, runner).windows["streak"].count = 3;
        give<ecs::Movement>(br, plain);                              // a component is added to one that had none
        resting->SetActive(true);                                    // one that was off is switched on
        br.sync_and_run(s);

        // What the "keep changes" list says about it.
        auto report = pc.Diff(s, &br);
        const auto lists = [&](const char* object, const char* comp) { return find(report, object, comp) != nullptr; };
        check(!lists("Resting", "Health"), "switched on in Play is not \"added during play\"");
        check(!lists("Enemy", "Attributes") && !lists("Enemy", "Tags"), "a hidden body is not offered as a change to keep");
        check(lists("Plain", "Movement") && lists("Runner", "Attributes"), "real changes are");

        // A script destroys the first object: every one after it moves up in the list.
        s->RemoveEntity(first);
        br.sync_and_run(s);

        // Stop: the objects are put back, then their components.
        const auto changed = objects.put_back();
        check(changed.destroyed == 1 && s->GetEntities().front() == first && enemy->IsActive() && hasty->IsActive() && !resting->IsActive(),
              "what a script destroyed is back in its place, what was hidden is shown, what was off is off");
        check(br.load_gameplay(s, snapshot), "Stop puts the components back");
        const std::string after = all();
        check(after == before, "each object has its own components again, no more and no less");
        if (after != before) std::printf("before:\n%safter:\n%s", before.c_str(), after.c_str());
        check(component<ecs::Health>(br, first) && component<ecs::Health>(br, first)->current == 1.0f, "the destroyed object has its Health again");
        check(attribute(br, enemy, "Health") == 100.0f && !component<ecs::Mortal>(br, enemy)->dead, "the enemy lives");
        check(component<ecs::Health>(br, resting) && component<ecs::Health>(br, resting)->current == 55.0f, "the object that was off still has its Health");
        check(component<ecs::Inventory>(br, last) && component<ecs::Inventory>(br, last)->max_slots == 6, "the last one its own Inventory, not its neighbour's");
        check(component<ecs::AbilitySet>(br, dummy) && component<ecs::AbilitySet>(br, dummy)->abilities.size() == 1, "the test dummy its ability");

        // The next Play: nothing of the last one is left running.
        for (int i = 0; i < 120; ++i) br.tick_gameplay(1.0f / 60.0f);
        check(attribute(br, hasty, "Speed") == 10.0f && attribute(br, runner, "Speed") == 10.0f,
              "two seconds into the next Play the speeds are the scene's (" + std::to_string(attribute(br, hasty, "Speed")) + ", " +
              std::to_string(attribute(br, runner, "Speed")) + ")");
        check(attribute(br, enemy, "Health") == 100.0f && attribute(br, hasty, "Health") == 100.0f,
              "the fire of the last Play hurts nobody (" + std::to_string(attribute(br, enemy, "Health")) + ")");
        check(!component<ecs::GearMemory>(br, runner), "and the streak of hits starts afresh");

        // Keeping a change, and undoing that, on an object that is switched off meanwhile.
        for (auto& c : report.changes) c.keep = c.entity_name == "Plain" && c.component == "Movement";
        plain->SetActive(false);
        br.sync_and_run(s);
        const auto undo = editor::PlayModeChanges::SnapshotCurrent(report.changes, s, &br);
        check(editor::PlayModeChanges::Apply(report.changes, s, &br) == 1 && component<ecs::Movement>(br, plain), "a kept change reaches a switched-off object");
        editor::PlayModeChanges::Apply(undo, s, &br);
        check(!component<ecs::Movement>(br, plain), "and so does undoing it");
        std::error_code ec;
        std::filesystem::remove(snapshot, ec);
    }

    // ---- 11. ... and the objects themselves ---------------------------------
    std::printf("\nStop, the objects themselves:\n");
    {
        auto s = std::make_shared<scene::Scene>("objects");
        const auto make = [&](const char* name, const Object& parent = nullptr) {
            auto o = s->CreateEntity(name);
            if (parent) o->SetParent(parent);
            o->GetTransform()->SetLocalPosition({0.1f * static_cast<float>(o->GetId()), 2.0f, 1.0f / 3.0f});
            o->GetTransform()->SetLocalRotation(glm::angleAxis(0.7f, glm::normalize(glm::vec3(1.0f, 2.0f, 3.0f))));
            return o;
        };
        auto player = make("Player"), camera = make("PlayerCamera", player), gun = make("Gun", camera), crate = make("Crate"),
             lid = make("Lid", crate), lock = make("Lock", lid), off = make("Off"), off_child = make("OffChild", off), lamp = make("Lamp"),
             first_child = make("FirstChild", player);
        off->SetActive(false);
        lid->SetActive(false);                                       // off by itself, under a crate that is on
        lamp->AddComponent<scene::MeshRendererComponent>(scene::MeshType::Cube, glm::vec4(0.9f, 0.1f, 0.2f, 1.0f));
        lamp->GetComponent<scene::MeshRendererComponent>()->SetEmissive({0.0f, 0.5f, 1.0f});
        lamp->GetComponent<scene::MeshRendererComponent>()->SetEmissiveIntensity(3.0f);
        player->GetSkinnedMeshComponent()->gltf_path = "hero.glb";
        player->GetSkinnedMeshComponent()->drive_from_gameplay = true;
        // Everything the snapshot answers for, to the last bit.
        const auto text = [&] {
            std::string t;
            char b[256];
            for (const auto& o : s->GetEntities()) {
                const auto* tf = o->GetTransform();
                const glm::vec3 p = tf->GetLocalPosition(), c = tf->GetLocalScale();
                const glm::quat r = tf->GetLocalRotation();
                std::snprintf(b, sizeof b, " %a %a %a, %a %a %a %a, %a %a %a", p.x, p.y, p.z, r.w, r.x, r.y, r.z, c.x, c.y, c.z);
                t += o->GetName() + (o->IsActive() ? " on" : " off") + b + ", under " + (o->GetParent() ? o->GetParent()->GetName() : "-") + ", over";
                for (const auto& k : o->GetChildren()) t += " " + k->GetName();
                if (const auto m = o->GetComponent<scene::MeshRendererComponent>()) {
                    std::snprintf(b, sizeof b, ", colour %a %a %a, glow %a %a %a x %a", m->GetColor().r, m->GetColor().g, m->GetColor().b,
                                  m->GetEmissive().r, m->GetEmissive().g, m->GetEmissive().b, m->GetEmissiveIntensity());
                    t += b;
                }
                const auto* k = std::as_const(*o).GetSkinnedMeshComponent();
                if (k->active()) t += ", clip " + std::to_string(k->clip_index) + (k->drive_from_gameplay ? " by what it does" : " by hand");
                t += "\n";
            }
            return t;
        };
        const std::string before = text();
        const auto same = [&](const char* what) {
            const std::string now = text();
            check(now == before, what);
            if (now != before) std::printf("before:\n%snow:\n%s", before.c_str(), now.c_str());
        };

        scene::SceneSnapshot snap;
        snap.take(s);
        auto none = snap.put_back();
        check(none.made == 0 && none.destroyed == 0, "Stop right after Play finds nothing to do");
        same("and changes nothing");

        // One after the other what a game does.
        crate->GetTransform()->SetLocalPosition({50.0f, 0.0f, 0.0f});
        crate->GetTransform()->SetLocalScale({2.0f, 2.0f, 2.0f});
        s->RemoveEntity(crate);                                      // moved, then destroyed
        auto put = snap.put_back();
        check(put.made == 0 && put.destroyed == 3 && s->GetEntityById(crate->GetId()) == crate && s->GetEntityById(lock->GetId()) == lock,
              "an object that was moved and then destroyed is back, with what is below it");
        same("at the place in the list and in the world it had");

        lid->SetParent(gun);
        lock->SetParent(nullptr);
        snap.put_back();
        same("objects that were put under others are where they belong");

        camera->SetParent(nullptr);
        player->SetParent(camera);                                   // the camera now carries the player
        first_child->SetParent(off_child);
        first_child->SetParent(camera);
        snap.put_back();
        same("so are a parent and a child that changed places, and the children's order");

        crate->SetActive(false);
        lock->SetActive(true);
        off->SetActive(true);
        player->SetActive(false);
        gun->SetActive(true);
        snap.put_back();
        same("what was switched is switched back, each object for itself");

        for (int i = 0; i < 3; ++i) {                                // a lamp that flickers: only the first one counts
            snap.keep(lamp);
            lamp->GetComponent<scene::MeshRendererComponent>()->SetColor({0.1f * static_cast<float>(i), 1.0f, 1.0f, 1.0f});
            lamp->GetComponent<scene::MeshRendererComponent>()->SetEmissive({1.0f, 1.0f, 1.0f});
            lamp->GetComponent<scene::MeshRendererComponent>()->SetEmissiveIntensity(static_cast<float>(i));
        }
        snap.keep(player);
        player->GetSkinnedMeshComponent()->clip_index = 7;           // a script plays a clip
        player->GetSkinnedMeshComponent()->drive_from_gameplay = false;
        snap.put_back();
        same("colour, glow and the clip a character plays are what they were");

        auto bullet = make("Bullet", player), loot = make("Loot");
        lamp->SetParent(bullet);
        auto shell = make("Shell", gun);
        s->RemoveEntity(shell);                                      // made and destroyed again
        put = snap.put_back();
        check(put.made == 2 && put.destroyed == 0 && !s->GetEntityById(bullet->GetId()) && !s->GetEntityById(loot->GetId()), "what the game made is gone");
        same("and what it had taken along is back");
        check(!bullet->GetParent() && bullet->GetChildren().empty(), "nothing of the scene is left on it");

        // An object deleted before Play that Ctrl+Z brings back during Play.
        auto older = make("Deleted before Play");
        auto newest = make("Newest");
        s->RemoveEntity(older);
        const std::string with_newest = text();
        scene::SceneSnapshot second;
        second.take(s);
        s->AddEntity(older);
        older->SetParent(player);
        put = second.put_back();
        check(put.made == 1 && put.destroyed == 0 && text() == with_newest, "an object that was not there when Play began is not there after it");
        s->RemoveEntity(newest);

        // Ctrl+Z after Stop, of a delete that was made during Play.
        const auto count = s->GetEntityCount();
        s->AddEntity(crate);
        check(s->GetEntityCount() == count, "an object that is in the scene is not added a second time");

        // The floating origin has moved the world, and Stop comes: everything is
        // back where it was, to the last digit.
        const glm::vec3 there(0.37f, 0.2f, 0.77f), at = crate->GetTransform()->GetLocalPosition(), child_at = lid->GetTransform()->GetLocalPosition();
        editor::PlayModeChanges changes;
        editor::EcsSceneBridge no_gameplay;
        crate->GetTransform()->SetLocalPosition(there);
        snap.take(s);
        changes.Capture(s, &no_gameplay);
        for (const glm::vec3 shift : {glm::vec3(-3008.0f, 0.0f, 4160.0f), glm::vec3(-5056.0f, 0.0f, 0.0f), glm::vec3(8064.0f, 0.0f, -4160.0f)}) {
            for (const auto& o : s->GetEntities())
                if (!o->GetParent()) o->GetTransform()->SetLocalPosition(o->GetTransform()->GetLocalPosition() + shift);
            changes.ApplyOriginShift(s, shift);
        }
        check(glm::distance(crate->GetTransform()->GetLocalPosition(), there) > 1e-4f && changes.Diff(s, &no_gameplay).changes.empty(), "a world that was moved and moved back is no change anybody made");
        const glm::quat facing = crate->GetTransform()->GetLocalRotation();
        crate->GetTransform()->SetLocalRotation(glm::angleAxis(1.0f, glm::vec3(0.0f, 1.0f, 0.0f)) * facing);
        const auto turned = changes.Diff(s, &no_gameplay);
        check(turned.changes.size() == 1 && turned.changes[0].summary == "rotated" && turned.changes[0].position == there, "an object that was only turned keeps its place to the last digit");
        crate->GetTransform()->SetLocalRotation(facing);
        crate->GetTransform()->SetLocalPosition({3004.7f, 1.0f, -12.345f});
        const auto moved = changes.Diff(s, &no_gameplay);
        check(moved.changes.size() == 1 && moved.changes[0].summary == "moved to (3004.7, 1, -12.3)", "a place far from the middle of the world can be read in the list");
        snap.put_back();
        check(crate->GetTransform()->GetLocalPosition() == there && lid->GetTransform()->GetLocalPosition() == child_at, "and Stop puts every position back exactly");
        crate->GetTransform()->SetLocalPosition(at);
    }

    // ---- 12. in a large scene -----------------------------------------------
    {
        auto s = std::make_shared<scene::Scene>("large");
        std::vector<Object> all;
        for (int i = 0; i < 20000; ++i) {
            auto o = s->CreateEntity("Object");
            if (i % 4) o->SetParent(all[static_cast<size_t>(i - i % 4)]);
            all.push_back(o);
        }
        const auto ms = [](const auto& what) {
            const auto t = std::chrono::steady_clock::now();
            what();
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
        };
        scene::SceneSnapshot snap;
        const double take = ms([&] { snap.take(s); });
        const double idle = ms([&] { snap.put_back(); });
        std::vector<Object> kept;
        for (size_t i = 0; i < all.size(); ++i) {
            if (i % 2) kept.push_back(all[i]);                       // half are destroyed, the others move and are hidden
            all[i]->GetTransform()->SetLocalPosition({1.0f, 2.0f, 3.0f});
            if (i % 4 == 1) all[i]->SetActive(false);
        }
        s->SetEntities(kept);
        for (int i = 0; i < 5000; ++i) s->CreateEntity("Bullet");
        scene::SceneSnapshot::Changes put;
        const double much = ms([&] { put = snap.put_back(); });
        std::printf("  20,000 objects: noted in %.1f ms, put back in %.1f ms, with half of them destroyed and 5,000 made %.1f ms\n", take, idle, much);
        check(put.made == 5000 && put.destroyed == 10000 && s->GetEntities() == all && all[1]->IsActive() &&
              all[7]->GetTransform()->GetLocalPosition() == glm::vec3(0.0f), "20,000 objects are back");
        check(take < 500.0 && idle < 500.0 && much < 1000.0, "without a wait");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail) std::printf("FAIL playchanges_check\n");
    return g_fail ? 1 : 0;
}
