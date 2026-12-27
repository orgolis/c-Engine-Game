#include "play_step.h"

#include <spdlog/spdlog.h>

#include "ability_objects.h"
#include "ecs/gameplay_ability_cast.h"
#include "ecs/gameplay_movement.h"
#include "ecs/gameplay_tags.h"
#include "ecs/world.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "physics_ray.h"
#include "game_texts.h"
#include "play_save.h"                   // play_message, play_camera_shake
#include "play_test_host.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "script_api_editor.h"
#include "script_system.h"
#include "transform.h"

#include <cmath>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {
/// A component of the player, or null.
template <typename T>
const T* of_player(const ScenePlaybackManager& play, EcsSceneBridge& bridge) {
    const auto* player = play.GetPlayerEntity();
    const uint32_t id  = player ? bridge.ecs_entity_id(player->GetTransform()) : kNoEcsEntity;
    const auto e = static_cast<schizo::ecs::Entity>(id);
    return id != kNoEcsEntity && bridge.world().valid(e) ? bridge.world().try_get<T>(e) : nullptr;
}
}  // namespace

bool StartPlayWorld(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge* bridge, ScenePlaybackManager& play,
                    schizo::ai::NavMesh& navmesh, NavBakeStats& stats) {
    if (bridge) bridge->clear_play();
    for (const auto& wrong : game_texts().read()) spdlog::warn("[texts] {}", wrong);   // edited since the last time
    play_message() = {};          // its time counts from the start of Play
    play_camera_shake() = 0.0f;
    { GWS_PROFILE_ZONE("play.navmesh_bake"); bake_navmesh_for_play(scene, navmesh, stats); }
    { GWS_PROFILE_ZONE("play.start_playback"); return play.StartPlayback(scene); }
}

bool PlayerIsStunned(const ScenePlaybackManager& play, EcsSceneBridge& bridge) {
    const auto* tags = of_player<schizo::ecs::GameplayTags>(play, bridge);
    return tags && tags->has("status.stunned");
}

void SetPlayerMoves(ScenePlaybackManager& play, EcsSceneBridge& bridge) {
    const auto* own = of_player<schizo::ecs::Movement>(play, bridge);
    play.SetPlayerMovementSettings(own ? own->settings : schizo::ecs::MovementSettings{});
    // Surfaces tagged surface.climbable can be climbed.
    play.SetClimbableQuery([&play, &bridge](uint32_t body_of) {
        const auto scene  = play.PlayedScene();
        const auto object = scene ? scene->GetEntityById(body_of) : nullptr;
        if (!object) return false;
        const uint32_t id = bridge.ecs_entity_id(object->GetTransform());
        const auto e = static_cast<schizo::ecs::Entity>(id);
        if (id == kNoEcsEntity || !bridge.world().valid(e)) return false;
        const auto* tags = bridge.world().try_get<schizo::ecs::GameplayTags>(e);
        return tags && tags->has("surface.climbable");
    });
}

void SetPlayerBonuses(ScenePlaybackManager& play, EcsSceneBridge& bridge) {
    if (!play.GetPlayerEntity()) return;
    const auto* a = of_player<schizo::ecs::AttributeSet>(play, bridge);
    play.SetMoveBonus(schizo::ecs::bonus_stat(a, "MoveSpeed"), static_cast<int>(std::lround(schizo::ecs::bonus_stat(a, "ExtraJumps"))),
                      schizo::ecs::bonus_stat(a, "WalkSpeed"));
}

void StepAbilities(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play,
                   schizo::ai::NavMesh& navmesh, NavBakeStats& stats, float dt, bool places_objects,
                   std::vector<schizo::ecs::AbilityImpact>* impacts, std::vector<schizo::ecs::AbilityFlight>* flights) {
    const schizo::ecs::WorldRayFn level = physics_world_ray(play.GetPhysicsWorld());
    schizo::ecs::tick_ability_shots(bridge.world(), dt, &level, &bridge.events(), impacts, flights,
                                    [&](schizo::ecs::Entity e) { return ability_object_ray(e, bridge, play); });
    // Somebody was placed who walks, and there is no navmesh yet.
    if (places_objects && tick_ability_objects(scene, bridge, play, dt) && navmesh.empty()) stats = bake_navmesh_from_scene(scene, navmesh);
}

void LetUiTakeInput(ScenePlaybackManager& play, const ShownUi& ui) {
    play.SetGamePaused(ui.pauses);
    static bool released_for_ui = false;
    const bool modal = ui.modal || ui.blocks_input;
    if (modal && play.IsCursorCaptured()) { play.SetCursorCaptured(false); released_for_ui = true; }
    if (!modal && released_for_ui) {
        released_for_ui = false;
        if (!ui.mouse_stays_free) play.SetCursorCaptured(true);
    }
    play.SetUiHasInput(modal && ui.listens);
}

void RegisterScriptHosts(ScriptSystem& scripts) {
    scripts.register_host(".py", make_python_host());
    if (auto cpp = make_cpp_host()) {
        scripts.register_host(".cpp", std::move(cpp));
        scripts.register_host(".cc", make_cpp_host());
    }
    if (auto cs = make_cs_host()) scripts.register_host(".cs", std::move(cs));
    // Logic graphs: a ".lgraph" visual script on a Script component runs
    // through the same lifecycle as the text backends.
    scripts.register_host(".lgraph", make_logic_host());
}

void BeginScripts(EditorScriptCtx& ctx, const std::shared_ptr<schizo::scene::Scene>& scene, ScenePlaybackManager* play,
                  EcsSceneBridge* bridge, float dt, double& time) {
    if (!play || !play->IsPlaying()) time = 0.0;
    else if (!play->IsPaused())      time += dt;     // script time stands still while paused
    ctx.scene    = scene;
    ctx.playback = play;
    ctx.bridge   = bridge;                           // gameplay ECS (G0–G4) for scripts
    ctx.dt       = play && play->IsGamePaused() ? 0.0f : dt;   // for continuous calls (e.g. drive)
    ctx.test_holds = play_test().running() ? [](int code) { return play_test().holds(code); } : std::function<bool(int)>();
    ++ctx.frame;                                     // one event-feed page per frame
}

void RunScripts(ScriptSystem& scripts, ScriptApi& api, const EditorScriptCtx& ctx, double time, bool allowed) {
    api.dt   = ctx.dt;
    api.time = time;
    const bool playing = ctx.playback && ctx.playback->IsPlaying();
    if (playing && ctx.playback->IsPaused()) return;
    scripts.update(ctx.scene, playing && allowed, ctx.dt, api);
}

void SyncGameplay(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge& bridge) {
    GWS_PROFILE_ZONE("ecs_sync");
    bridge.sync_and_run(scene);
}

void StepGameplay(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge& bridge, const ScenePlaybackManager* play, float dt) {
    const bool playing = play && play->IsPlaying();
    { GWS_PROFILE_ZONE("gameplay_tick");             // effects, abilities, triggers, timers, events
      bridge.update_gameplay(playing, play && (play->IsPaused() || play->IsGamePaused()), dt); }
    if (!playing) return;
    bridge.world_flags_holder();                     // the flags have a holder, also before the first is set
    if (scene) play_test().judge(*scene);
}

}  // namespace schizo::editor
