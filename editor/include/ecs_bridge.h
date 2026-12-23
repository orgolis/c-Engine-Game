#pragma once

// ============================================================
// ECS Scene Bridge  (Master Plan Stage 1.4, step 1 — additive)
// ============================================================
//
// The first migration step from the OOP GameObject/Component scene toward the
// data-oriented ecs::World. It is intentionally NON-AUTHORITATIVE ("shadow"):
// each frame it mirrors the live scene's transforms into an ecs::World and runs
// the transform -> LocalToWorld system on the job system. Rendering still reads
// the OOP scene, so this cannot change what is drawn — but it proves the ECS
// data path + parallel systems run live on real scene data, and it is the
// scaffold the later authoritative switch (rendering reads ECS) builds on.
//
// Pimpl so this header pulls in neither EnTT nor the ECS headers — main.cpp
// stays free of the C++20 EnTT include cost.

#include "object_text.h"   // ObjectGameplay

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

#include <glm/fwd.hpp>

namespace schizo::scene { class Scene; class Entity; class Transform; }
namespace schizo::ecs   { class World; class GameplayEventBus; class TimerManager; struct SocialState; struct LogicGraph; }  // fwd (keeps EnTT out of includers)

namespace schizo::editor {

// Sentinel for "this OOP entity has no ECS entity yet" (not synced).
inline constexpr uint32_t kNoEcsEntity = 0xFFFFFFFFu;

class EcsSceneBridge final : public ObjectGameplay {
public:
    EcsSceneBridge();
    ~EcsSceneBridge() override;

    EcsSceneBridge(const EcsSceneBridge&) = delete;
    EcsSceneBridge& operator=(const EcsSceneBridge&) = delete;

    // Rebuild the shadow world from the scene's active entities (mirroring each
    // one's LOCAL transform), then run the transform -> LocalToWorld system in
    // parallel. Cheap and side-effect-free w.r.t. the scene; safe every frame.
    void sync_and_run(const std::shared_ptr<schizo::scene::Scene>& scene);

    // --- Authoritative gameplay-ECS access (F1) ---
    // The persistent ECS world. Gameplay components added to an entity here
    // SURVIVE the per-frame sync (it reuses entities + only rewrites Transform/
    // MeshRenderer), so this is the authoritative home for gameplay state.
    schizo::ecs::World& world();

    // Advance the whole per-frame gameplay tick by dt (G0): active effects
    // (DoTs, buffs, timed tags) + ability cooldowns + trigger-volume overlap
    // (publishes enter/exit events) + timers, then flushes the event bus. Call
    // once each frame from the editor/runtime update.
    void tick_gameplay(float dt);
    void tick_effects(float dt) { tick_gameplay(dt); }   // back-compat alias

    // The gameplay of one frame of the editor or the game. The rules run in Play
    // only: a scene open for editing is data, and its Regeneration must not change
    // the health you are setting. `paused`: they get no time, but events still
    // arrive (a pause menu's clicks). While editing only events are delivered: an
    // editor extension can send some.
    void update_gameplay(bool playing, bool paused, float dt);

    // Nothing of a Play is left beside the scene's objects: events on their way,
    // timers, the world flags, and what no object stands for (shots in flight,
    // placed buildings, what a loaded game brought along). Called when Play starts,
    // so that it starts the same every time, and at Stop. Not when an online game
    // goes on to its next scene: its flags go along.
    void clear_play();

    // The gameplay event bus + timer manager owned by this world (G0). Anything
    // can subscribe/publish events or schedule timers; both are ticked/flushed by
    // tick_gameplay each frame. Includers that use these also include
    // "ecs/gameplay_events.h" for the full types.
    schizo::ecs::GameplayEventBus& events();
    schizo::ecs::TimerManager&     timers();

    // World flags (G9) — a persistent key->int store shared by the logic graph
    // (Set/Clear/Toggle/On Flag nodes) and scripts (engine.get_flag/set_flag), so
    // visual logic and code can drive each other. Ensures the holder entity.
    int  world_flag(const std::string& key);
    void set_world_flag(const std::string& key, int value);
    // The entity holding the world flags (created when there is none), as a
    // raw ECS id -- saving gives it a SaveId so the flags are saved too.
    uint32_t world_flags_holder();
    // G10 multiplayer-social session state (parties/guilds/trades/leaderboard).
    schizo::ecs::SocialState&      social();

    // --- Scene logic graph (Blueprint-style events -> actions) ---
    schizo::ecs::LogicGraph& logic_graph();     // the scene's graph (edited by the node panel)
    void start_logic();                          // begin executing the graph (on Play)
    void stop_logic();                           // stop executing (on Stop)
    bool logic_running() const;                  // opening another scene stops it too
    void logic_tick(float dt);                   // drive On Tick / On Flag time-based events
    void logic_on_key(int glfw_key);             // feed a key press to On Key nodes
    void logic_on_key_up(int glfw_key);          // feed a key release to On Key Up nodes
    std::string logic_text() const;              // the graph as its .logic file has it; "" when there is none
    bool save_logic(const std::string& path);    // write the graph to a .logic sidecar
    bool load_logic(const std::string& path);    // read a .logic sidecar (empties if missing)
    void clear_logic();                          // a new scene has none

    // --- Demo / testing helpers ---
    // Register a small demo item catalog + a set bonus (idempotent) so the
    // Inventory/Equipment inspectors have real items to work with.
    void seed_demo_content();
    // Scan a directory for *.items data files and register them into the item
    // catalog (F5 authoring path). Returns the number of item defs registered.
    int  load_gameplay_data(const std::string& dir);
    // Write a starter .items template to `path`. Returns false if unwritable.
    bool create_example_items(const std::string& path);
    // Populate the ECS entity mapped to `tf` with a full gameplay loadout
    // (attributes, derived stats, regen, progression, a skill tree, a state
    // machine, a combat actor, an ability, and a starting inventory) so every
    // G0–G4 system can be exercised live from the Inspector. Returns false if the
    // entity hasn't been synced yet. Calls seed_demo_content() first.
    bool make_gameplay_dummy(const schizo::scene::Transform* tf);
    // The stable ECS entity id for an OOP entity (keyed by its Transform, as used
    // during sync), or kNoEcsEntity if it hasn't been synced yet or is switched
    // off. Returned as a raw uint32 so includers need no EnTT. This is what the
    // running game asks; to show, edit or save an object use components_of().
    uint32_t ecs_entity_id(const schizo::scene::Transform* tf) const;

    // Where an object's gameplay components are. An active object has them in
    // world(), on ecs_entity_id(). A switched-off one has no entity there -- no
    // system may find it -- so they wait in a second world, which nothing ticks,
    // and go back when it is switched on. So do those of a new object until the
    // next sync. Nothing for an object that is not in the scene.
    // `make`: one that has none waiting yet gets a place to put them.
    struct Place {
        schizo::ecs::World* world  = nullptr;
        uint32_t            entity = kNoEcsEntity;
        explicit operator bool() const { return world != nullptr; }
    };
    Place components_of(const schizo::scene::Entity& object, bool make = false);
    // How many objects have components waiting (switched off, or deleted but
    // still in the undo history).
    size_t waiting_count() const;

    // --- Gameplay-component persistence (F3) ---
    // Save/load every scene entity's AUTHORABLE ECS components to a sidecar file,
    // keyed by the entity's PERMANENT ID ("OBJECT x4556123987"). Files up to 0.9.48
    // go by the entity's place in the scene ("ENTITY 5") and still load. Generic
    // over the authorable-components registry via reflection — no per-component
    // code. This is F3 and the seed of game-save (G9).
    //
    // Switched-off objects are in the file too ("OBJECT x4556123987 off"). `for_play`
    // keys it by GetId() instead, for the state Stop puts back: what Play made has
    // no permanent ID.
    //
    // A component this version does not know, and fields that a known one has
    // gained, are kept with the object and written back (kept_text.h).
    // False if it could not be written completely. A scene is saved with
    // write_gameplay(), together with its other files: see EditorScene.
    void write_gameplay(std::ostream& out, const std::shared_ptr<schizo::scene::Scene>& scene, bool for_play = false);
    bool save_gameplay(const std::shared_ptr<schizo::scene::Scene>& scene, const std::string& path, bool for_play = false);
    // Syncs first (to create ECS entities). Afterwards the scene's objects have
    // what the file says and nothing else: what Play put on them is gone, running
    // effects included.
    bool load_gameplay(const std::shared_ptr<schizo::scene::Scene>& scene, const std::string& path);

    // --- Copies of objects (object_text.h) ---
    // The same lines as in the .gameplay file, for one object, and back onto others.
    // What cannot be given -- unknown, or the object is in no scene of this bridge --
    // stays with the object as text.
    std::vector<std::string> components(const schizo::scene::Entity& object) override;
    void give(const std::vector<Components>& all, bool copies) override;

    // --- Prefabs (F4) ---
    // Capture an object's authorable components into a `.prefab` file (a template).
    // Returns false if it has no gameplay components / isn't synced.
    bool save_entity_prefab(const schizo::scene::Entity& object, const std::string& path);
    // Load a `.prefab` and apply its components onto an entity — the instantiate
    // step of spawning. The caller creates the OOP entity + syncs first.
    bool apply_prefab_file(const schizo::scene::Transform* tf, const std::string& path);

    // Authoritative read path (Stage 1.4 step 2): the ECS-computed world matrix
    // for the OOP entity owning `tf`, or nullptr if it wasn't in the last
    // sync (callers fall back to the OOP matrix). Valid until the next
    // sync_and_run. `tf` is the key used during sync (Entity::GetTransform()).
    const glm::mat4* world_matrix(const schizo::scene::Transform* tf) const;

    // Save the live shadow world to a snapshot blob and reload it into a temp
    // world (Stage 0.5 step 5). Returns true if the reload matches; reports the
    // blob size and reloaded entity count. Proves world snapshot save/load
    // works on real scene data.
    bool snapshot_selfcheck(size_t& out_bytes, size_t& out_reloaded_entities) const;

    // Single-pass ECS draw collection over the live shadow scene (Stage 1.4):
    // every entity with LocalToWorld + MeshRenderer -> one DrawRecord. Returns
    // the draw count; out_ms = wall time of the parallel pass.
    size_t collect_scene_draws(double& out_ms) const;

    // Synthetic benchmark: build `n` throwaway entities and run one parallel
    // draw-collect pass. Demonstrates the Stage 1.4 acceptance (100k entities,
    // single parallel pass, under budget) live in the real build.
    static size_t draw_benchmark(size_t n, double& out_ms);

    // --- Proof / stats from the most recent sync_and_run ---
    size_t entity_count()     const { return entity_count_; }     // shadow entities
    size_t matrices_written() const { return matrices_written_; } // system outputs
    size_t checked()          const { return checked_; }          // entities verified
    // Entities whose ECS-computed world matrix (parallel TRS + hierarchy
    // resolve) equals the OOP Transform::GetWorldMatrix() within epsilon. A
    // full match validates the whole path: reflected components -> world
    // storage -> parallel system math -> parent propagation.
    size_t verified()         const { return verified_; }
    // The most recent FULL verification (every entity), kept until the next
    // one. checked()/verified() describe this sync, which in steady state
    // checks a rotating 1/32 slice -- so a one-time "N/N match" report has to
    // read these, or it reports whatever slice its frame happened to get.
    size_t full_checked()     const { return full_checked_; }
    size_t full_verified()    const { return full_verified_; }
    // Persistence reconciliation counts for the most recent sync: entities
    // newly created, reused from the prior frame, and destroyed (no longer
    // active). reused>0 proves shadow entities now persist across frames.
    size_t created()          const { return created_; }
    size_t reused()           const { return reused_; }
    size_t destroyed()        const { return destroyed_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    // One such line. `keep`: what this version does not know of it stays with the object.
    void put_component(schizo::scene::Entity& object, const std::string& line, bool keep);

    size_t entity_count_     = 0;
    size_t matrices_written_ = 0;
    size_t checked_          = 0;
    size_t verified_         = 0;
    size_t full_checked_     = 0;
    size_t full_verified_    = 0;
    size_t created_          = 0;
    size_t reused_           = 0;
    size_t destroyed_        = 0;
};

}  // namespace schizo::editor
