#pragma once

// ====================
// The triangles of a model file, for a Mesh collider
// ====================
//
// What collides has to be what is drawn, so a file is found and read the way
// AssetMeshCache (scene_render_bridge.h) finds and reads it.

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace schizo::editor {

/// Three corners for every triangle, in the model's own space, each part where the
/// picture shows it. False when the file cannot be read or has no triangles, and the
/// log says why. Several files can be read side by side.
bool collider_triangles(const std::string& path, std::vector<glm::vec3>& out);

/// The box round them, in the model's own space, from the few lines at the start of the file
/// that say it: a glTF has to. False when the file says nothing (OBJ, FBX and USD do not, a
/// glTF with bones is taken for one); then only its triangles tell. Says nothing in the log.
bool collider_box(const std::string& path, glm::vec3& lo, glm::vec3& hi);

/// The bytes of the file, and its ending after them, when all that a collider is made of is in
/// this one file (a .gltf has its points beside it): the same bytes, the same collider. False
/// when it is not, or cannot be read. Whoever changes what collider_triangles() makes of a file
/// counts kColliderRecipe up.
bool collider_file_bytes(const std::string& path, std::vector<char>& out);
inline constexpr uint32_t kColliderRecipe = 1;

}  // namespace schizo::editor
