#pragma once

// ============================================================================
// The parts of a frame of Play that need no window and no renderer, in the order
// they come in. The editor's main loop calls them between its own parts, and the
// headless run (tools/headless/play_scenario.cpp) calls them alone: a rule that
// lives here is the same in both.
// ============================================================================

#include "nav_bake.h"
#include "script_api.h"

#include <memory>
#include <vector>

namespace schizo::scene { class Scene; }
namespace schizo::ecs { struct AbilityImpact; struct AbilityFlight; }

namespace schizo::editor {

class EcsSceneBridge;
class ScenePlaybackManager;
class ScriptSystem;
struct EditorScriptCtx;

/// The world of a new Play: no gameplay left over, a navmesh of the ground as it is
/// now, the physics. False: there is no player, or it could not be set up (the log).
bool StartPlayWorld(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge* bridge, ScenePlaybackManager& play,
                    schizo::ai::NavMesh& navmesh, NavBakeStats& stats);

/// A stunned player's keys do nothing.
bool PlayerIsStunned(const ScenePlaybackManager& play, EcsSceneBridge& bridge);

/// How the player moves this frame: its Movement component, and what it can climb.
void SetPlayerMoves(ScenePlaybackManager& play, EcsSceneBridge& bridge);

/// The player's movement bonuses (MoveSpeed, ExtraJumps: passives, buffs).
void SetPlayerBonuses(ScenePlaybackManager& play, EcsSceneBridge& bridge);

/// Abilities in flight (a firebolt, a spit, a grenade) move and take effect where they
/// land; what abilities put into the world comes and goes. `places_objects`: not for a
/// player in somebody else's game. What flew and what landed is for the picture.
void StepAbilities(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge& bridge, ScenePlaybackManager& play,
                   schizo::ai::NavMesh& navmesh, NavBakeStats& stats, float dt, bool places_objects = true,
                   std::vector<schizo::ecs::AbilityImpact>* impacts = nullptr, std::vector<schizo::ecs::AbilityFlight>* flights = nullptr);

/// What a shown document does to Play: it can stop the game, and a modal one frees
/// the mouse for its buttons until the last of them goes. `mouse_stays_free`: the
/// player let go of it (Esc). `listens`: the keys go to this Play, not elsewhere.
struct ShownUi {
    bool pauses = false, modal = false, blocks_input = false, listens = true, mouse_stays_free = false;
};
void LetUiTakeInput(ScenePlaybackManager& play, const ShownUi& ui);

/// The languages scripts are written in.
void RegisterScriptHosts(ScriptSystem& scripts);

/// What scripts see this frame. `time`: how long the scripts of this Play have run.
void BeginScripts(EditorScriptCtx& ctx, const std::shared_ptr<schizo::scene::Scene>& scene, ScenePlaybackManager* play,
                  EcsSceneBridge* bridge, float dt, double& time);
/// Runs them. A paused game runs none; called without Play it lets go of them.
void RunScripts(ScriptSystem& scripts, ScriptApi& api, const EditorScriptCtx& ctx, double time, bool allowed);

/// The rules, at the end of the frame: the scene's places into the gameplay world,
/// one frame of gameplay, events. Then the test that watches, if there is one.
void SyncGameplay(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge& bridge);
void StepGameplay(const std::shared_ptr<schizo::scene::Scene>& scene, EcsSceneBridge& bridge, const ScenePlaybackManager* play, float dt);

}  // namespace schizo::editor
