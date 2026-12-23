#include "viewport_bar.h"

#include "editor_state.h"
#include "render_settings.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>

using schizo::editor::GizmoMode;

static bool Playing(const EditorState& st) { return st.scene_playback_manager && st.scene_playback_manager->IsPlaying(); }

void ShowCameraMenu(EditorState& st) {
    if (!ImGui::BeginMenu("Camera", !Playing(st))) return;      // in Play it is the game's
    auto& camera = st.viewport_camera;

    float speed = camera.GetFlySpeed();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0f);
    if (ImGui::SliderFloat("Fly speed (m/s)", &speed, 0.5f, 2000.0f, "%.1f", ImGuiSliderFlags_Logarithmic)) camera.SetFlySpeed(speed);
    ImGui::SetItemTooltip("Near the ground. It grows with height.");
    float reach = camera.GetViewDistance();
    using Settings = schizo::editor::RenderSettings;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 11.0f);
    if (ImGui::SliderFloat("View distance (m)", &reach, Settings::kMinViewDistance, Settings::kMaxViewDistance, "%.0f",
                           ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp))
        camera.SetViewDistance(reach);
    ImGui::SetItemTooltip("How far the editor shows, for you alone.\nA camera of the game has its own: Far, in the Inspector.");
    if (ImGui::MenuItem("Reset Camera")) camera.Reset();

    ImGui::Separator();
    const glm::vec3 at = camera.GetPosition();
    float yaw = std::fmod(camera.GetYaw(), 360.0f);
    if (yaw < 0.0f) yaw += 360.0f;
    ImGui::TextDisabled("Position %.1f, %.1f, %.1f", at.x, at.y, at.z);
    ImGui::TextDisabled("Yaw %.1f°, pitch %.1f°", yaw, camera.GetPitch());
    ImGui::TextDisabled("Picture %.0f x %.0f", st.viewport_panel_size.x, st.viewport_panel_size.y);

    ImGui::Separator();
    static constexpr const char* kControls[][2] = {
        {"Middle drag",            "look around"},
        {"Alt + middle drag",      "orbit the point under the cursor"},
        {"Right drag",             "pan"},
        {"Scroll",                 "zoom to the cursor"},
        {"WASD or arrows, Q and E", "fly, down and up (Shift: four times as fast)"},
        {"Right mouse + scroll",   "fly speed"},
        {"F",                      "frame the selected object"},
        {"1, 2, 3",                "move, rotate, scale it"},
    };
    if (ImGui::BeginTable("##controls", 2, ImGuiTableFlags_SizingFixedFit)) {
        for (const auto& [input, does] : kControls) {
            ImGui::TableNextColumn(); ImGui::TextUnformatted(input);
            ImGui::TableNextColumn(); ImGui::TextDisabled("%s", does);
        }
        ImGui::EndTable();
    }
    ImGui::EndMenu();
}

// Signs are drawn: not every font has them. `r` is half their size.
using Sign = void (*)(ImDrawList& on, ImVec2 centre, float r, ImU32 color);

static void PlaySign(ImDrawList& on, ImVec2 c, float r, ImU32 color) {
    on.AddTriangleFilled({c.x - 0.7f * r, c.y - r}, {c.x + r, c.y}, {c.x - 0.7f * r, c.y + r}, color);
}

static void StopSign(ImDrawList& on, ImVec2 c, float r, ImU32 color) {
    on.AddRectFilled({c.x - 0.8f * r, c.y - 0.8f * r}, {c.x + 0.8f * r, c.y + 0.8f * r}, color, 1.0f);
}

static void FullScreenSign(ImDrawList& on, ImVec2 c, float r, ImU32 color) {      // four corners
    for (const float x : {-r, r})
        for (const float y : {-r, r}) {
            const ImVec2 corner[] = {{c.x + 0.3f * x, c.y + y}, {c.x + x, c.y + y}, {c.x + x, c.y + 0.3f * y}};
            on.AddPolyline(corner, 3, color, 0.12f * ImGui::GetFontSize());
        }
}

// A button of the bar, a little lower than the bar itself: a sign, a word, or both.
// `room`: for the word, when it changes and what comes after it must not move.
static bool Tool(const char* id, Sign sign, const char* word, const ImVec4& back, const char* tip, float room = 0.0f) {
    const ImGuiStyle& style = ImGui::GetStyle();
    const float edge = std::floor(0.1f * ImGui::GetFrameHeight()), r = 0.32f * ImGui::GetFontSize();
    const float between = sign && word ? style.ItemInnerSpacing.x : 0.0f;
    const ImVec2 text = word ? ImGui::CalcTextSize(word) : ImVec2(0.0f, 0.0f);
    const ImVec2 size(2.0f * style.FramePadding.x + (sign ? 2.0f * r : 0.0f) + between + std::max(text.x, room),
                      ImGui::GetFrameHeight() - 2.0f * edge);

    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + edge);
    ImGui::PushStyleColor(ImGuiCol_Button, back);
    const bool hit = ImGui::Button(id, size);
    ImGui::PopStyleColor();
    ImGui::SetItemTooltip("%s", tip);
    if (hit) ImGui::SetWindowFocus("Viewport");      // and the keys work there, as after a click on the picture

    const ImVec2 a = ImGui::GetItemRectMin();
    const float x = a.x + style.FramePadding.x, y = a.y + 0.5f * size.y;
    const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
    if (sign) sign(*ImGui::GetWindowDrawList(), {x + r, y}, r, color);
    if (word) ImGui::GetWindowDrawList()->AddText({x + (sign ? 2.0f * r : 0.0f) + between, y - 0.5f * text.y}, color, word);
    return hit;
}

static bool Lit(const EditorState& st, GizmoMode mode) { return st.show_gizmo && st.transform_gizmo.GetMode() == mode; }

static void Choose(EditorState& st, GizmoMode mode) {
    st.show_gizmo = !Lit(st, mode);              // the lit one once more: no handles
    st.transform_gizmo.SetMode(mode);
}

void ViewportToolKeys(EditorState& st) {
    const ImGuiIO& io = ImGui::GetIO();
    if (Playing(st) || !st.viewport_input_focused || st.gizmo_dragging || io.WantTextInput || io.KeyCtrl || io.KeyAlt) return;
    // A terrain tool has its own use for them: its brushes and layers.
    if (st.terrain_sculpt_active || st.terrain_paint_active || st.terrain_water_active || st.foliage_paint_active) return;
    if (ImGui::IsKeyPressed(ImGuiKey_1, false)) Choose(st, GizmoMode::Translate);
    if (ImGui::IsKeyPressed(ImGuiKey_2, false)) Choose(st, GizmoMode::Rotate);
    if (ImGui::IsKeyPressed(ImGuiKey_3, false)) Choose(st, GizmoMode::Scale);
}

bool ShowViewportTools(EditorState& st) {
    const bool playing = Playing(st);
    const float gap = ImGui::GetFontSize();
    const ImVec4 lit = ImGui::GetStyleColorVec4(ImGuiCol_Button), off(0.0f, 0.0f, 0.0f, 0.0f);
    const ImVec4 play = playing ? ImVec4(0.42f, 0.10f, 0.03f, 1.0f) : ImVec4(0.04f, 0.22f, 0.08f, 1.0f);      // a warm red, a green

    ImGui::SameLine(0.0f, gap);
    ImGui::PushStyleVarX(ImGuiStyleVar_ItemSpacing, 0.25f * gap);
    const float room = std::max(ImGui::CalcTextSize("Play").x, ImGui::CalcTextSize("Stop").x);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.5f * play.x, 1.5f * play.y, 1.5f * play.z, 1.0f));
    const bool play_or_stop = playing ? Tool("##play", StopSign, "Stop", play, "Back to editing (F5)", room)
                                      : Tool("##play", PlaySign, "Play", play, "Play this scene (F5)", room);
    ImGui::PopStyleColor();

    ImGui::SameLine(0.0f, gap);
    ImGui::BeginDisabled(playing || st.gizmo_dragging);
    const auto handles = [&](const char* id, const char* word, GizmoMode mode, const char* tip) {
        if (Tool(id, nullptr, word, Lit(st, mode) && !playing ? lit : off, tip)) Choose(st, mode);
    };
    handles("##move", "Move", GizmoMode::Translate, "Handles that move the selected object (1).\nOnce more: no handles.");
    handles("##rotate", "Rotate", GizmoMode::Rotate, "Handles that rotate the selected object (2).\nOnce more: no handles.");
    handles("##scale", "Scale", GizmoMode::Scale, "Handles that scale the selected object (3).\nOnce more: no handles.");
    ImGui::EndDisabled();

    ImGui::SameLine(0.0f, gap);
    if (Tool("##full", FullScreenSign, nullptr, off, "The viewport over the whole screen, and back (F11)")) st.request_fullscreen_toggle = true;
    ImGui::PopStyleVar();
    return play_or_stop;
}
