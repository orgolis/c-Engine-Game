// ============================================================================
// scenehooks_check — Scene::Update must call exactly the hooks it called
// before, on exactly the entities it called them on, while visiting only the
// entities that have something to run.
//
// Scene::Update used to walk every entity on every pass -- one per fixed step,
// then Update, then LateUpdate -- making a virtual call into every component's
// hook, almost always the empty default (nothing in the engine overrides
// OnFixedUpdate at all). At 20k entities that was ~6 ms a frame in edit mode,
// doing nothing. Now each pass walks a cached list of the entities whose
// components override that hook, rebuilt when the entity list or a component
// set changes, and a destroyed-entity scan runs only after a Destroy().
//
// Every cache has the same two failure modes, and both are silent:
//
//   * STALE: a component added, an entity added, a Destroy() -- and the cache
//     does not notice, so a hook that should run does not, or one that should
//     stop keeps running. That reads as a gameplay bug.
//   * USELESS: the cache rebuilds every frame anyway, so it is correct and
//     costs what it was meant to save. Nothing fails; it is just slow again.
//
// The assertions cover both, plus the compile-time "which hooks does this type
// override" decision the whole thing rests on.
// ============================================================================
#include "entity.h"
#include "light_component.h"
#include "mesh_renderer_component.h"
#include "collider_component.h"
#include "scene.h"
#include "scene_snapshot.h"

#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace schizo::scene;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what.c_str()); }
}

struct Calls { int fixed = 0, update = 0, late = 0; };

// One component per hook shape. Counters, so "called" and "not called" are
// both observable.
class UpdateOnly final : public Component {
public:
    explicit UpdateOnly(Calls* c) : c_(c) {}
    void OnUpdate(float) override { ++c_->update; }
private:
    Calls* c_;
};

class AllThree final : public Component {
public:
    explicit AllThree(Calls* c) : c_(c) {}
    void OnFixedUpdate(float) override { ++c_->fixed; }
    void OnUpdate(float) override      { ++c_->update; }
    void OnLateUpdate(float) override  { ++c_->late; }
private:
    Calls* c_;
};

class LateOnly final : public Component {
public:
    explicit LateOnly(Calls* c) : c_(c) {}
    void OnLateUpdate(float) override { ++c_->late; }
private:
    Calls* c_;
};

class Inert final : public Component {};   // overrides nothing

// Remembers what it was told, and how often.
class Listening final : public Component {
public:
    void OnEnable() override  { on = true;  ++told; }
    void OnDisable() override { on = false; ++told; if (when_off) when_off(); }
    bool on = true;
    int  told = 0;
    std::function<void()> when_off;
};

// Whether an object is on, asked the slow way: it and everything above it.
bool walk(const Entity& e) {
    for (const Entity* p = &e; p; p = p->GetParent().get())
        if (!p->IsActive()) return false;
    return true;
}

constexpr float kStep = 0.02f;              // SceneConfig's default fixed step

}  // namespace

int main() {
    std::printf("=== scenehooks_check ===\n\n");

    std::printf("Which hooks a type overrides is decided correctly at compile time:\n");
    static_assert(detail::component_hooks<Inert>() == 0);
    check(detail::component_hooks<Inert>() == 0, "a component overriding nothing has no hooks");
    check(detail::component_hooks<UpdateOnly>() == kHookUpdate, "OnUpdate only");
    check(detail::component_hooks<LateOnly>() == kHookLateUpdate, "OnLateUpdate only");
    check(detail::component_hooks<AllThree>() == kHookAll, "all three");
    check(detail::component_hooks<MeshRendererComponent>() == 0 &&
          detail::component_hooks<ColliderComponent>() == 0,
          "a mesh and a collider -- the bulk of any scene -- have none");
    check(detail::component_hooks<LightComponent>() == kHookUpdate,
          "LightComponent overrides OnUpdate, and is seen to");

    auto scn = std::make_shared<Scene>("hooks");
    // Every counter lives as long as the scene. Components hold a pointer to
    // theirs, and a counter in an inner block would be reused stack memory by
    // the next block -- which is exactly how a first draft of this check
    // "found" a child of an inactive parent running.
    Calls ua, al, la, added, fresh, child_calls;
    auto e_upd  = scn->CreateEntity("upd");   e_upd->AddComponent<UpdateOnly>(&ua);
    auto e_all  = scn->CreateEntity("all");   e_all->AddComponent<AllThree>(&al);
    auto e_late = scn->CreateEntity("late");  e_late->AddComponent<LateOnly>(&la);
    for (int i = 0; i < 50; ++i) {
        auto e = scn->CreateEntity("inert");
        e->AddComponent<MeshRendererComponent>(MeshType::Cube);
        e->AddComponent<Inert>();
    }

    std::printf("\nEach hook runs where it is overridden, and only there:\n");
    scn->Update(kStep * 1.5f);   // one fixed step
    check(ua.update == 1 && ua.fixed == 0 && ua.late == 0, "UpdateOnly: Update, nothing else");
    check(al.update == 1 && al.fixed == 1 && al.late == 1, "AllThree: all three, once each");
    check(la.late == 1 && la.update == 0 && la.fixed == 0, "LateOnly: LateUpdate, nothing else");
    check(scn->HookedUpdateCount() == 2, "the OnUpdate list holds 2 entities, not 53");

    std::printf("\nFixed steps still follow accumulated time:\n");
    {
        const int before = al.fixed;
        scn->Update(kStep * 3.0f + 0.001f);
        check(al.fixed - before >= 3, "three steps' worth of time runs at least three fixed updates");
    }

    std::printf("\nAn unchanged scene does not rebuild the lists every frame:\n");
    {
        const uint64_t r0 = scn->HookedListRebuilds();
        for (int i = 0; i < 100; ++i) scn->Update(0.001f);
        check(scn->HookedListRebuilds() == r0, "100 unchanged updates -> no rebuild");
    }

    std::printf("\nChanges are picked up on the next update:\n");
    {
        auto plain = scn->CreateEntity("plain");          // no hooks yet
        scn->Update(0.001f);
        plain->AddComponent<UpdateOnly>(&added);           // a component set changes
        scn->Update(0.001f);
        check(added.update == 1, "a component added to an existing entity runs next update");

        auto late_comer = scn->CreateEntity("late comer");
        late_comer->AddComponent<UpdateOnly>(&fresh);
        scn->Update(0.001f);
        check(fresh.update == 1, "an entity added between updates runs");

        const int before = ua.update;
        e_upd->RemoveComponent(e_upd->GetComponent<UpdateOnly>());
        scn->Update(0.001f);
        check(ua.update == before, "a removed component stops running");
    }

    std::printf("\nActive state is still respected:\n");
    {
        const int before = al.update;
        e_all->SetActive(false);
        scn->Update(0.001f);
        check(al.update == before, "an inactive entity's hooks do not run");
        e_all->SetActive(true);
        scn->Update(0.001f);
        check(al.update == before + 1, "and run again once it is active");

        auto parent = scn->CreateEntity("parent");
        auto child  = scn->CreateEntity("child");
        parent->AddChild(child);
        child->AddComponent<UpdateOnly>(&child_calls);
        parent->SetActive(false);
        scn->Update(0.001f);
        check(child_calls.update == 0, "a child of an inactive parent does not run");
    }

    std::printf("\nA parent switched off and on leaves its children's own switches alone:\n");
    {
        auto s4 = std::make_shared<Scene>("switches");
        auto house = s4->CreateEntity("house"), room = s4->CreateEntity("room"), lamp = s4->CreateEntity("lamp"), spare = s4->CreateEntity("spare");
        room->SetParent(house);
        lamp->SetParent(room);
        spare->SetParent(room);
        spare->SetActive(false);
        auto heard = lamp->AddComponent<Listening>(), quiet = spare->AddComponent<Listening>();
        quiet->on = false;
        house->SetActive(false);
        check(!house->IsActiveInHierarchy() && !room->IsActiveInHierarchy() && !lamp->IsActiveInHierarchy() && room->IsActive() && lamp->IsActive(),
              "off with everything below it, whose own switches stay on");
        check(!heard->on && heard->told == 1 && quiet->told == 0, "a component two levels down is told, one on an object that was off already is not");
        house->SetActive(true);
        check(lamp->IsActiveInHierarchy() && heard->on && heard->told == 2 && !spare->IsActive() && !spare->IsActiveInHierarchy() && !quiet->on && quiet->told == 0,
              "on again: what was off by itself stays off");
        house->SetActive(false);
        spare->SetActive(true);
        check(!spare->IsActiveInHierarchy() && quiet->told == 0, "one switched on below it waits for it");
        const uint64_t before = lamp->ContentStamp();
        lamp->SetParent(nullptr);
        check(lamp->IsActiveInHierarchy() && heard->on && lamp->ContentStamp() > before, "hung elsewhere it is on, and counts as changed for the picture");
        lamp->SetParent(room);
        check(!lamp->IsActiveInHierarchy() && !heard->on, "and off when it is back");

        // A component that reacts by switching things itself.
        house->SetActive(true);
        lamp->SetActive(false);
        auto trap = room->AddComponent<Listening>();
        trap->when_off = [&] { lamp->SetParent(nullptr); lamp->SetActive(true); s4->RemoveEntity(spare); spare->SetParent(nullptr); };
        house->SetActive(false);
        check(!room->IsActiveInHierarchy() && lamp->IsActiveInHierarchy() && heard->on && walk(*spare) == spare->IsActiveInHierarchy(), "what a component switches or moves while it is told ends up right too");
    }
    {
        // Whatever happens to them in whatever order, the answer is the one a walk
        // up the parents gives, and the components have heard the same.
        std::mt19937 rng(16);
        auto s5 = std::make_shared<Scene>("random");
        std::vector<std::shared_ptr<Entity>> all;
        std::vector<Scene::Removed> away;
        std::vector<std::shared_ptr<Listening>> ears;
        const auto add = [&] {
            all.push_back(s5->CreateEntity("e"));
            ears.push_back(all.back()->AddComponent<Listening>());
        };
        for (int i = 0; i < 60; ++i) add();
        const auto any = [&](size_t n) { return size_t(rng() % n); };
        SceneSnapshot snap;
        int wrong = 0, off = 0, restored = 0;
        for (int step = 0; step < 20000; ++step) {
            auto& e = all[any(all.size())];
            switch (any(12)) {
                case 0: case 1: case 2: case 3: e->SetActive(!e->IsActive()); break;
                case 4: case 5: case 6: e->SetParent(all[any(all.size())]); break;       // refused when it would loop
                case 7: e->SetParent(nullptr); break;
                case 8: away.push_back(s5->RemoveEntities({e})); break;                  // deleted, and undone
                case 9: if (!away.empty()) { s5->PutBack(away.back()); away.pop_back(); } break;
                case 10: if (all.size() < 200) add(); break;
                case 11:                                                                 // Play and Stop
                    if (step % 5) break;
                    if (restored++ % 2) (void)snap.put_back();
                    else snap.take(s5);
                    break;
            }
            if (step % 20 == 0 || step > 19900)
                for (size_t i = 0; i < all.size(); ++i) {
                    if (all[i]->IsActiveInHierarchy() != walk(*all[i]) || ears[i]->on != walk(*all[i])) ++wrong;
                    if (!walk(*all[i])) ++off;
                }
        }
        check(wrong == 0 && off > 1000 && restored > 100, "20,000 random switches, moves, deletes, undos and Stops: always what a walk up the parents says");
    }

    std::printf("\nRemoval and Destroy():\n");
    {
        const int before = la.late;
        scn->RemoveEntity(e_late);
        scn->Update(0.001f);
        check(la.late == before, "a removed entity's hooks stop running");

        const auto count = scn->GetEntityCount();
        auto doomed = scn->CreateEntity("doomed");
        scn->Update(0.001f);
        doomed->Destroy();
        scn->Update(0.001f);
        check(scn->GetEntityCount() == count, "a Destroy()ed entity is removed on the next update");
    }

    std::printf("\nA parent can never become its own descendant:\n");
    {
        // The hierarchy panel only refused dropping an entity onto ITSELF. Drop a
        // parent onto its child and SetParent built A -> B -> A, after which
        // IsActiveInHierarchy() and every world-matrix walk recursed forever.
        auto s3   = std::make_shared<Scene>("cycle");
        auto top  = s3->CreateEntity("top");
        auto mid  = s3->CreateEntity("mid");
        auto leaf = s3->CreateEntity("leaf");
        top->AddChild(mid);
        mid->AddChild(leaf);
        check(!top->SetParent(leaf), "parenting an entity under its grandchild is refused");
        check(!top->SetParent(top), "parenting an entity under itself is refused");
        check(top->GetParent() == nullptr && mid->GetParent() == top && leaf->GetParent() == mid,
              "and the hierarchy is left exactly as it was");
        check(top->IsActiveInHierarchy() && leaf->IsActiveInHierarchy(),
              "so walking it still terminates");
        auto other = s3->CreateEntity("other");
        check(leaf->SetParent(other) && leaf->GetParent() == other,
              "an ordinary re-parent still works");
        check(mid->SetParent(nullptr) && mid->GetParent() == nullptr, "and so does detaching");
    }

    std::printf("\nA scene that is closed is gone, with everything in it:\n");
    {
        auto closing = std::make_shared<Scene>("closing");
        auto town = closing->CreateEntity("Town"), house = closing->CreateEntity("House"), lamp = closing->CreateEntity("Lamp");
        house->SetParent(town);
        lamp->SetParent(house);
        std::vector<std::weak_ptr<Entity>> seen(closing->GetEntities().begin(), closing->GetEntities().end());
        check(lamp->GetParent() == house && house->GetParent() == town && !town->GetParent(), "an object knows what it hangs on");
        town.reset();
        house.reset();
        closing.reset();
        check(seen[0].expired() && seen[1].expired(), "a parent and what hangs on it do not keep each other");
        check(!lamp->GetParent() && !lamp->GetTransform()->GetParent() && lamp->IsActiveInHierarchy(),
              "one that somebody still holds is left without a parent");
        lamp.reset();
        check(seen[2].expired(), "and goes with whoever held it");
    }

    std::printf("\nEntitiesWithAny<...> finds exactly the entities a full scan would:\n");
    {
        // A fresh scene, so the expected lists are easy to state.
        auto s2 = std::make_shared<Scene>("index");
        auto lamp1 = s2->CreateEntity("lamp1");  lamp1->AddComponent<LightComponent>();
        auto box   = s2->CreateEntity("box");    box->AddComponent<MeshRendererComponent>(MeshType::Cube);
        auto both  = s2->CreateEntity("both");
        both->AddComponent<ColliderComponent>(ColliderShape::Box);
        both->AddComponent<LightComponent>();
        auto lamp2 = s2->CreateEntity("lamp2");  lamp2->AddComponent<LightComponent>();

        auto names = [](const std::vector<std::shared_ptr<Entity>>& v) {
            std::string out;
            for (const auto& e : v) out += e->GetName() + ",";
            return out;
        };
        check(names(s2->EntitiesWithAny<LightComponent>()) == "lamp1,both,lamp2,",
              "lights, in scene order");
        check(names(s2->EntitiesWithAny<ColliderComponent, MeshRendererComponent>()) == "box,both,",
              "a union keeps scene order, and lists an entity once");

        const uint64_t r0 = s2->ComponentIndexRebuilds();
        for (int i = 0; i < 50; ++i) (void)s2->EntitiesWithAny<LightComponent>();
        check(s2->ComponentIndexRebuilds() == r0, "50 unchanged queries -> no rebuild");

        auto lamp3 = s2->CreateEntity("lamp3");  lamp3->AddComponent<LightComponent>();
        check(names(s2->EntitiesWithAny<LightComponent>()) == "lamp1,both,lamp2,lamp3,",
              "an added entity appears");
        box->AddComponent<LightComponent>();
        check(names(s2->EntitiesWithAny<LightComponent>()) == "lamp1,box,both,lamp2,lamp3,",
              "a component added to an existing entity appears, in its scene position");
        both->RemoveComponent(both->GetComponent<LightComponent>());
        check(names(s2->EntitiesWithAny<LightComponent>()) == "lamp1,box,lamp2,lamp3,",
              "a removed component disappears");
        s2->RemoveEntity(lamp2);
        check(names(s2->EntitiesWithAny<LightComponent>()) == "lamp1,box,lamp3,",
              "a removed entity disappears");

        // What is part of every object: it counts when it is in use.
        check(s2->EntitiesWithAny<SkinnedMeshComponent>().empty() && s2->EntitiesWithAny<ParticleEmitterComponent>().empty() &&
              s2->EntitiesWithAny<NpcAgentComponent>().empty(), "no characters, emitters or agents yet");
        both->GetSkinnedMeshComponent()->gltf_path = "hero.glb";
        lamp3->GetParticleEmitterComponent()->enabled = true;
        box->GetNpcAgentComponent()->enabled = true;
        check(names(s2->EntitiesWithAny<SkinnedMeshComponent>()) == "both," && names(s2->EntitiesWithAny<ParticleEmitterComponent>()) == "lamp3," &&
              names(s2->EntitiesWithAny<NpcAgentComponent>()) == "box,", "each is found once it is in use");
        check(names(s2->EntitiesWithAny<LightComponent, SkinnedMeshComponent>()) == "lamp1,box,both,lamp3,", "also together with a component");
        const uint64_t r1 = s2->ComponentIndexRebuilds();
        for (int i = 0; i < 50; ++i) {
            box->SetMesh("other.glb");      // a change that has nothing to do with them
            (void)std::as_const(*box).GetNpcAgentComponent();
            (void)s2->EntitiesWithAny<NpcAgentComponent>();
        }
        check(s2->ComponentIndexRebuilds() == r1, "other changes do not make the list anew");
        box->GetNpcAgentComponent()->enabled = false;
        both->GetSkinnedMeshComponent()->gltf_path.clear();
        check(s2->EntitiesWithAny<NpcAgentComponent>().empty() && s2->EntitiesWithAny<SkinnedMeshComponent>().empty(), "and is gone when it no longer is");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail)
        std::printf("FAIL scenehooks_check — Scene::Update ran the wrong hooks, missed a change, "
                    "or rebuilt its lists every frame.\n");
    return g_fail ? 1 : 0;
}
