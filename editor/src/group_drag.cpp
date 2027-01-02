#include "group_drag.h"

#include "entity.h"
#include "scene.h"
#include "terrain_component.h"
#include "transform.h"
#include "water_component.h"

#include <cmath>
#include <cstdint>
#include <unordered_set>
#include <utility>

namespace schizo::editor {

using scene::Entity;
using scene::Scene;

LocalPlace LocalPlace::of(const Entity& object) {
    const auto& t = *object.GetTransform();
    return {t.GetLocalPosition(), t.GetLocalRotation(), t.GetLocalScale()};
}

void LocalPlace::put(Entity& object, const glm::vec3& moved) const {
    auto& t = *object.GetTransform();
    t.SetLocalPosition(object.GetParent() ? position : position + moved);
    t.SetLocalRotation(rotation);
    t.SetLocalScale(scale);
}

bool LocalPlace::other_than(const LocalPlace& p) const {
    constexpr float eps = 1e-5f;
    return glm::length(position - p.position) > eps || glm::length(scale - p.scale) > eps ||
           std::fabs(std::fabs(glm::dot(rotation, p.rotation)) - 1.0f) > eps;
}

static GroupDrag::One one(const Entity& o) {
    const auto& t = *o.GetTransform();
    return {o.GetId(), LocalPlace::of(o), t.GetWorldPosition(), t.GetLocalScale(), t.GetWorldRotation()};
}

void GroupDrag::begin(const Scene& scene, const Selection& selected) {
    others_.clear();
    const auto main = scene.GetEntityById(selected);
    if (!main) return;
    main_ = one(*main);
    for (const auto& o : top_objects(scene, selected)) {
        bool above = o == main;
        for (auto p = main->GetParent(); p && !above; p = p->GetParent()) above = p == o;
        if (!above) others_.push_back(one(*o));
    }
}

void GroupDrag::follow(Scene& scene) const {
    const auto main = others_.empty() ? nullptr : scene.GetEntityById(main_.id);
    if (!main) return;
    const One       now = one(*main);
    const glm::quat turn = glm::normalize(now.rotation * glm::inverse(main_.rotation));
    glm::vec3       grown(1.0f);
    for (int a = 0; a < 3; ++a)
        if (std::abs(main_.scale[a]) > 1e-6f) grown[a] = now.scale[a] / main_.scale[a];
    for (const One& o : others_) {
        const auto object = scene.GetEntityById(o.id);
        if (!object) continue;
        auto& t = *object->GetTransform();
        t.SetWorldPosition(now.position + turn * (o.position - main_.position));
        t.SetWorldRotation(glm::normalize(turn * o.rotation));
        t.SetLocalScale(o.scale * grown);
    }
}

std::vector<GroupDrag::One> GroupDrag::end() { return std::exchange(others_, {}); }

std::vector<uint32_t> objects_in_frame(const Scene& scene, const glm::mat4& view_proj, const glm::vec2& picture, glm::vec2 a, glm::vec2 b, float farthest) {
    const glm::vec2 low = glm::min(a, b), high = glm::max(a, b);
    std::unordered_set<uint32_t> in;
    std::vector<uint32_t>        out;
    for (const auto& e : scene.GetEntities()) {
        if (!e || !e->IsActiveInHierarchy()) continue;
        const Entity& o = *e;
        const glm::vec4 clip = view_proj * glm::vec4(o.GetTransform()->GetWorldPosition(), 1.0f);
        if (clip.w <= 0.0f || clip.w > farthest) continue;
        const glm::vec2 at = (glm::vec2(clip.x, -clip.y) / clip.w * 0.5f + 0.5f) * picture;      // (y up, as glm makes it)
        if (at.x < low.x || at.y < low.y || at.x > high.x || at.y > high.y) continue;
        if (o.GetComponent<scene::TerrainComponent>() || o.GetComponent<scene::WaterComponent>()) continue;
        in.insert(o.GetId());
        out.push_back(o.GetId());
    }
    std::erase_if(out, [&](uint32_t id) {
        for (auto p = scene.GetEntityById(id)->GetParent(); p; p = p->GetParent())
            if (in.count(p->GetId())) return true;
        return false;
    });
    return out;
}

}  // namespace schizo::editor
