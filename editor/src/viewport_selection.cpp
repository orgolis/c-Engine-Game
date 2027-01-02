#include "viewport_selection.h"

#include "diagnostics/crash_handler.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "group_drag.h"
#include "scene.h"
#include "terrain_brushes.h"
#include "terrain_component.h"
#include "viewport_pick.h"
#include "water_component.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using schizo::scene::Entity;
using schizo::scene::Scene;

namespace {

/// The frame that is being drawn: where it began, on the screen.
struct Frame {
    bool   begun = false;
    ImVec2 from;
} frame;

constexpr float kFrameFrom = 6.0f;      // pixels: a click that shakes is no frame

bool one_more() { return ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift; }

std::shared_ptr<Scene> scene_of(const EditorState& st) { return st.editor_scene ? st.editor_scene->GetScene() : nullptr; }

float to_line(ImVec2 p, ImVec2 a, ImVec2 b) {
    const glm::vec2 ab(b.x - a.x, b.y - a.y), ap(p.x - a.x, p.y - a.y);
    const float     t = std::clamp(glm::dot(ap, ab) / std::max(glm::dot(ab, ab), 1e-4f), 0.0f, 1.0f);
    return glm::length(ap - ab * t);
}

/// The box that a click on the object meets (viewport_pick.h): as large as its scale.
void box(ImDrawList& on, const ViewportPicture& picture, const Entity& o, ImU32 colour) {
    const auto&     t = *o.GetTransform();
    const glm::vec3 half = t.GetWorldScale() * 0.5f, at = t.GetWorldPosition();
    const glm::quat turn = t.GetWorldRotation();
    std::optional<ImVec2> corner[8];
    for (int i = 0; i < 8; ++i)
        corner[i] = picture.on_screen(at + turn * (half * glm::vec3(i & 1 ? 1.0f : -1.0f, i & 2 ? 1.0f : -1.0f, i & 4 ? 1.0f : -1.0f)));
    for (int i = 0; i < 8; ++i)
        for (const int axis : {1, 2, 4})
            if (!(i & axis) && corner[i] && corner[i | axis]) on.AddLine(*corner[i], *corner[i | axis], colour, 1.5f);
    if (const auto middle = picture.on_screen(at)) on.AddCircleFilled(*middle, 3.0f, colour);
}

}  // namespace

void SelectInPicture(EditorState& st, const ViewportPicture& picture, ImVec2 at) {
    const auto scene = scene_of(st);
    if (!scene) return;
    frame = {true, at};
    const auto met = schizo::editor::PickEntityAt(scene, st.viewport_camera, at.x - picture.min.x, at.y - picture.min.y, picture.size.x, picture.size.y);
    if (!met) return;
    if (one_more()) st.selected_entity_id.toggle(met->GetId());
    else            st.selected_entity_id = met->GetId();
    gws::diag::breadcrumb("viewport click -> selected entity " + std::to_string(met->GetId()));
}

bool ClickIsForGizmo(const EditorState& st, const ViewportPicture& picture, ImVec2 at) {
    if (!one_more()) return true;
    const auto scene = scene_of(st);
    const auto o     = scene ? scene->GetEntityById(st.selected_entity_id) : nullptr;
    if (!o) return false;
    const auto      middle = o->GetTransform()->GetWorldPosition();
    const bool      own    = st.transform_gizmo.GetMode() == schizo::editor::GizmoMode::Scale;      // its axes are the object's then
    const glm::quat turn   = own ? o->GetTransform()->GetWorldRotation() : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    const auto      from   = picture.on_screen(middle);
    for (int a = 0; a < 3 && from; ++a) {
        glm::vec3 axis(0.0f);
        axis[a] = 3.5f;
        if (const auto to = picture.on_screen(middle + turn * axis); to && to_line(at, *from, *to) < 8.0f) return true;
    }
    return false;
}

void ShowSelection(EditorState& st, const ViewportPicture& picture) {
    const auto  scene = scene_of(st);
    ImDrawList& on    = *ImGui::GetWindowDrawList();
    const ImVec2 end(picture.min.x + picture.size.x, picture.min.y + picture.size.y);
    on.PushClipRect(picture.min, end, true);

    if (scene && st.selected_entity_id.size() > 1) {
        // Of very many the last ones: the lines would be all that is seen.
        const auto  ids   = st.selected_entity_id.all();
        std::size_t drawn = 0;
        for (auto id = ids.rbegin(); id != ids.rend() && drawn < 500; ++id)
            if (const auto o = scene->GetEntityById(*id); o && !std::as_const(*o).GetComponent<schizo::scene::TerrainComponent>() &&
                                                          !std::as_const(*o).GetComponent<schizo::scene::WaterComponent>()) {
                box(on, picture, *o, *id == st.selected_entity_id ? IM_COL32(255, 200, 90, 230) : IM_COL32(120, 190, 255, 200));
                ++drawn;
            }
    }

    if (st.gizmo_dragging || !scene) frame.begun = false;
    if (frame.begun) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const ImVec2 to(std::clamp(mouse.x, picture.min.x, end.x), std::clamp(mouse.y, picture.min.y, end.y));
        const ImVec2 low(std::min(frame.from.x, to.x), std::min(frame.from.y, to.y)), high(std::max(frame.from.x, to.x), std::max(frame.from.y, to.y));
        static bool is_one = false;      // it was large enough once, and may become small again
        is_one = is_one || high.x - low.x > kFrameFrom || high.y - low.y > kFrameFrom;
        if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            if (is_one) {
                on.AddRectFilled(low, high, IM_COL32(120, 190, 255, 40));
                on.AddRect(low, high, IM_COL32(120, 190, 255, 220));
            }
        } else {
            if (is_one) {
                const glm::vec2 zero(picture.min.x, picture.min.y);
                const auto      in = schizo::editor::objects_in_frame(*scene, picture.projection * picture.view, {picture.size.x, picture.size.y},
                                                                      glm::vec2(low.x, low.y) - zero, glm::vec2(high.x, high.y) - zero,
                                                                      st.viewport_camera.GetViewDistance());
                std::vector<uint32_t> ids = one_more() ? st.selected_entity_id.all() : std::vector<uint32_t>{};
                ids.insert(ids.end(), in.begin(), in.end());
                st.selected_entity_id.set(ids);
                if (!in.empty()) st.set_status(in.size() == 1 ? "1 object is in the frame" : std::to_string(in.size()) + " objects are in the frame");
            }
            frame.begun = is_one = false;
        }
    }
    on.PopClipRect();
}
