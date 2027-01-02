#include "model_memory_ui.h"
#include "number_field.h"

#include "assets/shared_store.h"
#include "physics/shape_cache.h"
#include "read_model.h"
#include "render_settings.h"
#include "scene_render_bridge.h"

#include <imgui.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>

namespace schizo::editor {

bool model_memory_setting(RenderSettings& settings, const AssetMeshCache& models) {
    constexpr double GB = 1024.0 * 1024.0 * 1024.0;
    bool changed = false;
    bool automatic = settings.model_memory_mb == 0;
    const AssetMeshCache::Numbers n = models.numbers();
    if (ImGui::Checkbox("Memory for models: automatic", &automatic)) {
        // Begins with what it was a moment ago.
        settings.model_memory_mb = automatic ? 0 : n.streams && n.budget != UINT64_MAX ? static_cast<int>(n.budget >> 20) : 4096;
        settings.sanitize();
        changed = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How much of the graphics card's memory the models of the scene may take. Automatic:\n"
                          "what the driver gives this program, less what everything else needs and a reserve.\n"
                          "When a map has more, the nearest models are there and the furthest are not shown.");
    if (!automatic) {
        ImGui::SetNextItemWidth(160);
        schizo::editor::field::Number("##model_memory", &settings.model_memory_mb, 256, 24576, "%d MB");
        if (ImGui::IsItemDeactivatedAfterEdit()) { settings.sanitize(); changed = true; }
    }
    if (n.streams) {
        ImGui::TextDisabled("%zu of %zu models there, %.2f GB", n.there, std::max(n.in_use, n.there), static_cast<double>(n.on_card) / GB);
        if (n.budget != UINT64_MAX) { ImGui::SameLine(0.0f, 0.0f); ImGui::TextDisabled(" of %.2f GB", static_cast<double>(n.budget) / GB); }
        if (n.on_the_way) { ImGui::SameLine(0.0f, 0.0f); ImGui::TextDisabled(", %zu on the way", n.on_the_way); }
        if (!n.all_fit) ImGui::TextDisabled("There is room for them up to %.0f m", static_cast<double>(n.reach));
    } else {
        ImGui::TextDisabled("All models at once (View > Debug switches)");
    }
    return changed;
}

void use_shared_cache(const RenderSettings& settings) {
    gws::assets::use_shared_store(settings.shared_cache, settings.shared_cache_give);
    models_of_others().share(&gws::assets::shared_store());
    schizo::physics::collider_cache().share(&gws::assets::shared_store());
}

bool shared_cache_setting(RenderSettings& settings) {
    static char text[512] = "";
    static bool typing = false;
    if (!typing) std::snprintf(text, sizeof text, "%s", settings.shared_cache.c_str());
    bool changed = false;
    ImGui::TextUnformatted("Shared cache");
    ImGui::SetItemTooltip("%s", "A folder that several computers see, or a web address. A model that one of them has\n"
                                "made ready need not be made ready again by the others.");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::InputTextWithHint("##shared_cache", "A folder or https://...", text, sizeof text);
    typing = ImGui::IsItemActive();
    if (ImGui::IsItemDeactivatedAfterEdit()) { settings.shared_cache = text; changed = true; }
    if (!settings.shared_cache.empty()) changed |= ImGui::Checkbox("Also put there what is made here", &settings.shared_cache_give);
    if (changed) use_shared_cache(settings);
    const auto& store = gws::assets::shared_store();
    if (const std::string why = store.trouble(); !why.empty()) ImGui::TextWrapped("Shared cache: %s.", why.c_str());
    else if (store.on()) {
        const auto n = store.counts();
        ImGui::TextDisabled("%zu from there, %zu given to it", n.found, n.given);
    }
    return changed;
}

}  // namespace schizo::editor
