#pragma once

// ============================================================================
// That an object belongs to a placed prefab: to which file, and to which object in it.
// What follows from it is in the editor (prefab_copies.h).
// ============================================================================

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace schizo::scene {

struct PrefabPart {
    std::string file;                  // from the project's folder: "assets/prefabs/Guard.prefab"
    uint64_t    object = 0;            // its permanent ID in the file
    /// What is different on purpose and does not follow the file, as the scene's file says it:
    /// "LIGHT_INTENSITY", "TRANSFORM_POS#1" for the second number of a value. Up to date when
    /// the scene is opened or saved.
    std::vector<std::string> own;
    /// On the object on top: what the file has and this copy has not, because it was deleted.
    std::vector<uint64_t> gone;
    /// The file as it was when the object last followed it (editor::PrefabVersion). Null right
    /// after opening a scene.
    std::shared_ptr<const void> version;
};

}  // namespace schizo::scene
