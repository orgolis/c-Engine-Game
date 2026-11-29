#pragma once

#include "entity.h"
#include <glm/glm.hpp>
#include <algorithm>

namespace schizo::scene {

// ============================================================================
// Fog Volume Component (0.9.3)
// ============================================================================
//
// A box or a sphere of fog of its own, placed in the scene: mist in a hollow, smoke
// in a hall, a glowing cloud over a pool. The entity's transform places, turns and
// scales it (`size_` is the box's full extent, or the sphere's diameter, before the
// entity's scale). The volumetric (froxel) fog renders it: it scatters the sun, the
// lights, the sky and the light through glass and water like the scene's own fog,
// and adds `glow_` of its own.
//
// Purely visual: it does not block sight or slow anything.

class FogVolumeComponent final : public Component {
public:
    enum class Shape { Box = 0, Sphere = 1 };

    FogVolumeComponent() = default;
    virtual ~FogVolumeComponent() = default;

    Shape GetShape() const { return shape_; }
    void  SetShape(Shape s) { MarkChanged(); shape_ = s; }

    /// Full extent (m) before the entity's scale; a sphere's diameters.
    const glm::vec3& GetSize() const { return size_; }
    void SetSize(const glm::vec3& s) { MarkChanged(); size_ = glm::max(s, glm::vec3(0.05f)); }

    /// What it scatters (white mist, grey smoke, a tint).
    const glm::vec3& GetColor() const { return color_; }
    void SetColor(const glm::vec3& c) { MarkChanged(); color_ = glm::clamp(c, glm::vec3(0.0f), glm::vec3(1.0f)); }

    /// Extinction per metre inside (0.05: a haze you see 20 m into; 1: thick smoke).
    float GetDensity() const { return density_; }
    void  SetDensity(float d) { MarkChanged(); density_ = std::clamp(d, 0.0f, 5.0f); }

    /// Light of its own (linear rgb x intensity): a glowing mist.
    const glm::vec3& GetGlow() const { return glow_; }
    void SetGlow(const glm::vec3& g) { MarkChanged(); glow_ = glm::clamp(g, glm::vec3(0.0f), glm::vec3(100.0f)); }

    /// How soft its boundary is: 0 a hard edge, 1 it fades all the way to the centre.
    float GetEdge() const { return edge_; }
    void  SetEdge(float e) { MarkChanged(); edge_ = std::clamp(e, 0.0f, 1.0f); }

private:
    Shape     shape_   = Shape::Box;
    glm::vec3 size_    = glm::vec3(8.0f, 3.0f, 8.0f);
    glm::vec3 color_   = glm::vec3(1.0f);
    float     density_ = 0.15f;
    glm::vec3 glow_    = glm::vec3(0.0f);
    float     edge_    = 0.3f;
};

} // namespace schizo::scene
