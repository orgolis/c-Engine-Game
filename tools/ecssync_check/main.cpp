// ============================================================================
// ecssync_check — the ECS mirror's bookkeeping across syncs: what it keeps,
// what it drops, and that it never serves a matrix for something gone.
//
// The mirror used to rebuild its Transform -> index map and its
// Transform -> world-matrix map from scratch every frame. That was slow (~4.5
// ms at 20k entities) but it could not go stale: anything not active this
// frame simply was not in the new maps. The persistent version keeps one slot
// per transform across frames and only walks the table for removals when the
// counts say something was removed. That is where it can go wrong quietly:
//
//   * a removed or deactivated entity keeps its slot, so world_matrix() keeps
//     answering for it and rendering draws something that is not there;
//   * one entity removed and another added in the SAME frame leaves the
//     counts equal -- the case a count-based shortcut is most likely to miss;
//   * a reused entity gets a new ECS identity every frame, which breaks
//     every system that keys state on the entity;
//   * the hierarchy resolve, now on persistent scratch arrays, keeps a stale
//     parent matrix after the parent moves.
//
// Dropping goes wrong too. An object's gameplay components are on its ECS entity
// and nowhere else, so when the mirror dropped the entity of an object that was
// switched off, they were lost, and a scene saved meanwhile was saved without
// them. They have to wait for the object, out of every system's sight, for as
// long as it exists and not longer.
//
// The rules -- regeneration, effects, combat, triggers -- belong to Play. They ran
// in every frame of the editor too, and a scene that was only open changed: a
// draining Regeneration emptied the Health it was authored with. And what a Play
// left beside the scene's objects (a flag, a shot in flight) was in the next one.
//
// And the verification pass, now sampled, must still check everything when
// the set changes -- the editor's one-time "N/N match" log relies on it.
// ============================================================================
#include "ecs_bridge.h"

#include "collider_component.h"
#include "ecs/authorable_components.h"
#include "ecs/components.h"
#include "ecs/gameplay_ability_cast.h"
#include "ecs/gameplay_attributes.h"
#include "ecs/gameplay_effects.h"
#include "ecs/gameplay_events.h"
#include "ecs/gameplay_life.h"
#include "ecs/gameplay_progression.h"
#include "ecs/gameplay_status.h"
#include "ecs/gameplay_weapons.h"
#include "ecs/world.h"
#include "entity.h"
#include "jobs/job_system.h"
#include "light_component.h"
#include "mesh_renderer_component.h"
#include "scene.h"
#include "transform.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace schizo;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

bool same(const glm::mat4& a, const glm::mat4& b) {
    for (int c = 0; c < 4; ++c)
        for (int r = 0; r < 4; ++r)
            if (std::fabs(a[c][r] - b[c][r]) > 1e-4f) return false;
    return true;
}

// A component of `e`, wherever it is now; null when it has none.
template <typename T>
T* component(editor::EcsSceneBridge& br, const std::shared_ptr<scene::Entity>& e) {
    const auto at = br.components_of(*e);
    return at ? at.world->try_get<T>(static_cast<ecs::Entity>(at.entity)) : nullptr;
}
template <typename T>
T& give(editor::EcsSceneBridge& br, const std::shared_ptr<scene::Entity>& e, T value) {
    const auto at = br.components_of(*e, true);
    return at.world->add<T>(static_cast<ecs::Entity>(at.entity), std::move(value));
}
ecs::Health health(float current) { ecs::Health h; h.current = current; return h; }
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

// The mirror's answer for `e` matches the scene's own world matrix.
bool mirrored(const editor::EcsSceneBridge& br, const std::shared_ptr<scene::Entity>& e) {
    const glm::mat4* m = br.world_matrix(e->GetTransform());
    return m && same(*m, e->GetTransform()->GetWorldMatrix());
}

}  // namespace

int main() {
    std::printf("=== ecssync_check ===\n\n");

    auto scn = std::make_shared<scene::Scene>("sync");
    auto a = scn->CreateEntity("A");
    auto b = scn->CreateEntity("B");
    auto c = scn->CreateEntity("C");
    auto d = scn->CreateEntity("D");
    a->GetTransform()->SetLocalPosition(glm::vec3(1.0f, 2.0f, 3.0f));
    a->AddChild(b);
    b->GetTransform()->SetLocalPosition(glm::vec3(0.0f, 1.0f, 0.0f));
    c->GetTransform()->SetLocalPosition(glm::vec3(-4.0f, 0.0f, 0.0f));
    d->GetTransform()->SetLocalPosition(glm::vec3(0.0f, 0.0f, 9.0f));

    editor::EcsSceneBridge br;

    std::printf("First sync:\n");
    br.sync_and_run(scn);
    check(br.created() == 4 && br.reused() == 0 && br.destroyed() == 0, "four entities created");
    check(mirrored(br, a) && mirrored(br, b) && mirrored(br, c) && mirrored(br, d),
          "every world matrix matches the scene, the child included");
    check(br.checked() == br.entity_count() && br.verified() == br.checked(),
          "a changed set is verified in full (the editor's N/N log relies on it)");
    const uint32_t id_a = br.ecs_entity_id(a->GetTransform());
    const uint32_t id_b = br.ecs_entity_id(b->GetTransform());

    std::printf("\nAn unchanged sync keeps identity:\n");
    br.sync_and_run(scn);
    check(br.created() == 0 && br.reused() == 4 && br.destroyed() == 0, "all four reused");
    check(br.ecs_entity_id(a->GetTransform()) == id_a &&
          br.ecs_entity_id(b->GetTransform()) == id_b,
          "each keeps the same ECS entity across syncs");

    std::printf("\nMoving a parent moves the child's mirrored matrix:\n");
    a->GetTransform()->SetLocalPosition(glm::vec3(10.0f, 0.0f, 0.0f));
    br.sync_and_run(scn);
    check(mirrored(br, a) && mirrored(br, b),
          "child follows the moved parent (no stale scratch matrix)");

    std::printf("\nA removed entity stops being answered for:\n");
    scn->RemoveEntity(c);          // `c` stays alive here, so its address is not reused
    br.sync_and_run(scn);
    check(br.destroyed() == 1 && br.created() == 0, "one destroyed");
    check(br.world_matrix(c->GetTransform()) == nullptr, "world_matrix(removed) is null");
    check(br.ecs_entity_id(c->GetTransform()) == editor::kNoEcsEntity, "and it has no ECS entity");
    check(mirrored(br, a) && mirrored(br, b) && mirrored(br, d), "the rest are untouched");

    std::printf("\nRemove one and add one in the same frame (counts stay equal):\n");
    scn->RemoveEntity(d);
    auto e = scn->CreateEntity("E");
    e->GetTransform()->SetLocalPosition(glm::vec3(5.0f, 5.0f, 5.0f));
    br.sync_and_run(scn);
    check(br.created() == 1 && br.destroyed() == 1, "one created, one destroyed");
    check(br.world_matrix(d->GetTransform()) == nullptr, "the removed one is NOT still answered for");
    check(mirrored(br, e), "the added one is mirrored");
    check(br.entity_count() == 3, "three active entities, not four");

    std::printf("\nWhen the entity list is unchanged, only what moved is redone:\n");
    {
        // The reconcile and parents passes skip work when this sync gathers
        // exactly last sync's list. A re-parent changes no list, so it must be
        // caught by the parent comparison alone.
        br.sync_and_run(scn);
        br.sync_and_run(scn);                        // same list twice: fast path
        auto p2 = scn->CreateEntity("P2");
        p2->GetTransform()->SetLocalPosition(glm::vec3(0.0f, 100.0f, 0.0f));
        br.sync_and_run(scn);                        // list changed (P2 added)
        br.sync_and_run(scn);                        // same list again
        p2->AddChild(e);                             // re-parent, no list change
        br.sync_and_run(scn);
        check(mirrored(br, e), "a re-parent under an unchanged list is picked up");
        p2->GetTransform()->SetLocalPosition(glm::vec3(0.0f, -50.0f, 0.0f));
        br.sync_and_run(scn);
        check(mirrored(br, e), "and the child follows its NEW parent afterwards");

        // Same set, different order.
        const uint32_t id_e = br.ecs_entity_id(e->GetTransform());
        auto list = scn->GetEntities();
        std::rotate(list.begin(), list.begin() + 1, list.end());
        scn->SetEntities(std::move(list));
        br.sync_and_run(scn);
        check(br.created() == 0 && br.destroyed() == 0,
              "a reorder of the same set creates and destroys nothing");
        check(br.ecs_entity_id(e->GetTransform()) == id_e && mirrored(br, a) && mirrored(br, b),
              "and keeps identities and matrices right");
    }

    std::printf("\nDeactivating drops it; reactivating brings it back:\n");
    e->SetActive(false);
    br.sync_and_run(scn);
    check(br.world_matrix(e->GetTransform()) == nullptr, "inactive -> not answered for");
    e->SetActive(true);
    br.sync_and_run(scn);
    check(mirrored(br, e), "active again -> mirrored again");

    std::printf("\nSwitched off, an object keeps its gameplay components:\n");
    {
        auto s = std::make_shared<scene::Scene>("off");
        auto boss = s->CreateEntity("Boss"), hand = s->CreateEntity("Hand"), rock = s->CreateEntity("Rock");
        boss->AddChild(hand);
        editor::EcsSceneBridge g;
        auto in_world = [&] { return g.world().count<ecs::Health>(); };
        auto off = [&](const std::shared_ptr<scene::Entity>& o) { o->SetActive(false); g.sync_and_run(s); };
        auto on  = [&](const std::shared_ptr<scene::Entity>& o) { o->SetActive(true);  g.sync_and_run(s); };
        g.sync_and_run(s);
        give(g, boss, health(33.0f));
        give(g, hand, health(7.0f));
        ecs::Mortal m; m.dead = true; m.corpse_time = 9.0f;      // `dead` is not in the saved bytes
        give(g, boss, m);

        off(boss);
        check(g.ecs_entity_id(boss->GetTransform()) == editor::kNoEcsEntity && in_world() == 0,
              "off, the game does not find it, nor its child");
        check(component<ecs::Health>(g, boss) && component<ecs::Health>(g, boss)->current == 33.0f &&
              component<ecs::Health>(g, hand) && component<ecs::Health>(g, hand)->current == 7.0f, "both still have their components");
        on(boss);
        const auto* h = component<ecs::Health>(g, boss);
        const auto* back = component<ecs::Mortal>(g, boss);
        check(h && h->current == 33.0f && component<ecs::Health>(g, hand) && in_world() == 2, "on again, they are in the game as they were");
        check(back && back->dead && back->corpse_time == 9.0f, "what is not saved included (a dead body does not die twice)");
        check(g.waiting_count() == 0, "and nothing stays behind");

        // The object's flag is ahead of the sync that moves its components.
        boss->SetActive(false);
        give(g, boss, health(44.0f));
        g.sync_and_run(s);
        check(component<ecs::Health>(g, boss) && component<ecs::Health>(g, boss)->current == 44.0f, "changed in the frame it is switched off: kept");
        give(g, boss, health(45.0f));
        boss->SetActive(true);
        give(g, boss, health(46.0f));
        g.sync_and_run(s);
        check(component<ecs::Health>(g, boss) && component<ecs::Health>(g, boss)->current == 46.0f && g.waiting_count() == 0,
              "changed in the frame it is switched on: kept");

        // An object that had none gets one while it is off.
        off(rock);
        check(!g.components_of(*rock) && g.components_of(*rock, true), "off and without any, it gets a place when asked for one");
        give(g, rock, health(5.0f));
        on(rock);
        check(in_world() == 3 && component<ecs::Health>(g, rock)->current == 5.0f, "added while off, it has it when switched on");

        // Off, nothing happens to it. The effect takes its bonus back later: they stay together.
        ecs::AttributeSet a; a.define("Speed", 10.0f, 0.0f, 100.0f); a.define("Health", 50.0f, 0.0f, 100.0f);
        give(g, rock, a);
        ecs::Regeneration r; r.entries.push_back({"Health", 10.0f});
        give(g, rock, r);
        ecs::apply_effect(g.world(), static_cast<ecs::Entity>(g.ecs_entity_id(rock->GetTransform())), haste());
        auto stat = [&](const char* n) { const auto* t = component<ecs::AttributeSet>(g, rock); return t ? t->get(n) : -1.0f; };
        auto seconds = [&](int n) { for (int i = 0; i < n * 60; ++i) g.tick_gameplay(1.0f / 60.0f); };
        off(rock);
        seconds(2);
        check(stat("Speed") == 15.0f && stat("Health") == 50.0f, "off for two seconds, its effect and its regeneration wait");
        on(rock);
        seconds(2);
        check(stat("Speed") == 10.0f, "on again, a one-second bonus ends (it does not stay for good)");
        check(stat("Health") > 60.0f, "and it regenerates");
    }

    std::printf("\nThe gameplay rules, while editing and in Play:\n");
    {
        auto s = std::make_shared<scene::Scene>("rules");
        editor::EcsSceneBridge g;
        auto hurt = s->CreateEntity("Hurt"), shelved = s->CreateEntity("Shelved");
        g.sync_and_run(s);
        ecs::AttributeSet a; a.define("Health", 100.0f, 0.0f, 100.0f);
        give(g, hurt, a);
        ecs::Regeneration drain; drain.entries.push_back({"Health", -10.0f});
        give(g, hurt, drain);
        give(g, shelved, health(7.0f));
        shelved->SetActive(false);
        auto hp = [&] { const auto* t = component<ecs::AttributeSet>(g, hurt); return t ? t->get("Health") : -1.0f; };
        int bells = 0;
        g.events().subscribe("bell", [&](const ecs::GameplayEvent&) { ++bells; });
        auto send = [&](const char* name) { ecs::GameplayEvent ev; ev.name = name; g.events().publish(ev); };
        auto run = [&](bool playing, bool paused, int frames) {
            for (int i = 0; i < frames; ++i) { g.sync_and_run(s); g.update_gameplay(playing, paused, 1.0f / 60.0f); }
        };

        send("bell");
        run(false, false, 300);
        check(hp() == 100.0f, "a draining Regeneration leaves Health at 100 in a scene that is only open");
        check(bells == 1 && g.events().pending() == 0, "an event sent while editing (an extension's) arrives");
        run(true, false, 60);
        check(std::fabs(hp() - 90.0f) < 0.01f, "in Play it drains");
        send("bell");
        run(true, true, 60);
        check(std::fabs(hp() - 90.0f) < 0.01f && bells == 2, "paused it waits, and events still arrive");

        // What a Play leaves beside the scene's objects.
        ecs::World& w = g.world();
        int late = 0;
        g.set_world_flag("door.open", 1);
        const uint32_t holder = g.world_flags_holder();
        const ecs::Entity shot = w.create();
        w.add<ecs::Transform>(shot, ecs::Transform{});
        w.add<ecs::Projectile>(shot, ecs::Projectile{});
        g.timers().after(0.5f, [&] { ++late; });
        ecs::explosions(w).list.push_back({});
        ecs::pending_actions(w).list.push_back({});
        send("bell");
        g.clear_play();
        check(!w.valid(shot), "a shot in flight goes with the Play that fired it");
        check(g.world_flag("door.open") == 0 && g.world_flags_holder() == holder, "the flags are empty, on the same entity (the logic graph knows it)");
        check(ecs::explosions(w).list.empty() && ecs::pending_actions(w).list.empty(), "no blast and no action waits for the next one");
        check(std::fabs(hp() - 90.0f) < 0.01f && component<ecs::Regeneration>(g, hurt), "the scene's objects keep what they have");
        check(component<ecs::Health>(g, shelved) && component<ecs::Health>(g, shelved)->current == 7.0f, "a switched-off one too");
        run(true, false, 60);
        check(bells == 2 && late == 0, "events on their way and timers are dropped");
        g.events().subscribe("stop", [&](const ecs::GameplayEvent&) { g.clear_play(); });
        send("stop");
        send("bell");
        run(true, false, 2);
        check(bells == 2, "also when an event is what ends it: the ones behind it do not arrive");
        send("bell");
        run(true, false, 1);
        check(bells == 3, "who listens goes on listening");
    }

    std::printf("\nSaved while an object is off:\n");
    {
        const std::string file = (std::filesystem::temp_directory_path() / "gws_ecssync_check.gameplay").string();
        auto make = [](const char* name) {
            auto s = std::make_shared<scene::Scene>(name);
            for (const char* n : {"One", "Two", "Three"}) s->CreateEntity(n);
            return s;
        };
        auto s = make("saved");
        editor::EcsSceneBridge g;
        g.sync_and_run(s);
        for (int i = 0; i < 3; ++i) give(g, s->GetEntities()[i], health(10.0f * float(i + 1)));
        give(g, s->GetEntities()[1], ecs::Mortal{}).corpse_time = 9.0f;   // the only one that has this
        s->GetEntities()[1]->SetActive(false);
        auto read = [&] { std::ifstream in(file); std::stringstream ss; ss << in.rdbuf(); return ss.str(); };
        g.save_gameplay(s, file);
        const std::string early = read();
        g.sync_and_run(s);
        check(g.save_gameplay(s, file), "the scene is saved");
        const std::string text = read();
        check(early == text, "and the same when it is saved in the frame it is switched off");
        const auto id = [&](size_t i) { return "OBJECT x" + std::to_string(s->GetEntities()[i]->GetPermanentId()); };
        check(text.find(id(0) + "\n") != std::string::npos && text.find(id(1) + " off\n") != std::string::npos,
              "the file has the object, and says it is off");

        const auto opened = [&](const char* name) {   // the scene file opened again: its objects have the IDs
            auto o = make(name);
            for (size_t i = 0; i < 3; ++i) o->GetEntities()[i]->SetPermanentId(s->GetEntities()[i]->GetPermanentId());
            return o;
        };
        auto t = opened("opened");
        t->GetEntities()[1]->SetActive(false);
        editor::EcsSceneBridge o;
        check(o.load_gameplay(t, file), "and is opened");
        const auto two = t->GetEntities()[1];
        check(component<ecs::Health>(o, two) && component<ecs::Health>(o, two)->current == 20.0f && o.world().count<ecs::Health>() == 2,
              "it has its components, still off");
        check(component<ecs::Mortal>(o, two) && component<ecs::Mortal>(o, two)->corpse_time == 9.0f, "the one that no other object has too");
        two->SetActive(true);
        check(o.save_gameplay(t, file), "switched on, and saved before the next frame");
        o.sync_and_run(t);
        check(component<ecs::Health>(o, two)->current == 20.0f && o.world().count<ecs::Health>() == 3, "on, it is in the game with it");
        auto u = opened("opened again");
        editor::EcsSceneBridge p;
        p.load_gameplay(u, file);
        check(p.world().count<ecs::Health>() == 3, "and that save has it too");
        check(!g.save_gameplay(s, (std::filesystem::temp_directory_path() / "gws_no_such_folder" / "x.gameplay").string()),
              "a file that cannot be written is reported");
        std::error_code ec;
        std::filesystem::remove(file, ec);
    }

    std::printf("\nDeleted objects, and new ones in their place:\n");
    {
        auto s = std::make_shared<scene::Scene>("deleted");
        editor::EcsSceneBridge g;
        auto kept = s->CreateEntity("Kept");
        g.sync_and_run(s);
        give(g, kept, health(12.0f));
        s->RemoveEntity(kept);                        // the undo history holds it
        g.sync_and_run(s);
        check(!g.components_of(*kept, true) && g.world().count<ecs::Health>() == 0, "deleted, there is nothing to show or write to");
        s->AddEntity(kept);
        g.sync_and_run(s);
        check(component<ecs::Health>(g, kept) && component<ecs::Health>(g, kept)->current == 12.0f, "its deletion undone, it has its components");

        // An object made in the frame another is freed often gets its memory.
        int handed_on = 0;
        for (int round = 0; round < 50; ++round) {
            auto enemy = s->CreateEntity("Enemy");
            g.sync_and_run(s);
            give(g, enemy, health(0.0f));
            s->RemoveEntity(enemy);
            enemy.reset();
            std::vector<std::shared_ptr<scene::Entity>> next;
            for (int i = 0; i < 4; ++i) next.push_back(s->CreateEntity("Next"));
            g.sync_and_run(s);
            for (auto& n : next) { if (component<ecs::Health>(g, n)) ++handed_on; s->RemoveEntity(n); }
        }
        check(handed_on == 0, "an object made in the frame another is freed gets none of its components (" + std::to_string(handed_on) + ")");

        // Off, then gone for good: what waited for them goes too.
        size_t most = 0;
        for (int round = 0; round < 20; ++round) {
            std::vector<std::shared_ptr<scene::Entity>> wave;
            for (int i = 0; i < 100; ++i) { wave.push_back(s->CreateEntity("Wave")); }
            g.sync_and_run(s);
            for (auto& w : wave) { give(g, w, health(1.0f)); w->SetActive(false); }
            g.sync_and_run(s);
            most = std::max(most, g.waiting_count());
            for (auto& w : wave) s->RemoveEntity(w);
        }
        check(most >= 100 && most <= 300, "2,000 switched off and freed, never more than a few waves are kept (" + std::to_string(most) + ")");
        g.sync_and_run(nullptr);
        g.sync_and_run(s);
        check(component<ecs::Health>(g, kept) && component<ecs::Health>(g, kept)->current == 12.0f, "and a scene that was closed and shown again has all of it");
    }

    std::printf("\nSteady state verifies a slice, and the slices cover everything:\n");
    {
        std::vector<std::shared_ptr<scene::Entity>> many;
        for (int i = 0; i < 100; ++i) {
            auto m = scn->CreateEntity("M");
            m->GetTransform()->SetLocalPosition(glm::vec3(float(i), 0.0f, 0.0f));
            many.push_back(m);
        }
        br.sync_and_run(scn);                       // set changed: full
        const size_t n = br.entity_count();
        check(br.checked() == n, "the sync that added 100 checked all of them");
        size_t total = 0, worst_slice = 0;
        bool   all_ok = true;
        for (int f = 0; f < 32; ++f) {
            br.sync_and_run(scn);
            total += br.checked();
            if (br.checked() > worst_slice) worst_slice = br.checked();
            all_ok = all_ok && br.verified() == br.checked();
        }
        check(worst_slice < n, "an unchanged sync checks fewer than all of them");
        check(total == n, "32 unchanged syncs check every entity exactly once");
        check(all_ok, "and every checked matrix matched");
        // The editor's one-time "N/N match" log can run on any frame. Reading
        // checked() there printed "1/1" for a 19-entity scene -- the slice its
        // frame happened to get. The last full verification survives slices.
        check(br.full_checked() == n && br.full_verified() == n,
              "after sampled syncs, the last FULL verification still reports all of them");
    }

    std::printf("\nScene gone: everything is torn down:\n");
    br.sync_and_run(nullptr);
    check(br.world_matrix(a->GetTransform()) == nullptr, "no answers without a scene");

    // ---------------------------------------------------------------------
    // Above 1,024 entities the component mirror runs on the job system,
    // overwriting components the ECS already has in place, and falls back to
    // the original serial code for anything structural. Nothing above reaches
    // that path -- the scenes are small -- so this scene is big enough to.
    // ---------------------------------------------------------------------
    std::printf("\nLarge scene: the parallel in-place mirror agrees with the scene:\n");
    {
        gws::jobs::JobSystem::instance().init();
        auto big = std::make_shared<scene::Scene>("big");
        std::vector<std::shared_ptr<scene::Entity>> es;
        for (int i = 0; i < 3000; ++i) {
            auto e = big->CreateEntity("E");
            e->GetTransform()->SetLocalPosition(glm::vec3(float(i), 0.0f, 0.0f));
            if (i % 11 != 0) e->AddComponent<scene::MeshRendererComponent>(scene::MeshType::Cube);
            if (i % 3 == 0)  e->AddComponent<scene::ColliderComponent>(scene::ColliderShape::Sphere);
            if (i % 5 == 0)  e->AddComponent<scene::LightComponent>(scene::LightType::Point);
            es.push_back(e);
        }
        editor::EcsSceneBridge bb;
        auto& w = bb.world();
        auto ecs_of = [&](const std::shared_ptr<scene::Entity>& e) {
            return static_cast<ecs::Entity>(bb.ecs_entity_id(e->GetTransform()));
        };
        bb.sync_and_run(big);      // first sync: everything is new -> serial path
        bb.sync_and_run(big);      // steady state -> the in-place path

        // Edit values on the scene side; the steady-state sync must carry them.
        for (int i = 0; i < 3000; i += 7)
            es[i]->GetTransform()->SetLocalPosition(glm::vec3(float(i), 5.0f, -1.0f));
        for (int i = 0; i < 3000; i += 15)                  // multiples of 3 and 5
            es[i]->GetComponent<scene::LightComponent>()->SetIntensity(2.5f + float(i));
        for (int i = 0; i < 3000; i += 9)
            es[i]->GetComponent<scene::ColliderComponent>()->SetRadius(0.25f + float(i));
        bb.sync_and_run(big);

        bool tf_ok = true, light_ok = true, col_ok = true, mesh_ok = true, absent_ok = true;
        for (int i = 0; i < 3000; ++i) {
            const ecs::Entity e = ecs_of(es[i]);
            const auto* t = w.try_get<ecs::Transform>(e);
            tf_ok = tf_ok && t && t->position == es[i]->GetTransform()->GetLocalPosition();
            if (auto lc = es[i]->GetComponent<scene::LightComponent>()) {
                const auto* l = w.try_get<ecs::LightComponent>(e);
                light_ok = light_ok && l && l->intensity == lc->GetIntensity();
            } else {
                absent_ok = absent_ok && !w.has<ecs::LightComponent>(e);
            }
            if (auto cc = es[i]->GetComponent<scene::ColliderComponent>()) {
                const auto* c = w.try_get<ecs::Collider>(e);
                col_ok = col_ok && c && c->radius == cc->GetRadius();
            }
            mesh_ok = mesh_ok && (w.has<ecs::MeshRenderer>(e) == (i % 11 != 0));
        }
        // World matrices too: the publish pass runs on the job system here.
        {
            bool wm_ok = true;
            for (const auto& e : es) wm_ok = wm_ok && mirrored(bb, e);
            check(wm_ok, "every world matrix matches the scene (parallel publish)");
        }
        check(tf_ok,     "every transform edit reached the ECS");
        check(light_ok,  "every light intensity edit reached the ECS");
        check(col_ok,    "every collider radius edit reached the ECS");
        check(absent_ok, "no entity gained a light it does not have");
        check(mesh_ok,   "MeshRenderer exactly where the scene has a mesh");

        // Structural changes in a steady large scene take the serial fallback.
        es[1]->AddComponent<scene::LightComponent>(scene::LightType::Spot);   // new kind on an entity
        es[2]->RemoveComponent(es[2]->GetComponent<scene::MeshRendererComponent>());
        bb.sync_and_run(big);
        check(w.has<ecs::LightComponent>(ecs_of(es[1])),
              "a component added to an existing entity appears (serial fallback)");
        check(!w.has<ecs::MeshRenderer>(ecs_of(es[2])),
              "a removed mesh renderer is removed (serial fallback)");

        // An ECS-authoritative entity inside the large scene still flows ECS -> OOP.
        {
            const ecs::Entity e = ecs_of(es[4]);
            w.tag<ecs::EcsAuthoritative>(e);
            w.get<ecs::Transform>(e).position = glm::vec3(42.0f, 43.0f, 44.0f);
            bb.sync_and_run(big);
            check(es[4]->GetTransform()->GetLocalPosition() == glm::vec3(42.0f, 43.0f, 44.0f),
                  "an authoritative entity's ECS write reaches the scene (not overwritten)");
        }
        gws::jobs::JobSystem::instance().shutdown();
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail)
        std::printf("FAIL ecssync_check — the ECS mirror kept, dropped or served the wrong thing.\n");
    return g_fail ? 1 : 0;
}
