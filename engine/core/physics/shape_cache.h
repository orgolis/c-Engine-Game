#pragma once

// Finished collision shapes, kept in a folder from one start to the next (assets/kept_files.h).

#include "assets/kept_files.h"

namespace schizo::physics {

using ShapeCache = gws::assets::KeptFiles;

/// The one the shapes of Mesh colliders go through (PhysicsWorld::make_model_shape).
ShapeCache& collider_cache();

}  // namespace schizo::physics
