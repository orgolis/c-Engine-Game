#pragma once

// ====================
// Model import: one call for OBJ, FBX and USD
// ====================
//
// What the editor draws, what the physics collides with and what the cooker
// bakes come out of this call, so the three cannot disagree about a file.
// glTF is not here: the renderer has a loader of its own for it, with textures
// of every kind and animation, and the cooker has gltf_import.h.
//
// Every importer gives the engine's conventions: metres (an OBJ names no unit
// and is taken as it is), Y up, the front of a triangle counter-clockwise,
// normals of length one, and v = 0 at the TOP of a picture as in glTF. OBJ,
// FBX and USD count from the bottom.

#include "imported_scene.h"

#include <string>

namespace schizo::assets {

/// Is this a file `import_model` reads? By its ending.
bool can_import_model(const std::string& path);

/// Reads a model. False when the file cannot be opened, is damaged or has no
/// geometry in it; `why` then says which. Never throws; may be called from any
/// thread.
bool import_model(const std::string& path, ImportedScene& out, std::string* why = nullptr);

}  // namespace schizo::assets
