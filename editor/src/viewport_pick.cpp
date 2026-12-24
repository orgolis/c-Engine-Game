#include "viewport_pick.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "entity.h"
#include "scene.h"
#include "terrain_component.h"
#include "viewport_camera.h"

namespace schizo::editor {
using scene::Entity;
using scene::Scene;
using scene::TerrainComponent;

std::shared_ptr<Entity> PickEntityAt(const std::shared_ptr<Scene>& scene, const ViewportCamera& camera,
                                     float x, float y, float width, float height, float* distance) {
    if (!scene || width <= 0.0f || height <= 0.0f) return nullptr;
    if (x < 0.0f || y < 0.0f || x >= width || y >= height) return nullptr;
    const auto [from, direction] = camera.GetPickingRay(x, y, width, height);

    std::shared_ptr<Entity> closest;
    float best = std::numeric_limits<float>::max();
    for (const auto& entity : scene->GetEntities()) {
        if (!entity) continue;
        const glm::vec3 at = entity->GetTransform()->GetWorldPosition(), half = entity->GetTransform()->GetLocalScale() * 0.5f;
        const float d = ViewportCamera::RayAABBIntersection(from, direction, at - half, at + half);
        if (d > 0.0f && d < best) {
            best = d;
            closest = entity;
        }
    }
    if (distance && closest) *distance = best;
    return closest;
}

std::shared_ptr<Entity> DropTargetAt(const std::shared_ptr<Scene>& scene, const ViewportCamera& camera,
                                     float x, float y, float width, float height) {
    if (!scene || width <= 0.0f || height <= 0.0f) return nullptr;
    float reach = camera.GetViewDistance();
    const auto object = PickEntityAt(scene, camera, x, y, width, height, &reach);
    const auto [from, direction] = camera.GetPickingRay(x, y, width, height);
    std::shared_ptr<Entity> terrain;
    GroundHit(scene, from, direction, reach, &terrain);
    return terrain ? terrain : object;
}

// Metres along the ray to a terrain, -1 for none; `from` counts from the terrain's middle.
//
// The steps grow with the distance (a far hit needs no centimetre accuracy) and the one that goes
// through the surface is refined, so a ray of 25 km costs some thousand height samples. Only from
// above does it meet the ground: what has passed under the terrain's edge or through a hole goes on.
static float terrain_hit(const TerrainComponent& ground, const glm::vec3& from, const glm::vec3& direction, float max_distance) {
    const float half = ground.GetSize() * 0.5f, cell = ground.CellSize();
    float begin = 0.0f, end = max_distance;   // the part over the terrain's square
    for (const int axis : {0, 2}) {
        if (std::abs(direction[axis]) < 1e-6f) {
            if (std::abs(from[axis]) > half) return -1.0f;
            continue;
        }
        const float a = (-half - from[axis]) / direction[axis], b = (half - from[axis]) / direction[axis];
        begin = std::max(begin, std::min(a, b));
        end = std::min(end, std::max(a, b));
    }
    if (begin >= end) return -1.0f;
    const auto over_it = [&](float t) {
        const glm::vec3 p = from + direction * t;
        return p.y > ground.SampleHeightLocal(std::clamp(p.x, -half, half), std::clamp(p.z, -half, half));
    };
    bool over = over_it(begin);
    for (float t = begin; t < end;) {
        const float before = t;
        t = std::min(end, t + std::max({0.05f, cell * 0.5f, t * 0.004f}));
        const bool now = over_it(t);
        if (over && !now) {
            float a = before, b = t;
            for (int i = 0; i < 12; ++i) { const float m = 0.5f * (a + b); (over_it(m) ? a : b) = m; }
            const glm::vec3 p = from + direction * b;
            if (!ground.HasHole(static_cast<int>((p.x + half) / cell), static_cast<int>((p.z + half) / cell))) return b;
        }
        over = now;
    }
    return -1.0f;
}

float GroundHit(const std::shared_ptr<Scene>& scene, const glm::vec3& from, const glm::vec3& direction,
                float max_distance, std::shared_ptr<Entity>* terrain) {
    float best = -1.0f;
    if (terrain) terrain->reset();
    if (scene) {
        for (const auto& e : scene->GetEntities()) {
            const auto ground = e ? e->GetComponent<TerrainComponent>() : nullptr;
            if (!ground) continue;
            const float t = terrain_hit(*ground, from - e->GetTransform()->GetWorldPosition(), direction, best > 0.0f ? best : max_distance);
            if (t < 0.0f) continue;
            best = t;
            if (terrain) *terrain = e;
        }
    }
    if (best < 0.0f && direction.y < -1e-4f) {
        const float t = -from.y / direction.y;
        if (t > 0.0f && t < max_distance) best = t;
    }
    return best;
}

float HeightOverGround(const std::shared_ptr<Scene>& scene, const glm::vec3& point) {
    float height = 0.0f;
    bool any = false;
    if (scene) {
        for (const auto& e : scene->GetEntities()) {
            const auto ground = e ? e->GetComponent<TerrainComponent>() : nullptr;
            if (!ground) continue;
            const glm::vec3 base = e->GetTransform()->GetWorldPosition(), p = point - base;
            const float half = ground->GetSize() * 0.5f;
            if (p.x < -half || p.x > half || p.z < -half || p.z > half) continue;
            const float here = base.y + ground->SampleHeightLocal(p.x, p.z);
            height = any ? std::max(height, here) : here;
            any = true;
        }
    }
    return std::max(0.0f, point.y - height);
}

}  // namespace schizo::editor
