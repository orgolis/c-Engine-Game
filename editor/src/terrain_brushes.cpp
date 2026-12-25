#include "terrain_brushes.h"

#include "biome.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "foliage.h"
#include "grid_change.h"
#include "scene.h"
#include "terrain_brush.h"
#include "terrain_component.h"
#include "transform_component.h"
#include "undo_commands.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using schizo::scene::BiomeComponent;
using schizo::scene::Entity;
using schizo::scene::FoliageComponent;
using schizo::scene::TerrainComponent;

namespace {

using Bytes = std::vector<std::uint8_t>;

// A brush that is on the ground: whose, and where.
struct Spot {
    std::shared_ptr<Entity> object;
    TerrainComponent&       terrain;
    glm::vec3               base;    // where the terrain is
    glm::vec3               at;      // what the mouse points at, in the world
    float x() const { return at.x - base.x; }
    float z() const { return at.z - base.z; }
};

// The first ground the mouse's ray meets.
std::optional<glm::vec3> GroundUnderMouse(const EditorState& st, const ViewportPicture& picture, const TerrainComponent& terrain,
                                          const glm::vec3& base) {
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (!picture.has(mouse)) return std::nullopt;
    const auto [from, along] = st.viewport_camera.GetPickingRay(mouse.x - picture.min.x, mouse.y - picture.min.y, picture.size.x, picture.size.y);
    const float half = terrain.GetSize() * 0.5f;
    const float step = std::max(0.2f, terrain.CellSize() * 0.5f), reach = terrain.GetSize() * 4.0f + 200.0f;
    for (float t = 0.0f; t < reach; t += step) {
        const glm::vec3 at = from + along * t, local = at - base;
        if (std::abs(local.x) > half || std::abs(local.z) > half) continue;
        if (local.y <= terrain.SampleHeightLocal(local.x, local.z)) return at;
    }
    return std::nullopt;
}

// Rings that lie on the ground: the outer one is how far the brush reaches, the inner one
// where it begins to fade. Its name and size stand beside the mouse.
void DrawRing(const EditorState& st, const ViewportPicture& picture, const Spot& spot, float radius, ImU32 colour, const std::string& name) {
    const auto on_screen = [&](float x, float z) {
        return picture.on_screen(glm::vec3(x, spot.base.y + spot.terrain.SampleHeightLocal(x - spot.base.x, z - spot.base.z) + 0.08f, z));
    };
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const auto ring = [&](float r, float thick, ImU32 c) {
        if (r < 0.05f) return;
        std::optional<ImVec2> last;
        for (int k = 0; k <= 48; ++k) {
            const float a = static_cast<float>(k) / 48.0f * 6.2831853f;
            const auto  p = on_screen(spot.at.x + std::cos(a) * r, spot.at.z + std::sin(a) * r);
            if (p && last) {
                draw->AddLine(*last, *p, IM_COL32(0, 0, 0, 110), thick + 2.0f);
                draw->AddLine(*last, *p, c, thick);
            }
            last = p;
        }
    };
    ring(radius, 1.8f, colour);
    ring(radius * (1.0f - std::clamp(st.terrain_brush_falloff, 0.0f, 1.0f)), 1.0f, (colour & 0x00FFFFFFu) | 0x90000000u);
    const auto middle = on_screen(spot.at.x, spot.at.z);
    if (!middle) return;
    draw->AddCircleFilled(*middle, 2.5f, colour);
    char size[32];
    std::snprintf(size, sizeof size, "  %.1f m", radius);
    const std::string label = name + size;
    const ImVec2 p(ImGui::GetIO().MousePos.x + 16.0f, ImGui::GetIO().MousePos.y + 12.0f);
    draw->AddText(ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 200), label.c_str());
    draw->AddText(p, colour, label.c_str());
}

float FrameTime() { return ImGui::GetIO().DeltaTime > 0.0f ? ImGui::GetIO().DeltaTime : 0.016f; }

// What was there before the stroke that goes on now, where the brush has been. It belongs to the
// open edit, and is gone with it.
struct GroundBefore {
    schizo::editor::GridBefore<float>        heights;
    schizo::editor::GridBefore<std::uint8_t> holes;
};
std::weak_ptr<GroundBefore>                             ground_before;
std::weak_ptr<schizo::editor::GridBefore<std::uint8_t>> paint_before;

// ---- the ground's shape ----

void Sculpt(EditorState& st, const ViewportPicture& picture, const Spot& spot) {
    // The brush as it acts now: Shift smooths, Ctrl does the opposite.
    using Brush = schizo::scene::TerrainBrush;
    Brush brush = static_cast<Brush>(st.terrain_brush_mode);
    if (ImGui::GetIO().KeyShift) brush = Brush::Smooth;
    else if (ImGui::GetIO().KeyCtrl) {
        if (brush == Brush::Raise) brush = Brush::Lower;
        else if (brush == Brush::Lower) brush = Brush::Raise;
        else if (brush == Brush::DigHole) brush = Brush::FillHole;
        else if (brush == Brush::FillHole) brush = Brush::DigHole;
    }
    DrawRing(st, picture, spot, st.terrain_brush_radius,
             brush == Brush::Lower || brush == Brush::DigHole ? IM_COL32(255, 140, 90, 235) : IM_COL32(255, 220, 80, 235),
             schizo::scene::kTerrainBrushNames[static_cast<int>(brush)]);
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;

    TerrainComponent& t = spot.terrain;
    const char* const what = "Sculpt terrain";
    if (!IsOpenEdit(st, *spot.object, what)) {
        const auto before = std::make_shared<GroundBefore>(GroundBefore{schizo::editor::GridBefore<float>(t.VertsPerSide()),
                                                                        schizo::editor::GridBefore<std::uint8_t>(t.GetResolution())});
        ground_before = before;
        BeginEdit(st, *spot.object, what, [&st, what, object = spot.object, before] {
            const auto now = std::as_const(*object).GetComponent<TerrainComponent>();
            if (!now) return;
            const TerrainComponent& is = *now;
            PushGroundStep(st, object, what, before->heights.change(is.Heights()), before->holes.change(is.Holes()));
        }, /*brush=*/true);
        // Where the stroke began: Flatten's level, Ramp's foot.
        st.terrain_stroke_start_x = spot.x();
        st.terrain_stroke_start_z = spot.z();
        st.terrain_stroke_start_h = t.SampleHeightLocal(spot.x(), spot.z()) / (t.GetHeightScale() > 1e-3f ? t.GetHeightScale() : 1.0f);
    }
    schizo::scene::TerrainStroke stroke;
    stroke.brush       = brush;
    stroke.x           = spot.x();
    stroke.z           = spot.z();
    stroke.radius      = st.terrain_brush_radius;
    stroke.strength    = st.terrain_brush_strength;
    stroke.falloff     = st.terrain_brush_falloff;
    stroke.dt          = FrameTime();
    stroke.target      = st.terrain_stroke_start_h;
    stroke.start_x     = st.terrain_stroke_start_x;
    stroke.start_z     = st.terrain_stroke_start_z;
    stroke.step        = st.terrain_brush_step;
    stroke.noise_scale = st.terrain_brush_noise;
    stroke.talus       = st.terrain_brush_talus;
    if (const auto before = ground_before.lock()) {
        const auto r = schizo::scene::terrain_brush_reach(t, stroke);
        const TerrainComponent& is = t;
        if (brush == Brush::DigHole || brush == Brush::FillHole) before->holes.keep(is.Holes(), r.x0, r.z0, r.x1, r.z1);
        else                                                     before->heights.keep(is.Heights(), r.x0, r.z0, r.x1, r.z1);
    }
    // It tells the terrain itself which cells it has touched.
    if (schizo::scene::apply_terrain_brush(t, stroke)) st.editor_scene->MarkModified();
}

// ---- what lies and grows on it ----

// How much of a full press this frame is: 1 is all at once. With Shift it takes away.
float Amount(float strength, float speed, bool can_take) {
    return strength * std::min(1.0f, FrameTime() * speed) * (can_take && ImGui::GetIO().KeyShift ? -1.0f : 1.0f);
}

void PaintGround(EditorState& st, const ViewportPicture& picture, const Spot& spot) {
    DrawRing(st, picture, spot, st.terrain_brush_radius, IM_COL32(80, 200, 255, 235), "Layer " + std::to_string(st.terrain_paint_layer + 1));
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
    TerrainComponent& t = spot.terrain;
    const char* const what = "Paint terrain";
    if (!IsOpenEdit(st, *spot.object, what)) {
        const auto before = std::make_shared<schizo::editor::GridBefore<std::uint8_t>>(t.SplatResolution(), schizo::scene::kSplatChannels);
        paint_before = before;
        BeginEdit(st, *spot.object, what, [&st, what, object = spot.object, before] {
            if (const auto now = std::as_const(*object).GetComponent<TerrainComponent>()) PushPaintStep(st, object, what, before->change(std::as_const(*now).Splat()));
        }, /*brush=*/true);
    }
    if (const auto before = paint_before.lock()) {
        const auto r = schizo::scene::splat_brush_reach(t, spot.x(), spot.z(), st.terrain_brush_radius);
        before->keep(std::as_const(t).Splat(), r.x0, r.z0, r.x1, r.z1);
    }
    t.PaintSplatLocal(spot.x(), spot.z(), st.terrain_brush_radius, st.terrain_paint_layer, Amount(st.terrain_paint_strength, 8.0f, false),
                      st.terrain_brush_falloff);
    st.editor_scene->MarkModified();
}

void PaintFoliage(EditorState& st, const ViewportPicture& picture, const Spot& spot) {
    const auto plants = spot.object->GetComponent<FoliageComponent>();
    if (!plants || plants->Layers().empty()) return;
    const std::size_t i = static_cast<std::size_t>(std::clamp(st.foliage_paint_layer, 0, static_cast<int>(plants->Layers().size()) - 1));
    const std::string name = plants->Layers()[i].name;
    DrawRing(st, picture, spot, st.foliage_brush_radius, IM_COL32(120, 230, 120, 235), name);
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
    EditFoliageMask(st, spot.object, i, "Paint " + name);
    if (schizo::scene::paint_foliage_mask(spot.terrain, plants->MutableLayers()[i], spot.x(), spot.z(), st.foliage_brush_radius,
                                          Amount(st.foliage_paint_strength, 8.0f, true), st.terrain_brush_falloff))
        st.editor_scene->MarkModified();
}

void PaintBiome(EditorState& st, const ViewportPicture& picture, const Spot& spot) {
    const auto map = spot.object->GetComponent<BiomeComponent>();
    if (!map || map->Biomes().empty()) return;
    const std::size_t i = static_cast<std::size_t>(std::clamp(st.biome_paint_index, 0, static_cast<int>(map->Biomes().size()) - 1));
    const std::string name = map->Biomes()[i].name;
    const glm::vec3   c = map->Biomes()[i].color;
    DrawRing(st, picture, spot, st.terrain_brush_radius, ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, 0.92f)), name);
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) return;
    EditValue(st, spot.object, "Paint " + name,
              [i](const Entity& o) { const auto b = o.GetComponent<BiomeComponent>(); return b && i < b->Biomes().size() ? b->Biomes()[i].paint : Bytes{}; },
              [i](Entity& o, const Bytes& paint) { if (const auto b = o.GetComponent<BiomeComponent>(); b && i < b->Biomes().size()) b->MutableBiomes()[i].paint = paint; },
              /*brush=*/true);
    if (schizo::scene::paint_biome(spot.terrain, map->MutableBiomes()[i], spot.x(), spot.z(), st.terrain_brush_radius, Amount(1.0f, 4.0f, true),
                                   st.terrain_brush_falloff))
        st.editor_scene->MarkModified();
}

}  // namespace

std::optional<ImVec2> ViewportPicture::on_screen(const glm::vec3& place) const {
    const glm::vec4 c = projection * view * glm::vec4(place, 1.0f);
    if (c.w <= 0.05f) return std::nullopt;
    return ImVec2(min.x + (0.5f + c.x / c.w * 0.5f) * size.x, min.y + (0.5f - c.y / c.w * 0.5f) * size.y);
}

std::shared_ptr<Entity> SelectedTerrain(const EditorState& st) {
    const auto object = st.editor_scene ? FindEntityById(st.editor_scene->GetScene(), st.selected_entity_id) : nullptr;
    return object && object->GetComponent<TerrainComponent>() ? object : nullptr;
}

TerrainTool ToolInHand(const EditorState& st) {
    return st.terrain_tool != TerrainTool::None && SelectedTerrain(st) ? st.terrain_tool : TerrainTool::None;
}

void EditFoliageMask(EditorState& st, const std::shared_ptr<Entity>& terrain, std::size_t layer, const std::string& what) {
    EditValue(st, terrain, what,
              [layer](const Entity& o) { const auto f = o.GetComponent<FoliageComponent>(); return f && layer < f->Layers().size() ? f->Layers()[layer].mask : Bytes{}; },
              [layer](Entity& o, const Bytes& mask) { if (const auto f = o.GetComponent<FoliageComponent>(); f && layer < f->Layers().size()) f->MutableLayers()[layer].mask = mask; },
              /*brush=*/true);
}

void UseTerrainBrush(EditorState& st, const ViewportPicture& picture) {
    const TerrainTool tool = ToolInHand(st);
    if (tool == TerrainTool::None || tool == TerrainTool::Water) return;
    const auto object  = SelectedTerrain(st);
    const auto terrain = object->GetComponent<TerrainComponent>();
    const glm::vec3 base = object->GetTransform()->GetWorldPosition();
    const auto at = GroundUnderMouse(st, picture, *terrain, base);
    if (!at) return;
    const Spot spot{object, *terrain, base, *at};
    switch (tool) {
        case TerrainTool::Sculpt:  return Sculpt(st, picture, spot);
        case TerrainTool::Paint:   return PaintGround(st, picture, spot);
        case TerrainTool::Foliage: return PaintFoliage(st, picture, spot);
        case TerrainTool::Biome:   return PaintBiome(st, picture, spot);
        default:                   return;
    }
}
