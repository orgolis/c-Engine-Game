#include "terrain_stamp_tools.h"

#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "play_ui.h"               // hud32
#include "terrain_brushes.h"
#include "terrain_component.h"
#include "terrain_stamps.h"
#include "transform_component.h"
#include "undo_commands.h"

#include <imgui.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using schizo::editor::hud32;
using schizo::scene::Entity;
using schizo::scene::TerrainComponent;
using schizo::scene::TerrainSpline;
using schizo::scene::TerrainStamp;

namespace {

constexpr const char* kShapes[] = {"Hill", "Mountain", "Crater", "Plateau", "Flatten"};
constexpr const char* kBlends[] = {"Add", "Raise only (max)", "Lower only (min)"};
constexpr const char* kKinds[]  = {"Road", "Ridge / valley"};
static_assert(std::size(kShapes) == TerrainStamp::kShapeCount && std::size(kBlends) == TerrainStamp::kBlendCount && std::size(kKinds) == TerrainSpline::kKindCount);

// All that stands on a terrain.
struct Shapes {
    std::vector<TerrainStamp>  stamps;
    std::vector<TerrainSpline> splines;
    bool operator==(const Shapes&) const = default;
};

Shapes ShapesOn(const Entity& o) {
    const auto t = o.GetComponent<TerrainComponent>();
    return t ? Shapes{std::as_const(*t).Stamps(), std::as_const(*t).Splines()} : Shapes{};
}

Shapes WithoutNames(Shapes all) {
    for (auto& s : all.stamps)  s.name.clear();
    for (auto& s : all.splines) s.name.clear();
    return all;
}

// The ground follows, but for another name.
void PutShapes(Entity& o, const Shapes& all) {
    const auto t = o.GetComponent<TerrainComponent>();
    if (!t) return;
    const bool same_ground = WithoutNames(ShapesOn(o)) == WithoutNames(all);
    t->MutableStamps()  = all.stamps;
    t->MutableSplines() = all.splines;
    if (same_ground) return;
    t->MarkStackDirty();
    schizo::scene::rebuild_terrain_stack(*t);
}

// `now` is what stands there from here on.
void Change(EditorState& st, const std::shared_ptr<Entity>& terrain, const char* what, const Shapes& now, bool in_viewport = false) {
    EditValue(st, terrain, what, ShapesOn, PutShapes, in_viewport);
    PutShapes(*terrain, now);
    st.editor_scene->MarkModified();
}

// ---- the Inspector ----

// Where the camera looks at the ground, in the terrain's own metres: a new one goes there.
glm::vec2 InView(const EditorState& st, const Entity& object, const TerrainComponent& terrain) {
    const glm::vec3 from  = st.viewport_camera.GetPosition() - object.GetTransform()->GetWorldPosition();
    const glm::vec3 along = -glm::vec3(glm::inverse(st.viewport_camera.GetViewMatrix())[2]);
    const float half = terrain.GetSize() * 0.5f, reach = st.viewport_camera.GetViewDistance();
    for (float t = 1.0f; t < reach; t += std::max(0.5f, terrain.CellSize())) {
        const glm::vec3 at = from + along * t;
        if (std::abs(at.x) <= half && std::abs(at.z) <= half && at.y <= terrain.SampleHeightLocal(at.x, at.z)) return {at.x, at.z};
    }
    return glm::vec2(0.0f);
}

TerrainStamp NewStamp(int shape, glm::vec2 at, const TerrainComponent& terrain, std::size_t before) {
    TerrainStamp s;
    s.shape  = shape;
    s.x      = at.x;
    s.z      = at.y;
    s.radius = std::clamp(terrain.GetSize() * 0.08f, 4.0f, 200.0f);
    s.height = shape == TerrainStamp::Mountain ? s.radius * 0.9f
             : shape == TerrainStamp::Crater   ? s.radius * 0.25f
             : shape == TerrainStamp::Flatten  ? terrain.SampleHeightLocal(at.x, at.y)
                                               : s.radius * 0.35f;
    s.seed   = static_cast<std::uint32_t>(before * 7919u + 13u);
    s.name   = std::string(kShapes[shape]) + " " + std::to_string(before + 1);
    return s;
}

TerrainSpline NewSpline(int kind, glm::vec2 at, const TerrainComponent& terrain, std::size_t before) {
    const bool  road = kind == TerrainSpline::Road;
    const float length = std::clamp(terrain.GetSize() * 0.15f, 10.0f, 300.0f), half_width = road ? 3.0f : length * 0.08f;
    TerrainSpline s;
    s.kind = kind;
    for (int q = 0; q < 3; ++q) {
        const float x = at.x + static_cast<float>(q - 1) * length * 0.5f;
        s.points.emplace_back(x, at.y, road ? terrain.SampleHeightLocal(x, at.y) : length * 0.08f, half_width);
    }
    s.shoulder = road ? 4.0f : length * 0.1f;
    s.name     = (road ? "Road " : "Ridge ") + std::to_string(before + 1);
    return s;
}

// Each of these two shows the fields of one, and names the step when one has been changed.
bool Name(std::string& name) {
    char text[64];
    std::snprintf(text, sizeof text, "%s", name.c_str());
    if (!ImGui::InputText("Name", text, sizeof text)) return false;
    name = text;
    return true;
}
bool PaintsLayer(int& layer) {
    int shown = layer + 1;      // 0 is none
    if (!ImGui::SliderInt("Paints layer", &shown, 0, schizo::scene::kTerrainLayers, shown == 0 ? "none" : "%d")) return false;
    layer = shown - 1;
    return true;
}

void ShowStamp(TerrainStamp& s, const char*& what) {
    if (Name(s.name)) what = "Rename a stamp";
    if (ImGui::Checkbox("On", &s.enabled)) what = "Turn a stamp on/off";
    ImGui::SameLine();
    if (ImGui::Combo("Shape", &s.shape, kShapes, TerrainStamp::kShapeCount)) what = "Change a stamp's shape";
    if (s.shape != TerrainStamp::Flatten && ImGui::Combo("Meets the ground", &s.blend, kBlends, TerrainStamp::kBlendCount))
        what = "Change how a stamp meets the ground";
    float at[2] = {s.x, s.z};
    if (ImGui::DragFloat2("Position", at, 0.25f)) { s.x = at[0]; s.z = at[1]; what = "Move a stamp"; }
    if (ImGui::DragFloat("Radius", &s.radius, 0.1f, 0.5f, 5000.0f)) what = "Resize a stamp";
    if (ImGui::DragFloat(s.shape == TerrainStamp::Flatten ? "Level" : s.shape == TerrainStamp::Crater ? "Depth" : "Height", &s.height, 0.1f))
        what = "Change a stamp's height";
    if (ImGui::SliderFloat("Soft edge", &s.falloff, 0.0f, 1.0f)) what = "Change a stamp's edge";
    if (ImGui::DragFloat("Turn", &s.rotation, 0.5f, -360.0f, 360.0f, "%.0f deg")) what = "Turn a stamp";
    if (ImGui::DragFloat("Stretch", &s.stretch, 0.01f, 0.2f, 8.0f)) what = "Stretch a stamp";
    if (s.shape == TerrainStamp::Mountain) {
        if (ImGui::SliderFloat("Roughness", &s.roughness, 0.0f, 1.0f)) what = "Change a mountain's roughness";
        int seed = static_cast<int>(s.seed);
        if (ImGui::InputInt("Seed", &seed)) { s.seed = static_cast<std::uint32_t>(seed); what = "Change a mountain's seed"; }
    }
    if (PaintsLayer(s.paint_layer)) what = "Change what a stamp paints";
}

void ShowPoints(TerrainSpline& s, const char*& what) {
    if (!ImGui::TreeNode("Points")) return;
    for (std::size_t q = 0; q < s.points.size(); ++q) {
        ImGui::PushID(static_cast<int>(q));
        glm::vec4& p = s.points[q];
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
        if (ImGui::DragFloat2("##xz", &p.x, 0.25f)) what = "Move a spline point";
        ImGui::SameLine();
        ImGui::SetNextItemWidth(60.0f);
        if (ImGui::DragFloat("##y", &p.z, 0.05f, 0.0f, 0.0f, "y %.1f")) what = "Raise a spline point";
        ImGui::SameLine();
        ImGui::SetNextItemWidth(60.0f);
        if (ImGui::DragFloat("##w", &p.w, 0.05f, 0.1f, 500.0f, "w %.1f")) what = "Widen a spline point";
        ImGui::PopID();
    }
    if (ImGui::SmallButton("+ Point at the end") && !s.points.empty()) {
        glm::vec4 end = s.points.back();
        if (s.points.size() >= 2) {
            const glm::vec4 last = end - s.points[s.points.size() - 2];
            end.x += last.x;
            end.y += last.y;
        } else {
            end.x += 10.0f;
        }
        s.points.push_back(end);
        what = "Add a spline point";
    }
    ImGui::TreePop();
}

void ShowSpline(TerrainSpline& s, const char*& what) {
    if (Name(s.name)) what = "Rename a spline";
    if (ImGui::Checkbox("On", &s.enabled)) what = "Turn a spline on/off";
    ImGui::SameLine();
    if (ImGui::Combo("Kind", &s.kind, kKinds, TerrainSpline::kKindCount)) what = "Change a spline's kind";
    if (ImGui::DragFloat("Shoulder", &s.shoulder, 0.05f, 0.1f, 500.0f, "%.1f m")) what = "Change a spline's shoulder";
    // Width and height for the whole path at once: each point keeps what it differs by.
    float half_width = 0.0f, height = 0.0f;
    for (const glm::vec4& p : s.points) { half_width += p.w; height += p.z; }
    const float points = static_cast<float>(std::max<std::size_t>(1, s.points.size()));
    half_width /= points;
    height /= points;
    float width = half_width * 2.0f, now = height;
    if (ImGui::DragFloat("Width", &width, 0.05f, 0.2f, 1000.0f, "%.1f m")) {
        for (glm::vec4& p : s.points) p.w = std::max(0.1f, p.w * width * 0.5f / std::max(half_width, 0.01f));
        what = "Widen a spline";
    }
    if (ImGui::DragFloat(s.kind == TerrainSpline::Road ? "Height (all points)" : "Raise (all points; < 0 cuts)", &now, 0.05f)) {
        for (glm::vec4& p : s.points) p.z += now - height;
        what = "Raise a spline";
    }
    if (PaintsLayer(s.paint_layer)) what = "Change what a spline paints";
    ShowPoints(s, what);
}

void Bake(EditorState& st, const std::shared_ptr<Entity>& object) {
    // The ground stays as it is, and what stood on it is forgotten, with the ground beneath.
    struct Kept {
        Shapes                    shapes;
        std::vector<float>        ground, built;
        std::vector<std::uint8_t> ground_paint, built_paint;
    };
    const auto put = [](Entity& o, const Kept& k) {
        const auto t = o.GetComponent<TerrainComponent>();
        if (!t) return;
        t->MutableStamps()    = k.shapes.stamps;
        t->MutableSplines()   = k.shapes.splines;
        t->StackBaseHeights() = k.ground;
        t->StackLastHeights() = k.built;
        t->StackBaseSplat()   = k.ground_paint;
        t->StackLastSplat()   = k.built_paint;
        t->MarkStackDirty();
        t->SetStackBuiltVersion(t->StackVersion());   // the ground is as it should be
    };
    const TerrainComponent& t = *object->GetComponent<TerrainComponent>();
    const auto before = std::make_shared<const Kept>(Kept{ShapesOn(*object), t.StackBaseHeights(), t.StackLastHeights(), t.StackBaseSplat(), t.StackLastSplat()});
    put(*object, {});
    st.editor_scene->MarkModified();
    PushObjectStep(st, object, "Bake stamps into the ground", [put](Entity& o) { put(o, {}); }, [put, before](Entity& o) { put(o, *before); });
}

// ---- the viewport ----

// What the mouse can take: a stamp, or a point of a spline.
struct Handle {
    int stamp = -1, spline = -1, point = -1;
    explicit operator bool() const { return stamp >= 0 || spline >= 0; }
};

// Where one is, or nothing when there is none like that any more.
std::optional<glm::vec2> PlaceOf(const Shapes& all, const Handle& h) {
    if (h.stamp >= 0 && h.stamp < static_cast<int>(all.stamps.size())) {
        const TerrainStamp& s = all.stamps[static_cast<std::size_t>(h.stamp)];
        return glm::vec2(s.x, s.z);
    }
    if (h.spline >= 0 && h.spline < static_cast<int>(all.splines.size())) {
        const auto& points = all.splines[static_cast<std::size_t>(h.spline)].points;
        if (h.point >= 0 && h.point < static_cast<int>(points.size())) return glm::vec2(points[static_cast<std::size_t>(h.point)]);
    }
    return std::nullopt;
}

void Place(Shapes& all, const Handle& h, glm::vec2 at) {
    if (h.stamp >= 0) {
        TerrainStamp& s = all.stamps[static_cast<std::size_t>(h.stamp)];
        s.x = at.x;
        s.z = at.y;
    } else {
        glm::vec4& p = all.splines[static_cast<std::size_t>(h.spline)].points[static_cast<std::size_t>(h.point)];
        p.x = at.x;
        p.y = at.y;
    }
}

// Draws them all and returns the one under the mouse.
Handle DrawHandles(const Shapes& all, const Handle& chosen, const ViewportPicture& picture, const glm::vec3& base, const TerrainComponent& terrain) {
    const auto on_screen = [&](float x, float z) { return picture.on_screen(base + glm::vec3(x, terrain.SampleHeightLocal(x, z) + 0.3f, z)); };
    ImDrawList*  draw  = ImGui::GetWindowDrawList();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    Handle near_one;
    float  nearest = 11.0f * 11.0f;      // pixels, squared
    const auto consider = [&](const ImVec2& at, const Handle& h) {
        const float x = at.x - mouse.x, y = at.y - mouse.y;
        if (x * x + y * y < nearest) { nearest = x * x + y * y; near_one = h; }
    };
    const ImU32 picked = hud32(255, 210, 80, 255), shade = hud32(0, 0, 0, 140);

    for (int i = 0; i < static_cast<int>(all.stamps.size()); ++i) {
        const TerrainStamp& s = all.stamps[static_cast<std::size_t>(i)];
        const bool          is_chosen = chosen.stamp == i;
        // Its outline on the ground.
        const float turn = glm::radians(s.rotation), along = s.radius * std::max(0.05f, s.stretch);
        const ImU32 colour = is_chosen ? hud32(255, 210, 80, 220) : hud32(255, 160, 90, s.enabled ? 170 : 70);
        std::optional<ImVec2> last;
        for (int k = 0; k <= 40; ++k) {
            const float a = static_cast<float>(k) / 40.0f * 6.2831853f, u = std::cos(a) * along, v = std::sin(a) * s.radius;
            const auto  p = on_screen(s.x + u * std::cos(turn) - v * std::sin(turn), s.z + u * std::sin(turn) + v * std::cos(turn));
            if (p && last) draw->AddLine(*last, *p, colour, is_chosen ? 2.0f : 1.5f);
            last = p;
        }
        if (const auto c = on_screen(s.x, s.z)) {
            draw->AddRectFilled(ImVec2(c->x - 6, c->y - 6), ImVec2(c->x + 6, c->y + 6), shade);
            draw->AddRectFilled(ImVec2(c->x - 4.5f, c->y - 4.5f), ImVec2(c->x + 4.5f, c->y + 4.5f), is_chosen ? picked : hud32(255, 235, 215, 235));
            consider(*c, {.stamp = i});
        }
    }
    for (int i = 0; i < static_cast<int>(all.splines.size()); ++i) {
        const TerrainSpline& s = all.splines[static_cast<std::size_t>(i)];
        const bool           is_chosen = chosen.spline == i;
        const ImU32 colour = s.kind == TerrainSpline::Road ? hud32(230, 200, 140, s.enabled ? 210 : 80) : hud32(150, 230, 140, s.enabled ? 210 : 80);
        for (std::size_t q = 0; q + 1 < s.points.size(); ++q) {       // in short steps over the ground
            const glm::vec2 a(s.points[q]), b(s.points[q + 1]);
            std::optional<ImVec2> last;
            for (int k = 0; k <= 12; ++k) {
                const glm::vec2 m = glm::mix(a, b, static_cast<float>(k) / 12.0f);
                const auto      p = on_screen(m.x, m.y);
                if (p && last) draw->AddLine(*last, *p, colour, is_chosen ? 3.0f : 2.0f);
                last = p;
            }
        }
        for (int q = 0; q < static_cast<int>(s.points.size()); ++q) {
            const glm::vec4& point = s.points[static_cast<std::size_t>(q)];
            const auto       c = on_screen(point.x, point.y);
            if (!c) continue;
            draw->AddCircleFilled(*c, 6.0f, shade, 16);
            draw->AddCircleFilled(*c, 4.5f, is_chosen && chosen.point == q ? picked : colour, 16);
            consider(*c, {.spline = i, .point = q});
        }
    }
    return near_one;
}

// A new point at `at`: in the gap it is nearest to, or past an end that is nearer.
void AddPoint(std::vector<glm::vec4>& points, glm::vec2 at) {
    std::size_t gap = 0;
    float       off = 1e30f;
    for (std::size_t q = 0; q + 1 < points.size(); ++q) {
        const glm::vec2 a(points[q]), way = glm::vec2(points[q + 1]) - a;
        const float t = std::clamp(glm::dot(at - a, way) / std::max(glm::dot(way, way), 1e-6f), 0.0f, 1.0f);
        const float d = glm::length(at - (a + way * t));
        if (d < off) { off = d; gap = q; }
    }
    const auto like = [&](const glm::vec4& p) { return glm::vec4(at, p.z, p.w); };
    if (glm::length(at - glm::vec2(points.back())) < off * 0.8f)       points.push_back(like(points.back()));
    else if (glm::length(at - glm::vec2(points.front())) < off * 0.8f) points.insert(points.begin(), like(points.front()));
    else points.insert(points.begin() + static_cast<std::ptrdiff_t>(gap + 1), like((points[gap] + points[gap + 1]) * 0.5f));
}

}  // namespace

void ShowStampsAndSplines(EditorState& st, const std::shared_ptr<Entity>& object) {
    const auto terrain = object->GetComponent<TerrainComponent>();
    if (!terrain || !ImGui::TreeNode("Stamps and splines##terrainstack")) return;
    Shapes      now  = ShapesOn(*object);
    auto&       [stamps, splines] = now;
    const char* what = nullptr;             // what has been changed of them in this frame
    const auto choose = [&](int stamp, int spline) { st.stack_sel_stamp = stamp; st.stack_sel_spline = spline; st.stack_sel_point = -1; };

    ImGui::TextDisabled("Shapes and paths kept apart from the ground: move, resize or delete\n"
                        "them any time and the ground beneath comes back, with your sculpting.");
    char label[48];
    for (int k = 0; k < TerrainStamp::kShapeCount; ++k) {
        if (k) ImGui::SameLine();
        std::snprintf(label, sizeof label, "+ %s##stampadd%d", kShapes[k], k);
        if (!ImGui::SmallButton(label)) continue;
        stamps.push_back(NewStamp(k, InView(st, *object, *terrain), *terrain, stamps.size()));
        choose(static_cast<int>(stamps.size()) - 1, -1);
        what = "Add a stamp";
    }
    for (int k = 0; k < TerrainSpline::kKindCount; ++k) {
        if (k) ImGui::SameLine();
        std::snprintf(label, sizeof label, "+ %s##splineadd%d", k == TerrainSpline::Road ? "Road" : "Ridge", k);
        if (!ImGui::SmallButton(label)) continue;
        splines.push_back(NewSpline(k, InView(st, *object, *terrain), *terrain, splines.size()));
        choose(-1, static_cast<int>(splines.size()) - 1);
        what = "Add a spline";
    }
    ImGui::Checkbox("Handles in the viewport##stack", &st.stack_handles);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Drag a stamp's centre or a spline's point to move it.\n"
                          "Ctrl+click a spline to add a point there; Alt+click a point to remove it.");

    int gone = -1, copied = -1;
    for (int i = 0; i < static_cast<int>(stamps.size()); ++i) {
        TerrainStamp& s = stamps[static_cast<std::size_t>(i)];
        ImGui::PushID(i);
        const bool open = ImGui::TreeNodeEx("##stamp", st.stack_sel_stamp == i ? ImGuiTreeNodeFlags_Selected : 0, "%s  (%s)", s.name.c_str(),
                                            kShapes[std::clamp(s.shape, 0, TerrainStamp::kShapeCount - 1)]);
        if (ImGui::IsItemClicked()) choose(i, -1);
        if (open) {
            ShowStamp(s, what);
            if (ImGui::SmallButton("Delete")) gone = i;
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy")) copied = i;
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (copied >= 0) {
        TerrainStamp s = stamps[static_cast<std::size_t>(copied)];
        s.x += s.radius;
        s.name += " copy";
        stamps.push_back(std::move(s));
        what = "Copy a stamp";
    }
    if (gone >= 0) {
        stamps.erase(stamps.begin() + gone);
        choose(-1, -1);
        what = "Delete a stamp";
    }
    gone = -1;
    for (int i = 0; i < static_cast<int>(splines.size()); ++i) {
        TerrainSpline& s = splines[static_cast<std::size_t>(i)];
        ImGui::PushID(1000 + i);
        const bool open = ImGui::TreeNodeEx("##spline", st.stack_sel_spline == i ? ImGuiTreeNodeFlags_Selected : 0, "%s  (%s, %d points)", s.name.c_str(),
                                            kKinds[std::clamp(s.kind, 0, TerrainSpline::kKindCount - 1)], static_cast<int>(s.points.size()));
        if (ImGui::IsItemClicked()) choose(-1, i);
        if (open) {
            ShowSpline(s, what);
            if (ImGui::SmallButton("Delete")) gone = i;
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (gone >= 0) {
        splines.erase(splines.begin() + gone);
        choose(-1, -1);
        what = "Delete a spline";
    }

    if (what) Change(st, object, what, now);
    if (terrain->HasStack()) {
        if (ImGui::Button("Bake into the ground##stack")) Bake(st, object);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The ground stays as it is; the stamps and splines can no longer be moved.");
    }
    ImGui::TreePop();
}

bool UseStampHandles(EditorState& st, const ViewportPicture& picture, bool mouse_on_picture) {
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) st.stack_dragging = false;
    const auto object  = SelectedTerrain(st);
    const auto terrain = object ? object->GetComponent<TerrainComponent>() : nullptr;
    if (!terrain || !terrain->HasStack() || !st.stack_handles || ToolInHand(st) != TerrainTool::None) {
        st.stack_dragging = false;
        return false;
    }
    const glm::vec3 base = object->GetTransform()->GetWorldPosition();
    const Handle    chosen{st.stack_sel_stamp, st.stack_sel_spline, st.stack_sel_point};
    Shapes          now  = ShapesOn(*object);
    const Handle    here = DrawHandles(now, chosen, picture, base, *terrain);

    // Where the mouse points at a level: the one that the handle had when the drag began, not
    // the ground, which moves with what is dragged.
    const auto on_level = [&](float level) -> std::optional<glm::vec2> {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        if (!picture.has(mouse)) return std::nullopt;
        const auto [from, along] = st.viewport_camera.GetPickingRay(mouse.x - picture.min.x, mouse.y - picture.min.y, picture.size.x, picture.size.y);
        if (std::abs(along.y) < 1e-4f) return std::nullopt;
        const float t = (base.y + level - from.y) / along.y;
        if (t <= 0.0f) return std::nullopt;
        const glm::vec3 at = from + along * t - base;
        return glm::vec2(at.x, at.z);
    };
    const auto level_at = [&](glm::vec2 p) { return terrain->SampleHeightLocal(p.x, p.y); };

    if (st.stack_dragging) {
        const auto was = PlaceOf(now, chosen);
        const auto at  = on_level(st.stack_drag_level);
        if (!was || !at) return true;
        const glm::vec2 to = st.stack_drag_place + (*at - st.stack_drag_from);
        if (to != *was) {
            Place(now, chosen, to);
            Change(st, object, chosen.stamp >= 0 ? "Move a stamp" : "Move a spline point", now, /*in_viewport=*/true);
        }
        return true;
    }
    if (here) {
        const bool is_stamp = here.stamp >= 0;
        ImGui::SetTooltip(is_stamp ? "%s: drag to move it" : "%s: drag the point; Alt+click removes it, Ctrl+click adds one",
                          is_stamp ? now.stamps[static_cast<std::size_t>(here.stamp)].name.c_str() : now.splines[static_cast<std::size_t>(here.spline)].name.c_str());
    }
    if (!mouse_on_picture || !ImGui::IsMouseClicked(ImGuiMouseButton_Left)) return false;
    if (here) {
        auto* points = here.spline >= 0 ? &now.splines[static_cast<std::size_t>(here.spline)].points : nullptr;
        if (points && ImGui::GetIO().KeyAlt) {
            if (points->size() <= 2) return true;            // two make a path
            points->erase(points->begin() + here.point);
            st.stack_sel_point = -1;
            Change(st, object, "Remove a spline point", now, /*in_viewport=*/true);
            return true;
        }
        st.stack_sel_stamp  = here.stamp;
        st.stack_sel_spline = here.spline;
        st.stack_sel_point  = here.point;
        st.stack_drag_place = *PlaceOf(now, here);
        st.stack_drag_level = level_at(st.stack_drag_place);
        if (const auto at = on_level(st.stack_drag_level)) {
            st.stack_dragging  = true;
            st.stack_drag_from = *at;                        // beside the handle's middle: a click alone moves nothing
        }
        return true;
    }
    if (ImGui::GetIO().KeyCtrl && chosen.spline >= 0 && chosen.spline < static_cast<int>(now.splines.size())) {
        auto& points = now.splines[static_cast<std::size_t>(chosen.spline)].points;
        if (points.size() < 2) return false;
        const auto at = on_level(level_at(glm::vec2(points.front())));
        if (!at) return false;
        AddPoint(points, *at);
        Change(st, object, "Add a spline point", now, /*in_viewport=*/true);
        return true;
    }
    return false;
}
