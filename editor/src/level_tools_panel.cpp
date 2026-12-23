// ============================================================================
// level_tools_panel — arrays, scatter, splines and greybox in the editor (4.7).
//
// The maths lives in level_tools.h and is tested there. This is the surface:
// which object is copied, and where the copies go.
// ============================================================================
#include "level_tools_panel.h"

#include "level_tools.h"
#include "object_copies.h"
#include "snapping.h"

#include "entity.h"
#include "mesh_renderer_component.h"
#include "scene.h"
#include "transform.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace schizo::editor {

namespace {

/// A copy of `src`, with all it has, at each of the places. Its own rotation and scale
/// count too: a half-size rock scattered at 0.8 gets 0.4, and a post that was turned
/// upright stands upright in every copy.
void place(const std::shared_ptr<scene::Scene>& scene,
           const std::shared_ptr<scene::Entity>& src,
           const std::vector<Placement>& places,
           const SnapSettings& snap,
           ObjectGameplay* gameplay) {
    const scene::Transform& own = *std::as_const(*src).GetTransform();
    const auto copies = copy_beside(scene, {src}, places.size(), gameplay);
    for (size_t i = 0; i < copies.size(); ++i) {
        scene::Transform& t = *copies[i]->GetTransform();
        t.SetLocalPosition(snap.enabled ? snap_position(places[i].position, snap.translate) : places[i].position);
        t.SetLocalRotation(places[i].rotation * own.GetLocalRotation());
        t.SetLocalScale(own.GetLocalScale() * places[i].scale);
    }
}

}  // namespace

void draw_level_tools_panel(bool& open,
                            const std::shared_ptr<scene::Scene>& scene,
                            uint32_t selected_entity_id,
                            const SnapSettings& snap,
                            Spline& spline,
                            ObjectGameplay* gameplay,
                            const AddToScene& add) {
    if (!open) return;

    ImGui::SetNextWindowSize(ImVec2(340.0f, 520.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Level Tools", &open)) { ImGui::End(); return; }

    auto src = scene ? scene->GetEntityById(selected_entity_id) : nullptr;
    if (!src) {
        ImGui::TextDisabled("Select an entity to array, scatter or distribute it.");
    } else {
        ImGui::Text("Source: %s", src->GetName().c_str());
    }
    if (snap.enabled)
        ImGui::TextDisabled("snapping on — placements land on the %.2f grid", snap.translate);
    ImGui::Separator();

    // The source stays selected, for the next one.
    const auto copies = [&](const char* what, const std::vector<Placement>& places) {
        add(what, [&] { place(scene, src, places, snap, gameplay); }, /*select=*/false);
    };

    // ---- array -------------------------------------------------------------
    if (ImGui::CollapsingHeader("Array", ImGuiTreeNodeFlags_DefaultOpen)) {
        static ArrayParams p;
        ImGui::DragInt3("count x/y/z", &p.count_x, 0.1f, 1, 256);
        ImGui::DragFloat3("step", &p.step.x, 0.05f);
        ImGui::Checkbox("centre on source", &p.center);
        if (ImGui::Button("Build array") && src) {
            // The source is one of the array: the first, or with an odd count in the middle
            // when centred. A copy there would stand in it, where nobody sees it.
            const glm::vec3 own = src->GetTransform()->GetLocalPosition();
            auto places = build_array(own, p);
            std::erase_if(places, [&](const Placement& at) { return glm::distance(at.position, own) < 1e-3f; });
            copies("Build array", places);
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%d x %d x %d", p.count_x, p.count_y, p.count_z);
    }

    // ---- scatter -----------------------------------------------------------
    if (ImGui::CollapsingHeader("Scatter")) {
        static ScatterParams p;
        ImGui::DragInt("count", &p.count, 0.2f, 1, 2000);
        ImGui::DragFloat("radius", &p.radius, 0.1f, 0.1f, 1000.0f);
        ImGui::DragFloat("min distance", &p.min_distance, 0.05f, 0.0f, 100.0f);
        ImGui::Checkbox("random yaw", &p.random_yaw);
        ImGui::DragFloatRange2("scale", &p.scale_min, &p.scale_max, 0.01f, 0.01f, 10.0f);
        int seed = static_cast<int>(p.seed);
        if (ImGui::DragInt("seed", &seed, 1.0f, 0, 1000000))
            p.seed = static_cast<uint32_t>(seed < 0 ? 0 : seed);
        ImGui::TextDisabled("the same seed always gives the same layout");

        if (ImGui::Button("Scatter") && src) {
            const auto places = build_scatter(src->GetTransform()->GetLocalPosition(), p);
            copies("Scatter", places);
            if (static_cast<int>(places.size()) < p.count)
                spdlog::info("[level] scatter placed {} of {} — the rest could not "
                             "satisfy min distance {}", places.size(), p.count, p.min_distance);
        }
    }

    // ---- spline ------------------------------------------------------------
    if (ImGui::CollapsingHeader("Spline")) {
        ImGui::Text("%zu control point(s)", spline.size());
        if (ImGui::Button("Add point at selection") && src)
            spline.add_point(src->GetTransform()->GetLocalPosition());
        ImGui::SameLine();
        if (ImGui::Button("Clear")) spline.clear();

        for (size_t i = 0; i < spline.points().size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::DragFloat3("##pt", &spline.points()[i].x, 0.05f);
            ImGui::PopID();
        }

        static int  count = 10;
        static bool align = true;
        ImGui::DragInt("instances", &count, 0.2f, 1, 500);
        ImGui::Checkbox("face along the path", &align);
        if (spline.size() >= 2)
            ImGui::TextDisabled("length ~%.1f units, evenly spaced by arc length",
                                spline.length());
        if (ImGui::Button("Distribute along spline") && src && spline.size() >= 2)
            copies("Distribute along spline", spline.distribute(count, align));
    }

    // ---- greybox -----------------------------------------------------------
    if (ImGui::CollapsingHeader("Greybox", ImGuiTreeNodeFlags_DefaultOpen)) {
        ImGui::TextDisabled("blockout shapes, placed at the origin");
        struct Prim { const char* label; scene::MeshType type; glm::vec3 scale; };
        static const Prim kPrims[] = {
            {"Floor",  scene::MeshType::Cube,     {8.0f, 0.25f, 8.0f}},
            {"Wall",   scene::MeshType::Cube,     {8.0f, 3.0f, 0.25f}},
            {"Block",  scene::MeshType::Cube,     {2.0f, 2.0f, 2.0f}},
            {"Pillar", scene::MeshType::Cylinder, {0.5f, 3.0f, 0.5f}},
            {"Sphere", scene::MeshType::Sphere,   {1.0f, 1.0f, 1.0f}},
        };
        for (size_t i = 0; i < sizeof kPrims / sizeof kPrims[0]; ++i) {
            if (i) ImGui::SameLine();
            if (ImGui::Button(kPrims[i].label) && scene)
                add(std::string("Create ") + kPrims[i].label, [&] {
                    auto e = scene->CreateEntity(kPrims[i].label);
                    // A mid-grey unlit-looking block: greybox geometry should
                    // read as placeholder, not as finished art.
                    e->AddComponent<scene::MeshRendererComponent>(
                        kPrims[i].type, glm::vec4(0.62f, 0.62f, 0.64f, 1.0f));
                    e->GetTransform()->SetLocalScale(kPrims[i].scale);
                }, /*select=*/true);
        }
    }

    ImGui::End();
}

}  // namespace schizo::editor
