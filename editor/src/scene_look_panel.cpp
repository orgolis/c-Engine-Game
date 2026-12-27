#include "scene_look_panel.h"

#include "editor_state.h"
#include "number_field.h"
#include "undo_commands.h"
#include "vulkan/vulkan_cloud_pass.h"
#include "vulkan/vulkan_lighting_pass.h"
#include "vulkan/vulkan_post_processing.h"
#include "vulkan/vulkan_volumetric_light_pass.h"

#include <imgui.h>

#include <algorithm>
#include <cstring>

namespace schizo::editor {

void apply_look(const schizo::scene::SceneLook& look, const LookTargets& to, float reach) {
    if (auto* p = to.picture) {
        using gws::renderer::gpu::PostProcessEffect;
        if (p->is_effect_enabled(PostProcessEffect::Bloom) != look.bloom) p->set_effect_enabled(PostProcessEffect::Bloom, look.bloom);
        p->set_auto_exposure_enabled(look.auto_exposure);
        p->set_chromatic(look.chromatic, look.chromatic_amount);
        p->set_vignette(look.vignette, look.vignette_strength, look.vignette_radius);
        p->set_film_grain(look.grain, look.grain_amount);
        p->set_sharpen(look.sharpen);
        p->sharpen_intensity_ref() = look.sharpen_amount;
        p->set_lens_distortion(look.lens);
        p->lens_distortion_ref() = look.lens_amount;
        p->set_color_grade(look.grade);
        p->cg_temperature_ref() = look.temperature;
        p->cg_tint_ref()        = look.tint;
        p->cg_saturation_ref()  = look.saturation;
        p->cg_contrast_ref()    = look.contrast;
        p->cg_brightness_ref()  = look.brightness;
        p->set_posterize(look.posterize);
        p->posterize_levels_ref() = look.posterize_levels;
        p->set_pixelate(look.pixelate);
        p->pixelate_size_ref() = look.pixelate_size;
        p->set_scanlines(look.scanlines);
        p->scanline_intensity_ref() = look.scanline_strength;
    }
    if (auto* l = to.light) {
        l->set_shadow_softness(look.shadow_softness);
        l->set_shadow_persistence(look.shadow_light);
    }
    if (auto* s = to.shafts) {
        auto& c = s->mutable_config();
        c.intensity    = look.shafts_strength;
        c.density      = look.shafts_density;
        c.anisotropy   = look.shafts_glow;
        c.max_distance = look.shafts_distance * reach;
    }
    if (to.clouds) {
        auto& c = to.clouds->mutable_config();
        c.coverage        = look.cloud_cover;
        c.shape_scale     = look.cloud_scale;
        c.detail_strength = look.cloud_wisps;
        c.brightness      = look.cloud_brightness;
        c.density         = look.cloud_density;
        c.extinction      = look.cloud_extinction;
        c.wind_speed      = look.cloud_wind;
        c.cloud_bottom    = look.cloud_bottom;
        c.cloud_top       = std::max(look.cloud_top, look.cloud_bottom + 50.0f);
        c.earth_radius    = look.cloud_flatness;
    }
}

void DrawSceneLook(EditorState& st) {
    const auto scene = st.editor_scene ? st.editor_scene->GetScene() : nullptr;
    if (!scene) return;
    ImGui::SeparatorText("The scene's look");
    ImGui::TextDisabled("Saved with the scene; an exported game shows it too.");
    const UndoScope undo(st, nullptr);
    schizo::scene::SceneLook look = scene->GetLook();
    const char* group = "";
    bool open = false;
    ImGui::PushID("look");
    for (const auto& f : schizo::scene::kLookFields) {
        if (std::strcmp(group, f.group) != 0) {
            if (open) ImGui::TreePop();
            group = f.group;
            open = ImGui::TreeNodeEx(group, std::strcmp(group, "Light") == 0 ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        }
        if (!open || (f.only_with && !(look.*f.only_with))) continue;
        if (f.flag) ImGui::Checkbox(f.label, &(look.*f.flag));
        else {
            ImGui::SetNextItemWidth(130.0f);
            field::Number(f.label, &(look.*f.number), f.low, f.high, f.format);
        }
        if (f.hint && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", f.hint);
    }
    if (open) ImGui::TreePop();
    if (look != schizo::scene::SceneLook{} && ImGui::Button("Reset the look")) look = {};
    ImGui::PopID();
    if (look != scene->GetLook()) {
        scene->SetLook(look);
        st.editor_scene->MarkModified();
    }
}

}  // namespace schizo::editor
