#pragma once

#include "entity.h"
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>

namespace schizo::scene {

// ============================================================================
// Dry Volume Component (W6.2)
// ============================================================================
//
// A box or an ellipsoid that water stays out of: a boat's hull, a cave mouth
// under a lake, a diving bell, a cellar below the waterline. The entity's
// transform places, turns and scales it (`size_` is the box's full extent, or
// the ellipsoid's diameters, before the entity's scale); parent it to a boat
// and the hole moves with it.
//
// The water's surface is not drawn inside it, and in Play there is no water
// inside it (no swimming, no buoyancy, no current). It does not change the
// water map or the field (shores, depth, currents stay as they were).

class DryVolumeComponent final : public Component {
public:
    enum class Shape { Box = 0, Ellipsoid = 1 };

    DryVolumeComponent() = default;
    virtual ~DryVolumeComponent() = default;

    Shape GetShape() const { return shape_; }
    void  SetShape(Shape s) { MarkChanged(); shape_ = s; }

    /// Full extent (m) before the entity's scale; an ellipsoid's diameters.
    const glm::vec3& GetSize() const { return size_; }
    void SetSize(const glm::vec3& s) { MarkChanged(); size_ = glm::max(s, glm::vec3(0.05f)); }

private:
    Shape     shape_ = Shape::Box;
    glm::vec3 size_  = glm::vec3(4.0f, 2.0f, 8.0f);
};

namespace water {

/// A dry volume in the world, as the water uses it: `to_unit` takes a world
/// point into the shape's own space, where the box is -1..1 on each axis and
/// the ellipsoid the unit sphere.
struct DryShape {
    glm::mat4 to_unit{1.0f};
    bool      ellipsoid = false;
};

/// From the entity's world matrix and the component's size.
inline DryShape make_dry_shape(const glm::mat4& world, const glm::vec3& size, bool ellipsoid) {
    glm::mat4 m = world;
    for (int a = 0; a < 3; ++a) m[a] *= 0.5f * std::max(size[a], 0.05f);
    DryShape d;
    d.to_unit = glm::inverse(m);
    d.ellipsoid = ellipsoid;
    return d;
}

/// Whether a world point is inside (the water is not there).
inline bool dry_contains(const DryShape& d, const glm::vec3& p) {
    const glm::vec3 q = glm::vec3(d.to_unit * glm::vec4(p, 1.0f));
    if (d.ellipsoid) return glm::dot(q, q) < 1.0f;
    return std::abs(q.x) < 1.0f && std::abs(q.y) < 1.0f && std::abs(q.z) < 1.0f;
}

}  // namespace water

} // namespace schizo::scene
