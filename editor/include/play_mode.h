#pragma once

// ============================================================================
// Play begins and ends here, whoever asks for it: F5, the button in the menu bar, the
// command palette, a test.
// ============================================================================

#include <glm/glm.hpp>

#include <memory>

struct EditorState;                       // editor_state.h
namespace schizo::scene { class Scene; }

void BeginPlayMode(EditorState& st, const std::shared_ptr<schizo::scene::Scene>& scene);
void EndPlayMode(EditorState& st, const std::shared_ptr<schizo::scene::Scene>& scene);
void TogglePlay(EditorState& st);

/// One undo step for the whole drag: when the mouse is let go, and when Play begins
/// or ends meanwhile -- what Play has made of the object is no part of the drag.
void FinishGizmoDrag(EditorState& st);

/// World Streaming has moved the objects of the scene by `shift` (floating origin):
/// everything else that has a place in the world goes along.
void FollowOriginShift(EditorState& st, const glm::vec3& shift);
