#include "prefab_in_view.h"

#include "editor_scene.h"
#include "editor_state.h"
#include "scene_playback_manager.h"
#include "scene_render_bridge.h"
#include "viewport_pick.h"
#include "vulkan/culling.h"
#include "vulkan/vulkan_render_graph.h"
#include "vulkan/vulkan_scene_mesh.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace {

/// Open in the Inspector, and nobody plays.
bool wanted(const EditorState& st) {
    return st.prefab_stage && st.prefab_root_id != 0 && st.selected_entity_id == 0 && st.asset_inspector.rel_path() == st.prefab_edit_path && !st.prefab_edit_path.empty() &&
           !(st.scene_playback_manager && st.scene_playback_manager->IsPlaying());
}

}  // namespace

void PrefabInView::clear() {
    draws_.clear();
    shown_.reset();
    solid_.clear();
    through_.clear();
}

void PrefabInView::before(const EditorState& st, schizo::editor::SceneDraws& scene) {
    scene.needs_too(wanted(st) && shown_ == st.prefab_stage ? &draws_ : nullptr, where_);
}

void PrefabInView::add(EditorState& st, const schizo::editor::SceneDraws::From& from, const Lens& lens, std::vector<gws::renderer::gpu::DrawItem>& solid,
                       std::vector<gws::renderer::gpu::DrawItem>& through) {
    if (!wanted(st)) {
        if (shown_) clear();
        return;
    }
    const bool anew = shown_ != st.prefab_stage;
    if (anew) {
        draws_.clear();
        shown_ = st.prefab_stage;
        min_ = max_ = glm::vec3(0.0f);
    }
    auto own = from;
    own.ecs  = st.prefab_bridge.get();
    own.eye  = glm::vec3(glm::inverse(where_) * glm::vec4(lens.eye, 1.0f));
    draws_.build(st.prefab_stage, own, solid_, through_);

    gws::renderer::gpu::AABB box{glm::vec3(FLT_MAX), glm::vec3(-FLT_MAX)};
    for (const auto* list : {&solid_, &through_})
        for (const auto& d : *list)
            if (d.mesh) {
                const auto b = d.mesh->bounding_box().transform(d.model);
                box.min = glm::min(box.min, b.min);
                box.max = glm::max(box.max, b.max);
            }
    if (box.min.x > box.max.x) return;      // nothing to see yet, or at all

    // Placed once: one can fly round it. Again while nobody has moved and it is still growing (its models come one by one).
    const bool still = placed_.eye == lens.eye && placed_.along == lens.along;
    if (anew || (still && (box.min != min_ || box.max != max_)) || min_ == max_) {
        const float     radius = std::max(0.05f, 0.5f * glm::length(box.max - box.min));
        const glm::vec3 middle = 0.5f * (box.min + box.max);
        float           away   = 1.3f * radius / std::sin(glm::radians(std::clamp(lens.fov_degrees, 20.0f, 120.0f)) * 0.5f);
        glm::vec3       at     = lens.eye + lens.along * away;
        // On the ground rather than in it.
        const float below = schizo::editor::GroundHit(st.editor_scene ? st.editor_scene->GetScene() : nullptr, at + glm::vec3(0.0f, 2.0f * away, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 4.0f * away);
        if (below > 0.0f) at.y = std::max(at.y, at.y + 2.0f * away - below + middle.y - box.min.y);
        where_  = glm::translate(glm::mat4(1.0f), at - middle);
        placed_ = lens;
        min_    = box.min;
        max_    = box.max;
    }
    for (auto* list : {&solid_, &through_})
        for (auto& d : *list) {
            d.model = where_ * d.model;
            d.moved = 0;
        }
    solid.insert(solid.end(), solid_.begin(), solid_.end());
    through.insert(through.end(), through_.begin(), through_.end());
}
