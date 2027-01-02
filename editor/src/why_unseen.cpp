#include "why_unseen.h"

#include "assets/material_desc.h"
#include "entity.h"
#include "entity_factory.h"
#include "fog_volume_component.h"
#include "light_component.h"
#include "mesh_renderer_component.h"
#include "particle_emitter_component.h"
#include "save_files.h"           // disk_path
#include "scene.h"
#include "skinned_mesh_component.h"
#include "terrain_component.h"
#include "transform.h"
#include "viewport_camera.h"
#include "water_component.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <system_error>
#include <utility>

namespace schizo::editor {

using scene::Entity;
using scene::Scene;

namespace {

bool there(const std::string& file) {
    std::error_code no;
    return std::filesystem::exists(scene::disk_path(file), no);
}

std::string metres(float m) {
    char text[32];
    std::snprintf(text, sizeof text, m < 10.0f ? "%.1f m" : "%.0f m", static_cast<double>(m));
    return text;
}

void look_at(ViewportCamera& camera, const glm::vec3& place, float size) {
    glm::vec3 along = camera.GetForward();
    if (along.y > -0.2f) along = glm::normalize(glm::vec3(along.x, -0.45f, along.z));
    camera.FlyTo(place - along * std::max(3.0f, size * 2.5f), place);
}

}  // namespace

std::vector<Unseen> why_unseen(const std::shared_ptr<Scene>& scene, const std::shared_ptr<Entity>& object, const ViewportCamera& camera, float aspect) {
    std::vector<Unseen> out;
    if (!scene || !object) return out;
    const Entity& o = *object;
    const auto&   t = *o.GetTransform();

    if (!o.IsActive())
        out.push_back({"It is switched off.", "Switch It On", object, [](Entity& e) { e.SetActive(true); }, {}, {}});
    for (auto p = o.GetParent(); p; p = p->GetParent())
        if (!p->IsActive())
            out.push_back({"It hangs on " + p->GetName() + ", which is switched off.", "Switch On " + p->GetName(), p, [](Entity& e) { e.SetActive(true); }, {}, {}});

    for (auto p = object; p; p = p->GetParent()) {
        const glm::vec3 s = std::as_const(*p).GetTransform()->GetLocalScale();
        if (std::min({std::abs(s.x), std::abs(s.y), std::abs(s.z)}) >= 1e-4f) continue;
        out.push_back({(p == object ? std::string("It") : p->GetName() + ", which it hangs on,") + " has the size zero.", "Give It a Size", p, [](Entity& e) {
            glm::vec3 to = e.GetTransform()->GetLocalScale();
            for (int a = 0; a < 3; ++a) if (std::abs(to[a]) < 1e-4f) to[a] = 1.0f;
            e.GetTransform()->SetLocalScale(to);
        }, {}, {}});
    }

    // ---- is there anything to draw?
    const auto  surface = o.GetComponent<scene::MeshRendererComponent>();
    const auto  terrain = o.GetComponent<scene::TerrainComponent>();
    const auto* mesh    = o.GetMeshComponent();
    const auto* figure  = o.GetSkinnedMeshComponent();
    const auto* sparks  = o.GetParticleEmitterComponent();
    const bool  model   = mesh && !mesh->mesh_path.empty();
    const bool  person  = figure && !figure->gltf_path.empty();
    const bool  other   = terrain || o.GetComponent<scene::WaterComponent>() || o.GetComponent<scene::FogVolumeComponent>() || (sparks && sparks->enabled);
    if (!surface && !model && !person && !other) {
        const bool lamp = o.GetComponent<scene::LightComponent>() != nullptr, below = !o.GetChildren().empty();
        out.push_back({lamp    ? "It is a light: only what it shines on is seen."
                       : below ? "It has nothing to show itself, only the objects below it have."
                               : "It has nothing to show: no surface, no model.",
                       "Give It a Surface", object, [](Entity& e) { e.AddComponent<scene::MeshRendererComponent>(); }, {}, {}});
    }
    if (model && !there(mesh->mesh_path))
        out.push_back({"Its model is not there: " + mesh->mesh_path, "Take the Model Away", object, [](Entity& e) { e.SetMesh({}); }, {}, {}});
    if (person && !there(figure->gltf_path)) out.push_back({"Its character is not there: " + figure->gltf_path, {}, {}, {}, {}, {}});

    const bool its_material = surface && (!model || surface->GetOverrideAssetMaterial());
    if (its_material) {
        gws::assets::MaterialDesc is;
        const bool file = surface->HasMaterial();
        if (file && !gws::assets::load_material(surface->GetMaterialPath(), is))
            out.push_back({"Its material is not there: " + surface->GetMaterialPath(), "Take the Material Away", object,
                           [](Entity& e) { e.GetComponent<scene::MeshRendererComponent>()->SetMaterialPath({}); }, {}, {}});
        else if (file && is.base_color.a < 0.02f && surface->IsTransparent())
            out.push_back({"Its material lets everything through: " + surface->GetMaterialPath(), "Take the Material Away", object,
                           [](Entity& e) { e.GetComponent<scene::MeshRendererComponent>()->SetMaterialPath({}); }, {}, {}});
        if (surface->IsTransparent() && surface->GetColor().a < 0.02f)
            out.push_back({"It is transparent, and lets everything through.", "Make It Solid", object, [](Entity& e) {
                const auto r = e.GetComponent<scene::MeshRendererComponent>();
                glm::vec4  c = r->GetColor();
                c.a = 1.0f;
                r->SetColor(c);
            }, {}, {}});
    }

    // ---- where it is, and where one looks from
    const glm::vec3 at = t.GetWorldPosition(), eye = camera.GetPosition();
    const glm::vec3 scale = glm::abs(t.GetWorldScale());
    const float     size = terrain ? terrain->GetSize() : std::max({scale.x, scale.y, scale.z});
    const float     away = glm::length(at - eye), near_side = std::max(0.0f, away - size);
    const auto      go   = [at, size](ViewportCamera& c) { look_at(c, at, size); };
    if (surface && !terrain && surface->GetMaxViewDistance() > 0.0f && near_side > surface->GetMaxViewDistance())
        out.push_back({"It is only seen up to " + metres(surface->GetMaxViewDistance()) + ", and you are " + metres(away) + " away.", "Show It at Any Distance",
                       object, [](Entity& e) { e.GetComponent<scene::MeshRendererComponent>()->SetMaxViewDistance(0.0f); }, {}, {}});
    if (!terrain) {
        const glm::vec4 clip = camera.GetProjectionMatrix(aspect) * camera.GetViewMatrix() * glm::vec4(at, 1.0f);
        const float     room = clip.w + size * 2.0f;       // a part of it may still be on the picture
        if (near_side > camera.GetViewDistance())
            out.push_back({"It is " + metres(away) + " away, further than the view goes (" + metres(camera.GetViewDistance()) + ").", "Look at It", {}, {}, {}, go});
        else if (clip.w < -size)
            out.push_back({"It is behind you.", "Look at It", {}, {}, {}, go});
        else if (std::abs(clip.x) > room || std::abs(clip.y) > room)
            out.push_back({"It is beside the picture.", "Look at It", {}, {}, {}, go});
        else if (away > 1.0f && size / away < 0.002f)
            out.push_back({"It is " + metres(size) + " large and " + metres(away) + " away: smaller than a dot.", "Look at It", {}, {}, {}, go});
        // Under the ground.
        for (const auto& e : scene->GetEntities()) {
            const auto ground = e && e != object ? std::as_const(*e).GetComponent<scene::TerrainComponent>() : nullptr;
            if (!ground) continue;
            const glm::vec3 here = at - std::as_const(*e).GetTransform()->GetWorldPosition();
            const float     half = ground->GetSize() * 0.5f;
            if (std::abs(here.x) > half || std::abs(here.z) > half) continue;
            const float height = ground->SampleHeightLocal(here.x, here.z);
            if (here.y + size < height)
                out.push_back({"It is " + metres(height - here.y) + " below the ground.", "Lift It onto the Ground", object,
                               [up = height - here.y + scale.y * 0.5f](Entity& x) { x.GetTransform()->SetWorldPosition(x.GetTransform()->GetWorldPosition() + glm::vec3(0.0f, up, 0.0f)); },
                               {}, {}});
        }
    }

    // ---- light
    // (A scene without a light gets one. Only those that are there and do not shine make it dark.)
    bool lamps = false, lit = false;
    for (const auto& e : scene->GetEntities()) {
        const auto l = e && e->IsActiveInHierarchy() ? std::as_const(*e).GetComponent<scene::LightComponent>() : nullptr;
        lamps = lamps || l;
        lit   = lit || (l && l->GetIntensity() > 0.0f);
    }
    const bool glows = surface && surface->GetEmissiveIntensity() > 0.0f && glm::length(surface->GetEmissive()) > 0.0f;
    if (lamps && !lit && !glows && scene->GetSkyIntensity() < 0.02f)
        out.push_back({"Nothing shines: every light of the scene is at zero, and the sky is dark.", "Add a Sun", {}, {},
                       [](const std::shared_ptr<Scene>& s) { scene::EntityFactory::CreateDirectionalLight(s); }, {}});
    return out;
}

}  // namespace schizo::editor
