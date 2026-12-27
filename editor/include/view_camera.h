#pragma once

// ============================================================================
// The camera the picture is seen through, made in one place. The frame itself,
// the handles and lines over it and the labels of things to pick up all ask
// here, so they lie on each other whatever the game does with its camera.
// ============================================================================

#include <vector>

#include <glm/glm.hpp>

struct EditorState;   // editor_state.h

namespace schizo::editor {

struct ViewCamera {
    glm::vec3 position{0.0f};
    glm::mat4 view{1.0f};
    glm::mat4 proj{1.0f};   ///< as glm makes it: y up, depth -1 .. 1
};

/// The game's camera in Play (its lens, the zoom of aiming, the shake of an
/// explosion), else the editor's. `aspect`: the picture's width / height.
ViewCamera view_camera(const EditorState& st, float aspect);

/// In Play, where the player of this program is and those of the others: what is near them has to
/// be there as well as what is near the camera.
std::vector<glm::vec3> player_places(EditorState& st);

}  // namespace schizo::editor
