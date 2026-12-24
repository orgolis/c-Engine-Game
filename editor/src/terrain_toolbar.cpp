#include "terrain_toolbar.h"

#include "biome.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "foliage.h"
#include "scene.h"
#include "terrain_brush.h"
#include "terrain_brushes.h"
#include "terrain_component.h"
#include "terrain_hydrology.h"   // lake_at
#include "transform_component.h"
#include "undo_commands.h"
#include "water_settle.h"
#include "water_tools.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using schizo::scene::BiomeComponent;
using schizo::scene::Entity;
using schizo::scene::FoliageComponent;
using schizo::scene::FoliageLayer;
using schizo::scene::TerrainComponent;

namespace {

// A button. The next one goes right beside it.
bool Tool(const char* name, bool on, const char* tip) {
    ImGui::PushStyleColor(ImGuiCol_Button, on ? ImVec4(0.85f, 0.62f, 0.15f, 0.95f) : ImVec4(0.08f, 0.09f, 0.11f, 0.85f));
    const bool hit = ImGui::Button(name);
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    ImGui::SameLine(0.0f, 3.0f);
    return hit;
}

void Gap() { ImGui::SameLine(0.0f, 14.0f); }

// Each row but the first begins with this, and all of them end with NewLine().
void Row(const ViewportPicture& picture) {
    ImGui::SetCursorScreenPos(ImVec2(picture.min.x + 8.0f, ImGui::GetCursorScreenPos().y + 2.0f));
}

// What the sliders and the keys change: the brush of the tool that is in use.
struct Brush {
    float *radius, *strength;      // no strength: it is always the same
    float  widest, strongest;      // where the sliders end
};
Brush BrushInUse(EditorState& st) {
    switch (st.terrain_tool) {
        case TerrainTool::Paint:   return {&st.terrain_brush_radius, &st.terrain_paint_strength, 100.0f, 1.0f};
        case TerrainTool::Foliage: return {&st.foliage_brush_radius, &st.foliage_paint_strength, 200.0f, 1.0f};
        case TerrainTool::Biome:   return {&st.terrain_brush_radius, nullptr, 100.0f, 1.0f};
        default:                   return {&st.terrain_brush_radius, &st.terrain_brush_strength, 100.0f, 5.0f};
    }
}

// ---- which tool, and which of its brushes or layers ----

void ShowTools(EditorState& st, bool has_biomes) {
    struct Choice { TerrainTool tool; const char *name, *tip; };
    static constexpr Choice kTools[] = {
        {TerrainTool::None, "Select", "Pick and move things (Esc)"},
        {TerrainTool::Sculpt, "Sculpt", "Shape the ground. 1-0 brush, [ ] size, - = strength,\nShift smooths, Ctrl does the opposite (raise/lower, dig/fill)"},
        {TerrainTool::Paint, "Paint", "Paint ground textures. 1-8 layer, [ ] size, - = strength"},
        {TerrainTool::Water, "Water", "Draw rivers, fill lakes, or let water find its own way"},
        {TerrainTool::Foliage, "Foliage", "Grow the chosen foliage layer; Shift clears"},
        {TerrainTool::Biome, "Biome", "Say where the chosen biome is; Shift takes that back"},
    };
    for (const Choice& c : kTools) {
        if (c.tool == TerrainTool::Biome && !has_biomes) continue;
        const bool on = st.terrain_tool == c.tool;
        if (Tool(c.name, on, c.tip)) st.terrain_tool = on ? TerrainTool::None : c.tool;
    }
    char name[48];
    if (st.terrain_tool == TerrainTool::Sculpt) {
        Gap();
        for (int b = 0; b < schizo::scene::kTerrainBrushCount; ++b) {
            char tip[16];
            std::snprintf(name, sizeof name, "%s##tb%d", schizo::scene::kTerrainBrushNames[b], b);
            std::snprintf(tip, sizeof tip, "Key %d", (b + 1) % 10);
            if (Tool(name, st.terrain_brush_mode == b, tip)) st.terrain_brush_mode = b;
        }
    } else if (st.terrain_tool == TerrainTool::Paint) {
        Gap();
        for (int l = 0; l < schizo::scene::kTerrainLayers; ++l) {
            std::snprintf(name, sizeof name, "Layer %d##tl%d", l + 1, l);
            if (Tool(name, st.terrain_paint_layer == l, "Keys 1-8")) st.terrain_paint_layer = l;
        }
    }
    ImGui::NewLine();
}

// A list to choose one of a terrain's foliage layers or biomes from. Both have a name.
template <class Named>
void Choose(const char* id, const std::vector<Named>& all, int& chosen) {
    chosen = std::clamp(chosen, 0, static_cast<int>(all.size()) - 1);
    ImGui::SetNextItemWidth(170.0f);
    if (!ImGui::BeginCombo(id, all[static_cast<std::size_t>(chosen)].name.c_str())) return;
    for (int i = 0; i < static_cast<int>(all.size()); ++i) {
        ImGui::PushID(i);
        if (ImGui::Selectable(all[static_cast<std::size_t>(i)].name.c_str(), i == chosen)) chosen = i;
        ImGui::PopID();
    }
    ImGui::EndCombo();
}

// What the brush grows, right here: a terrain with no foliage yet gets some in a click,
// instead of a brush that silently does nothing.
void ShowFoliage(EditorState& st, const std::shared_ptr<Entity>& object) {
    const auto plants = object->GetComponent<FoliageComponent>();
    constexpr std::size_t kCells = static_cast<std::size_t>(schizo::scene::kFoliageMaskRes) * schizo::scene::kFoliageMaskRes;
    if (!plants || plants->Layers().empty()) {
        if (Tool("+ Add foliage to this terrain", false, "Adds a foliage layer (trees to start; change the kind in the Inspector)")) {
            EditObject(st, object, [&] {
                if (plants) object->RemoveComponent(plants);        // one without a layer
                FoliageLayer bare;                                  // so the brush is what puts it down
                bare.mask.assign(kCells, 0);
                object->AddComponent<FoliageComponent>()->MutableLayers().push_back(std::move(bare));
            });
            st.foliage_paint_layer = 0;
        }
        return;
    }
    Choose("##tbfol", plants->Layers(), st.foliage_paint_layer);
    const std::size_t   i = static_cast<std::size_t>(st.foliage_paint_layer);
    const FoliageLayer& layer = std::as_const(*plants).Layers()[i];
    ImGui::SameLine();
    // Empty or full everywhere, one undo step each. A layer with no mask grows over the
    // whole terrain, so there the brush can only clear: say so.
    const auto all = [&](std::uint8_t v, const char* what) {
        EditFoliageMask(st, object, i, what);
        plants->MutableLayers()[i].mask.assign(kCells, v);
        st.editor_scene->MarkModified();
    };
    if (Tool("Clear all", false, "Remove this layer everywhere, then grow it where you drag")) all(0, "Clear foliage layer");
    if (Tool("Fill all", false, "Grow this layer everywhere its rules allow")) all(255, "Fill foliage layer");
    if (std::all_of(layer.mask.begin(), layer.mask.end(), [](std::uint8_t x) { return x == 255; })) {
        ImGui::TextDisabled("this layer covers everything: Shift+drag clears, or Clear all first");
    } else {
        // How many a full brush grows, so a small brush on sparse trees is not a mystery.
        const float r = st.foliage_brush_radius;
        ImGui::TextDisabled("drag to grow (about %.0f under the brush), Shift+drag to clear", layer.density * 3.14159f * r * r / 100.0f);
    }
}

// ---- how large, how strong and how soft, and what else the tool has ----

void ShowBrush(EditorState& st, const std::shared_ptr<Entity>& object, const ViewportPicture& picture) {
    const Brush brush = BrushInUse(st);
    Row(picture);
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("##tbsize", brush.radius, 0.5f, brush.widest, "Size %.1f m", ImGuiSliderFlags_Logarithmic);
    if (brush.strength) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(140.0f);
        ImGui::SliderFloat("##tbstr", brush.strength, 0.01f, brush.strongest, "Strength %.2f");
    }
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130.0f);
    ImGui::SliderFloat("##tbfall", &st.terrain_brush_falloff, 0.0f, 1.0f, "Soft %.2f");
    Gap();
    if (st.terrain_tool == TerrainTool::Foliage) {
        ShowFoliage(st, object);
    } else if (st.terrain_tool == TerrainTool::Biome) {
        Choose("##tbbiome", object->GetComponent<BiomeComponent>()->Biomes(), st.biome_paint_index);
        ImGui::SameLine();
        ImGui::TextDisabled("drag to paint, Shift+drag takes it back");
    } else {
        int& bits = st.terrain_overlay_bits;
        if (Tool("Slope", (bits & 1) != 0, "Colour the ground by steepness: green flat, yellow, red from 35 degrees")) bits ^= 1;
        if (Tool("Lines", (bits & 2) != 0, "Lines of equal height, every 2 m, bolder every 10 m")) bits ^= 2;
    }
    ImGui::NewLine();
}

// ---- water: you decide where it goes ----

// What a new river or lake is like.
void ShowWaterShape(EditorState& st) {
    if (st.water_mode == 1) {
        ImGui::Checkbox("Up to the rim##twrim", &st.water_lake_to_rim);
        if (st.water_lake_to_rim) return;
        ImGui::SameLine();
        ImGui::SetNextItemWidth(130.0f);
        ImGui::SliderFloat("##twldepth", &st.water_lake_depth, 0.2f, 50.0f, "Depth %.1f m", ImGuiSliderFlags_Logarithmic);
        return;
    }
    ImGui::SetNextItemWidth(130.0f);
    ImGui::SliderFloat("##twwidth", &st.terrain_river_width, 0.5f, 30.0f, "Width %.1f m");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    ImGui::SliderFloat("##twdepth", &st.terrain_river_depth, 0.1f, 10.0f, "Bed %.1f m");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(150.0f);
    ImGui::Combo("##twbed", &st.terrain_river_bed, kRiverBedItems);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("The bed's shape across the river (when the bed is cut):\n"
                          "Round -- deepest in the middle.\n"
                          "V -- a narrow mountain stream.\n"
                          "Flat -- a wide or braided river: a flat floor, steep sides.\n"
                          "Meander -- a deep pool at the outside of each bend,\n"
                          "a shallow bar on the inside.");
    ImGui::SameLine();
    ImGui::Checkbox("Cut the bed##twcarve", &st.terrain_river_carve);
}

// What is being made: the river's points so far, or the last lake, whose surface can still
// be raised or lowered.
void ShowWaterInWork(EditorState& st, const Entity& object, const TerrainComponent& terrain) {
    if (st.water_mode == 0) {
        const std::size_t points = st.water_draw_terrain == object.GetId() ? st.water_draw_pts.size() : 0;
        if (points == 0) {
            ImGui::TextDisabled("click the ground where the river should go");
            return;
        }
        ImGui::TextDisabled("%zu point%s", points, points == 1 ? "" : "s");
        ImGui::SameLine();
        if (points >= 2 && Tool("Finish (Enter)", false, "Make the river along these points")) st.water_draw_finish = true;
        if (Tool("Undo point", false, "Backspace")) st.water_draw_pts.pop_back();
        if (Tool("Cancel", false, "Esc")) st.water_draw_pts.clear();
        return;
    }
    if (st.water_mode != 1) {
        ImGui::TextDisabled("click where the water comes out");
        return;
    }
    const auto lake = FindEntityById(st.editor_scene->GetScene(), st.water_lake_entity);
    if (!lake || st.water_lake_terrain != object.GetId()) {
        ImGui::TextDisabled("click inside a hollow");
        return;
    }
    const float ground = terrain.SampleHeightLocal(st.water_lake_seed.x, st.water_lake_seed.y);
    float depth = st.water_lake_level - ground;      // at the spot that was clicked
    ImGui::SetNextItemWidth(220.0f);
    if (ImGui::SliderFloat("##twlevel", &depth, 0.1f, 60.0f, "Depth %.1f m", ImGuiSliderFlags_Logarithmic)) {
        const float level = ground + depth;
        const auto  shape = schizo::scene::lake_at(terrain, st.water_lake_seed.x, st.water_lake_seed.y, level);
        if (shape.cells >= 8 && ApplyLakeShape(*lake, terrain, object.GetTransform()->GetWorldPosition(), shape)) st.water_lake_level = level;
    }
    if (ImGui::IsItemActivated()) st.water_lake_level_before = st.water_lake_level;
    if (ImGui::IsItemDeactivatedAfterEdit()) st.water_lake_level_commit = true;
    ImGui::SameLine();
    ImGui::TextDisabled("the lake just made");
}

// The water runs for a while over the ground as it is, in the background; main.cpp keeps the
// current it settles on when it is done.
void StartSettling(EditorState& st) {
    const auto scene = st.editor_scene->GetScene();
    const auto field = st.water_field;
    if (!field || field->empty()) {
        st.set_status("No water to settle yet");
        return;
    }
    const SettleSetup setup = SetupSettle(scene, *field);
    spdlog::info("[water] settle: {} rivers, {} springs, {} ends held, {} still waters held", setup.rivers, setup.springs, setup.sinks, setup.held);
    st.settle_job = std::make_shared<EditorState::SettleJob>();
    st.settle_job->scene = scene.get();
    std::thread([job = st.settle_job, field, setup] {
        const auto began = std::chrono::steady_clock::now();
        job->result = schizo::scene::water::settle_water(*field, setup.heads, setup.fixed_body, {}, [job](float t) {
            job->progress = t;
            return !job->stop.load();
        });
        job->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
        job->done = true;
    }).detach();
}

// What the water does: its current, how deep it is, where rivers join, and settling it.
void ShowCurrent(EditorState& st) {
    if (Tool("Flow", st.water_show_flow, "Arrows along the water's current: longer and warmer where it runs faster")) st.water_show_flow = !st.water_show_flow;
    if (Tool("Depth", st.water_show_depth, "Colour the water by its depth: light shallow, dark deep,\na line every metre (bolder every 5 m)"))
        st.water_show_depth = !st.water_show_depth;
    if (Tool("Joins", st.water_show_joins, "Where each river comes from and runs into")) st.water_show_joins = !st.water_show_joins;
    Gap();
    if (st.settle_job) {
        ImGui::TextDisabled("settling the water... %d%%", static_cast<int>(st.settle_job->progress.load() * 100.0f));
        ImGui::SameLine();
        if (Tool("Stop", false, "Stop the run; nothing changes")) st.settle_job->stop = true;
        return;
    }
    if (Tool("Settle water", false, "Let the water run for a while over the ground as it is, and keep\n"
                                    "the current it settles on: round rocks, through where rivers meet.\n"
                                    "Run it again after changing the water or the ground."))
        StartSettling(st);
    const auto scene = st.editor_scene->GetScene();
    const auto terrains = scene->EntitiesWithAny<TerrainComponent>();
    const bool settled = std::any_of(terrains.begin(), terrains.end(), [](const auto& e) {
        const auto t = e ? e->template GetComponent<TerrainComponent>() : nullptr;
        return t && t->HasSettledFlow();
    });
    if (settled && Tool("Clear settled", false, "Forget the settled current: the water runs as drawn again")) {
        BakeSettled(st, scene, {}, "Clear settled water");
        st.set_status("The water runs as drawn again");
    }
}

void ShowWater(EditorState& st, const Entity& object, const TerrainComponent& terrain, const ViewportPicture& picture) {
    static constexpr const char* kModes[][2] = {
        {"Draw river", "Click points along the ground, double-click or Enter to finish.\n"
                       "Backspace removes the last point, Esc cancels.\nThe water flows from the higher end.\n"
                       "An end near a lake, the sea or a river joins it at its level\n(hold Ctrl to place it as clicked)."},
        {"Lake", "Click in a hollow: it fills with water up to its rim\n(or a depth you set), never over it"},
        {"Follow downhill", "Click a spot: the water runs downhill from there by itself,\nfilling hollows on the way"},
    };
    Row(picture);
    for (int m = 0; m < 3; ++m)
        if (Tool(kModes[m][0], st.water_mode == m, kModes[m][1])) {
            st.water_mode = m;
            st.water_draw_pts.clear();
        }
    Gap();
    ShowWaterShape(st);
    ImGui::NewLine();
    Row(picture);
    ShowWaterInWork(st, object, terrain);
    ImGui::NewLine();
    Row(picture);
    ShowCurrent(st);
    ImGui::NewLine();
}

// ---- the keys, while the mouse is over the picture and nothing is typed ----

void Keys(EditorState& st, const ViewportPicture& picture) {
    const ImGuiIO& io = ImGui::GetIO();
    const float x = io.MousePos.x - picture.min.x, y = io.MousePos.y - picture.min.y;
    if (st.terrain_tool == TerrainTool::None || io.WantTextInput || x < 0.0f || y < 0.0f || x >= picture.size.x || y >= picture.size.y) return;

    if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
        if (st.terrain_tool == TerrainTool::Water && !st.water_draw_pts.empty()) st.water_draw_pts.clear();   // first the river that is drawn
        else st.terrain_tool = TerrainTool::None;
        return;
    }
    if (st.terrain_tool != TerrainTool::Water) {
        const Brush brush = BrushInUse(st);
        if (ImGui::IsKeyPressed(ImGuiKey_RightBracket)) *brush.radius = std::min(200.0f, *brush.radius * 1.2f);
        if (ImGui::IsKeyPressed(ImGuiKey_LeftBracket))  *brush.radius = std::max(0.25f, *brush.radius / 1.2f);
        if (brush.strength && ImGui::IsKeyPressed(ImGuiKey_Equal)) *brush.strength = std::min(brush.strongest, *brush.strength * 1.25f + 0.01f);
        if (brush.strength && ImGui::IsKeyPressed(ImGuiKey_Minus)) *brush.strength = std::max(0.01f, *brush.strength / 1.25f);
    }
    if (io.KeyCtrl || io.KeyAlt) return;
    for (int k = 0; k < 10; ++k) {
        if (!ImGui::IsKeyPressed(static_cast<ImGuiKey>(ImGuiKey_0 + (k + 1) % 10), false)) continue;
        if (st.terrain_tool == TerrainTool::Sculpt && k < schizo::scene::kTerrainBrushCount) st.terrain_brush_mode = k;
        if (st.terrain_tool == TerrainTool::Paint && k < schizo::scene::kTerrainLayers) st.terrain_paint_layer = k;
    }
}

}  // namespace

bool ShowTerrainToolbar(EditorState& st, const ViewportPicture& picture) {
    const auto object = SelectedTerrain(st);
    if (!object) return false;
    const auto terrain = object->GetComponent<TerrainComponent>();
    const auto biomes  = object->GetComponent<BiomeComponent>();
    const bool has_biomes = biomes && !biomes->Biomes().empty();
    if (st.terrain_tool == TerrainTool::Biome && !has_biomes) st.terrain_tool = TerrainTool::None;

    const ImVec2 keep = ImGui::GetCursorScreenPos();
    ImGui::SetCursorScreenPos(ImVec2(picture.min.x + 8.0f, picture.min.y + 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 4.0f));
    ImGui::BeginGroup();   // so "the mouse is on the toolbar" asks about the toolbar alone
    ShowTools(st, has_biomes);
    if (st.terrain_tool == TerrainTool::Water)     ShowWater(st, *object, *terrain, picture);
    else if (st.terrain_tool != TerrainTool::None) ShowBrush(st, object, picture);
    ImGui::EndGroup();
    ImGui::PopStyleVar();
    // The toolbar's own items only: IsAnyItemActive() was also true for the picture held under
    // a brush, which stopped every brush after its first frame of a held click.
    const bool on_it = (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                        ImGui::IsMouseHoveringRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax())) ||
                       ImGui::IsItemActive();
    // Back to where the layout was; ImGui wants an item after a cursor move, or it reports the
    // window being stretched.
    ImGui::SetCursorScreenPos(keep);
    ImGui::Dummy(ImVec2(0.0f, 0.0f));

    Keys(st, picture);
    return on_it;
}
