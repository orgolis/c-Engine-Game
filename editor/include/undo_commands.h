#pragma once

// ============================================================================
// What the editor puts on its undo stack. Why each entry holds what it holds
// stands with it in undo_commands.cpp.
// ============================================================================

#include "edit_coalescer.h"
#include "terrain_component.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <memory>
#include <vector>

struct EditorState;                                    // editor_state.h
namespace schizo::scene { class Entity; class Scene; }
namespace schizo::editor { class EcsSceneBridge; }

std::shared_ptr<schizo::scene::Entity> FindEntityById(
        const std::shared_ptr<schizo::scene::Scene>& scene, uint32_t id);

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

void PushDeleteEntityCommand(EditorState& editor_state,
                             const std::shared_ptr<schizo::scene::Scene>& scene,
                             const std::shared_ptr<schizo::scene::Entity>& entity);
