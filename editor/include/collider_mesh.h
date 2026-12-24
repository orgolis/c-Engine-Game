#pragma once

// ====================
// The triangles of a model file, for a Mesh collider
// ====================
//
// What collides has to be what is drawn, so a file is found and read the way
// AssetMeshCache (scene_render_bridge.h) finds and reads it.

#include <glm/glm.hpp>

#include <string>
#include <vector>

namespace schizo::editor {

/// Three corners for every triangle, in the model's own space, each part where the
/// picture shows it. False when the file cannot be read or has no triangles, and the
/// log says why. Several files can be read side by side.
bool collider_triangles(const std::string& path, std::vector<glm::vec3>& out);

}  // namespace schizo::editor
