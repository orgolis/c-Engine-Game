#include "world_streaming.h"

#include "camera_component.h"
#include "collider_component.h"
#include "entity.h"
#include "light_component.h"
#include "mesh_renderer_component.h"
#include "scene.h"
#include "script_component.h"
#include "terrain_component.h"
#include "transform.h"
#include "water_component.h"

#include "profiler/profiler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace schizo::editor {
namespace {

using scene::Entity;

enum class Kind { Stays, Each, Goes };      // it stays; each of those below it is asked by itself; it goes with them

float largest(const glm::vec3& v) { return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)}); }

/// What an object is by itself, without those below it.
struct Own {
    bool  stays = false;      // must not go, and nothing that holds it either
    bool  something = false;  // can be seen, heard or touched, or acts at its place
    float reach = 0.0f;       // metres
};

Own own(const Entity& e, const EditorWorldStreaming::Reach& reach) {
    Own o;
    if (e.StaysWhenFar() || e.GetName() == "Player") { o.stays = true; return o; }
    const float size = largest(e.GetTransform()->GetWorldScale());
    for (const auto& c : e.GetComponents()) {
        const scene::Component* p = c.get();
        if (const auto* light = dynamic_cast<const scene::LightComponent*>(p)) {
            if (light->GetType() == scene::LightType::Directional) o.stays = true;
            else o.reach = std::max(o.reach, light->GetRange());
            o.something = true;
        } else if (dynamic_cast<const scene::TerrainComponent*>(p) || dynamic_cast<const scene::WaterComponent*>(p) ||
                   dynamic_cast<const scene::CameraComponent*>(p)) {
            o.stays = true;
        } else if (const auto* box = dynamic_cast<const scene::ColliderComponent*>(p)) {
            o.something = true;
            o.reach = std::max(o.reach, size * std::max(largest(box->GetHalfExtents()), box->GetRadius()));
        } else if (dynamic_cast<const scene::MeshRendererComponent*>(p)) {
            o.something = true;
            o.reach = std::max(o.reach, size * 0.5f);
        } else if (!dynamic_cast<const scene::ScriptComponent*>(p)) {
            o.something = true;
        }
    }
    if (e.GetSkinnedMeshComponent()->active() || e.GetParticleEmitterComponent()->active() || e.GetNpcAgentComponent()->active()) o.something = true;
    if (e.GetMeshComponent()->use_asset_mesh && !e.GetMeshComponent()->mesh_path.empty()) {
        o.something = true;
        // As long as nobody knows how large it is, it could be a mountain.
        if (const float r = reach ? reach(e) : 0.0f; r < 0.0f) o.stays = true;
        else o.reach = std::max(o.reach, r);
    }
    return o;
}

bool any_stays(const Entity& e, const EditorWorldStreaming::Reach& reach) {
    for (const auto& child : e.GetChildren())
        if (child && (own(*child, reach).stays || any_stays(*child, reach))) return true;
    return false;
}

bool any_something(const Entity& e, const EditorWorldStreaming::Reach& reach) {
    for (const auto& child : e.GetChildren())
        if (child && (own(*child, reach).something || any_something(*child, reach))) return true;
    return false;
}

Kind kind_of(const Entity& e, const EditorWorldStreaming::Reach& reach) {
    const Own o = own(e, reach);
    const bool parts = !e.GetChildren().empty();
    if (o.stays || o.reach > EditorWorldStreaming::kLarge) return parts ? Kind::Each : Kind::Stays;
    if (!parts) return o.something ? Kind::Goes : Kind::Stays;
    if (any_stays(e, reach)) return Kind::Each;
    if (!o.something) {
        // Only there to hold others together: a row of houses is not at one place. With a script of its
        // own it is one thing, a door of two wings.
        if (!e.GetComponent<scene::ScriptComponent>()) return Kind::Each;
        if (!any_something(e, reach)) return Kind::Stays;
    }
    return Kind::Goes;
}

void there(Entity& e) {
    e.SetStreamedOut(false);
    for (const auto& child : e.GetChildren()) if (child) there(*child);
}

}  // namespace

glm::vec3 EditorWorldStreaming::update(const std::shared_ptr<scene::Scene>& scene, const std::vector<glm::vec3>& near_to, float beyond,
                                       bool may_rebase, const Reach& reach) {
    if (!enabled_ || !scene || near_to.empty()) return glm::vec3(0.0f);

    put_away_ = 0;
    const float goes = beyond * beyond, comes = goes * (4.0f / 9.0f);
    const auto  ask = [&](auto&& self, Entity& e) -> void {
        const glm::vec3 p = e.GetTransform()->GetWorldPosition();
        float off = INFINITY;
        for (const glm::vec3& who : near_to) off = std::min(off, (p.x - who.x) * (p.x - who.x) + (p.z - who.z) * (p.z - who.z));
        const bool away = e.IsStreamedOut();
        // (Near, or away and still far: nothing to find out. That is nearly all of them.)
        if (away && off > comes) { ++put_away_; return; }
        const bool parts = !e.GetChildren().empty();
        const Kind kind = off > goes || parts ? kind_of(e, reach) : Kind::Goes;
        if (kind == Kind::Goes && off > goes) { e.SetStreamedOut(true); ++put_away_; return; }
        e.SetStreamedOut(false);
        // (What was hung below another one while it was put away has its own mark.)
        for (const auto& child : e.GetChildren())
            if (child) { if (kind == Kind::Each) self(self, *child); else there(*child); }
    };
    for (const auto& e : scene->GetEntities())
        if (e && !e->GetParent()) ask(ask, *e);

    glm::vec3 shift(0.0f);
    if (!may_rebase || !origin_.update(near_to.front(), shift)) return glm::vec3(0.0f);
    for (const auto& e : scene->GetEntities())
        if (e && !e->GetParent()) e->GetTransform()->SetLocalPosition(e->GetTransform()->GetLocalPosition() + shift);
    total_shift_ += shift;
    ++rebases_;
    spdlog::info("[streaming] the world was moved by ({:.0f}, {:.0f}) to keep positions exact", shift.x, shift.z);
    return shift;
}

void EditorWorldStreaming::restore_all(const std::shared_ptr<scene::Scene>& scene) {
    if (scene)
        for (const auto& e : scene->GetEntities()) if (e) e->SetStreamedOut(false);
    put_away_ = 0;
}

glm::vec3 EditorWorldStreaming::bring_home(const std::shared_ptr<scene::Scene>& scene) {
    const glm::vec3 shift = -total_shift_;
    if (shift != glm::vec3(0.0f) && scene)
        for (const auto& e : scene->GetEntities())
            if (e && !e->GetParent()) e->GetTransform()->SetLocalPosition(e->GetTransform()->GetLocalPosition() + shift);
    total_shift_ = glm::vec3(0.0f);
    origin_ = schizo::world::FloatingOrigin{kRebaseBeyond, kSnap};
    return shift;
}

}  // namespace schizo::editor
