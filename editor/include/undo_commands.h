#pragma once

// ============================================================================
// What the editor puts on its undo stack. Why each entry holds what it holds
// stands with it in undo_commands.cpp.
// ============================================================================

#include "edit_coalescer.h"
#include "terrain_component.h"
#include "undo_redo_manager.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct EditorState;                                    // editor_state.h
namespace schizo::scene { class Entity; class Scene; }
namespace schizo::editor { class EcsSceneBridge; }

std::shared_ptr<schizo::scene::Entity> FindEntityById(
        const std::shared_ptr<schizo::scene::Scene>& scene, uint32_t id);

/// Runs `make`, and everything it has added to the scene is one undo step. For
/// whatever makes objects in the editor: menus, tools, dropped files. The first of
/// them is selected (not with `select` false), and in a running game they get their
/// bodies. `with`: another change that belongs to the step; it is made first.
/// Returns the new objects. When there are none, nothing has happened.
std::vector<std::shared_ptr<schizo::scene::Entity>> AddObjects(
        EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene, const std::string& what,
        const std::function<void()>& make, bool select = true,
        std::unique_ptr<schizo::editor::EditorCommand> with = nullptr);

/// Deletes objects with everything below them, as one undo step. `what` names it
/// ("Delete Crate" when empty), `with` as above.
void DeleteObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                   const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects, std::string what = {},
                   std::unique_ptr<schizo::editor::EditorCommand> with = nullptr);

/// Duplicate: a copy of each, with all it has and everything below it, right after its
/// original. One undo step, and the first copy is selected.
void DuplicateObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                      const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects);

/// Copy keeps the objects in the editor as they are now. Paste makes new ones of them, in
/// the same place in the world or as children of `parent`: as often as you like, and in
/// another scene too.
void CopyObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                 const std::vector<std::shared_ptr<schizo::scene::Entity>>& objects);
void PasteObjects(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                  const std::shared_ptr<schizo::scene::Entity>& parent = nullptr);

void PushLogicGraphCommand(EditorState& editor_state,
                           schizo::editor::EcsSceneBridge* bridge,
                           const schizo::editor::CoalescedEdit& edit);

bool PushTerrainStrokeCommand(EditorState& editor_state,
                              const std::shared_ptr<schizo::scene::Scene>& scene,
                              uint32_t entity_id,
                              const std::vector<float>& before_heights,
                              const std::vector<uint8_t>& before_holes);

void PushTerrainStackCommand(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene,
                             uint32_t entity_id, std::vector<schizo::scene::TerrainStamp> before_stamps,
                             std::vector<schizo::scene::TerrainSpline> before_splines, const char* what);

void PushReparentCommand(EditorState& editor_state,
                         const std::shared_ptr<schizo::scene::Scene>& scene,
                         uint32_t child_id,
                         uint32_t old_parent_id,
                         uint32_t new_parent_id);

void PushGizmoTransformCommand(EditorState& editor_state,
                               const std::shared_ptr<schizo::scene::Scene>& scene,
                               uint32_t entity_id,
                               const glm::vec3& before_pos,
                               const glm::quat& before_rot,
                               const glm::vec3& before_scale);

void PushComponentEditCommand(EditorState& editor_state, schizo::editor::CoalescedEdit edit);
