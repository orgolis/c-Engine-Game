// Which object a joint goes to. Apart from play_joints.cpp: the Inspector asks it too, and that needs no physics.
#include "play_joints.h"

#include "entity.h"
#include "scene.h"

#include <memory>

namespace schizo::editor {

std::shared_ptr<scene::Entity> joint_partner(const schizo::ecs::ObjectJoint& joint, scene::Scene& scene, const scene::Entity& own) {
    if (!joint.other && joint.other_name.empty()) return nullptr;
    std::shared_ptr<scene::Entity> named;
    const auto look = [&](const std::shared_ptr<scene::Entity>& e) {
        if (!e || e.get() == &own) return false;
        if (joint.other && e->GetPermanentId() == joint.other) { named = e; return true; }
        if (!named && !joint.other_name.empty() && e->GetName() == joint.other_name) named = e;
        return false;
    };
    if (const auto parent = own.GetParent()) {
        if (look(parent)) return named;
        for (const auto& e : parent->GetChildren()) if (look(e)) return named;
    }
    for (const auto& e : own.GetChildren()) if (look(e)) return named;
    if (named) return named;
    if (joint.other) if (auto e = scene.GetEntityByPermanentId(joint.other); e && e.get() != &own) return e;
    auto e = joint.other_name.empty() ? nullptr : scene.GetEntityByName(joint.other_name);
    return e.get() != &own ? e : nullptr;
}

}  // namespace schizo::editor
