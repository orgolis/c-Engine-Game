#include "water_stamp.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "entity.h"
#include "scene.h"
#include "terrain_component.h"
#include "water_component.h"

namespace schizo::editor {
using scene::TerrainComponent;
using scene::WaterComponent;

namespace {
struct Mix {
    uint64_t h = 1469598103934665603ull;
    Mix& operator<<(uint64_t v) {
        h = (h ^ v) * 1099511628211ull;
        h ^= h >> 32;
        return *this;
    }
    Mix& operator<<(const glm::vec3& v) {
        uint32_t bits[3];
        std::memcpy(bits, &v, sizeof(bits));
        return *this << (static_cast<uint64_t>(bits[0]) << 32 | bits[1]) << bits[2];
    }
};
}  // namespace

WaterGround water_ground(scene::Scene& scene) {
    WaterGround out;
    Mix mix;
    bool any = false;
    for (const auto& e : scene.EntitiesWithAny<TerrainComponent>()) {
        const auto ground = e ? e->GetComponent<TerrainComponent>() : nullptr;
        if (!ground || !e->IsActiveInHierarchy()) continue;
        const glm::vec3 at = e->GetTransform()->GetWorldPosition();
        const float half = ground->GetSize() * 0.5f;
        const glm::vec4 own(at.x - half, at.z - half, at.x + half, at.z + half);
        out.rect = any ? glm::vec4(glm::min(glm::vec2(out.rect), glm::vec2(own)), glm::max(glm::vec2(out.rect.z, out.rect.w), glm::vec2(own.z, own.w)))
                       : own;
        any = true;
        // Its version counts its own changes only, so the ID as well: another scene's terrain can be at the same number.
        mix << e->GetId() << ground->Version() << at;
    }
    out.version = any ? mix.h : 0;
    return out;
}

uint64_t settled_water_version(scene::Scene& scene) {
    Mix mix;
    bool any = false;
    for (const auto& e : scene.EntitiesWithAny<TerrainComponent>()) {
        const auto ground = e ? e->GetComponent<TerrainComponent>() : nullptr;
        if (!ground || !e->IsActiveInHierarchy() || !ground->HasSettledFlow()) continue;
        mix << e->GetId() << ground->SettledFlowVersion();
        any = true;
    }
    return any ? std::max<uint64_t>(mix.h, 1) : 0;
}

uint64_t water_stamp(scene::Scene& scene, const WaterGround& ground, uint64_t settled) {
    Mix mix;
    mix << ground.version << settled;
    for (const auto& e : scene.EntitiesWithAny<WaterComponent, TerrainComponent>()) {
        if (!e || !e->IsActiveInHierarchy()) continue;
        const auto terrain = e->GetComponent<TerrainComponent>();
        if (!e->GetComponent<WaterComponent>() && !(terrain && terrain->IsWaterEnabled())) continue;
        // The stamp is one counter for all objects, so the same number is the same object with the
        // same content. It knows nothing about the parents: the place in the world does.
        mix << e->ContentStamp() << e->GetTransform()->GetWorldPosition();
    }
    return std::max<uint64_t>(mix.h, 1);
}

}  // namespace schizo::editor
