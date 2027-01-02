#include "photo_mode.h"

#include "asset_path_util.h"
#include "editor_state.h"
#include "input/gamepad.h"
#include "play_settings.h"

#include <GLFW/glfw3.h>
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <utility>

namespace schizo::editor {

namespace {

namespace fs = std::filesystem;

/// The player's folder for pictures; the working folder when there is none.
fs::path pictures() {
    if (const char* set = std::getenv("GWS_PICTURES_DIR")) return utf8_path(set);
#ifdef _WIN32
    const char* home = std::getenv("USERPROFILE");
#else
    const char* home = std::getenv("HOME");
#endif
    return home ? utf8_path(home) / "Pictures" : fs::path("Pictures");
}

/// A name as a folder can have it.
std::string as_folder(const std::string& name) {
    std::string out;
    for (const char c : name) out += static_cast<unsigned char>(c) < 32 || std::string("<>:\"/\\|?*").find(c) != std::string::npos ? '_' : c;
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    return out.empty() ? "Game" : out;
}

/// The first gamepad that is there.
bool gamepad(GLFWgamepadstate& s) {
    for (int id = 0; id <= GLFW_JOYSTICK_LAST; ++id)
        if (glfwJoystickIsGamepad(id) && glfwGetGamepadState(id, &s)) return true;
    return false;
}

glm::quat turned(float yaw, float pitch, float roll) {
    return glm::angleAxis(glm::radians(yaw), glm::vec3(0, 1, 0)) * glm::angleAxis(glm::radians(pitch), glm::vec3(1, 0, 0)) *
           glm::angleAxis(glm::radians(roll), glm::vec3(0, 0, 1));
}

}  // namespace

PhotoMode& photo_mode() {
    static PhotoMode one;
    return one;
}

void PhotoMode::begin(EditorState& st) {
    if (!allowed || st.game_pause_open) return;
    if (st.online_game.networked()) { st.set_status("No photo mode while others play along"); return; }
    const ViewCamera now = view_camera(st, 16.0f / 9.0f);
    const glm::mat3  to_world = glm::transpose(glm::mat3(now.view));
    const glm::vec3  forward = -to_world[2];
    from_  = at_ = now.position;
    yaw_   = glm::degrees(std::atan2(-forward.x, -forward.z));
    pitch_ = glm::degrees(std::asin(std::clamp(forward.y, -1.0f, 1.0f)));
    roll_  = 0.0f;
    fov_   = std::clamp(now.proj[1][1] != 0.0f ? glm::degrees(2.0f * std::atan(1.0f / std::abs(now.proj[1][1]))) : 60.0f, 5.0f, 120.0f);
    was_paused_ = st.scene_playback_manager->IsPaused();
    st.scene_playback_manager->SetPaused(true);
    game_  = st.project.name;
    said_.clear();
    shoot_ = false;
    on_    = true;
    spdlog::info("[photo] the game stands still; the camera is free");
}

void PhotoMode::end(EditorState& st) {
    on_ = false;
    if (st.scene_playback_manager->IsPlaying() && !was_paused_) st.scene_playback_manager->SetPaused(false);
}

void PhotoMode::frame(EditorState& st, GLFWwindow* window, float dt, bool listens, int test_key) {
    const bool playing = st.scene_playback_manager && st.scene_playback_manager->IsPlaying();
    if (!playing) { if (on_) end(st); return; }
    if (said_for_ > 0.0f) said_for_ -= dt;

    const auto key = [&](int k) { return listens && k > 0 && (k == test_key || (k <= GLFW_KEY_LAST && glfwGetKey(window, k) == GLFW_PRESS)); };
    GLFWgamepadstate pad{};
    const bool has_pad = on_ && listens && gamepad(pad);
    const auto button = [&](int b) { return has_pad && pad.buttons[b] == GLFW_PRESS; };
    const auto pressed = [&](Press which, bool down) { return std::exchange(held_[which], down) != down && down; };

    const bool toggle = pressed(Toggle, key(play_settings().map.key("photo_mode")));
    const bool leave  = pressed(Leave, key(GLFW_KEY_ESCAPE) || button(GLFW_GAMEPAD_BUTTON_B));
    const bool shoot  = pressed(Shoot, key(GLFW_KEY_ENTER) || (listens && ImGui::IsKeyPressed(ImGuiKey_Enter, false)) || button(GLFW_GAMEPAD_BUTTON_A) ||
                                       (listens && glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS));
    const bool blur   = pressed(Blur, key(GLFW_KEY_F) || button(GLFW_GAMEPAD_BUTTON_X));
    const bool text   = pressed(Text, key(GLFW_KEY_H) || button(GLFW_GAMEPAD_BUTTON_Y));
    if (!on_) { if (toggle) begin(st); return; }
    if (toggle || leave) { end(st); return; }
    if (shoot) shoot_ = true;
    if (blur) blur_ = !blur_;
    if (text) text_ = !text_;

    const auto axis = [&](int a, float dead) { const float v = has_pad ? pad.axes[a] : 0.0f; return std::abs(v) < dead ? 0.0f : v; };
    const auto trigger = [&](int a) { return has_pad ? std::max(0.0f, 0.5f * (pad.axes[a] + 1.0f)) : 0.0f; };
    const auto two = [&](bool more, bool less) { return (more ? 1.0f : 0.0f) - (less ? 1.0f : 0.0f); };
    const glm::vec3 way(two(key(GLFW_KEY_D), key(GLFW_KEY_A)) + axis(GLFW_GAMEPAD_AXIS_LEFT_X, 0.18f),
                        two(key(GLFW_KEY_SPACE) || button(GLFW_GAMEPAD_BUTTON_DPAD_UP), key(GLFW_KEY_LEFT_CONTROL) || button(GLFW_GAMEPAD_BUTTON_DPAD_DOWN)),
                        two(key(GLFW_KEY_S), key(GLFW_KEY_W)) + axis(GLFW_GAMEPAD_AXIS_LEFT_Y, 0.18f));
    const glm::quat q = turned(yaw_, pitch_, 0.0f);
    at_ += (q * glm::vec3(way.x, 0.0f, way.z) + glm::vec3(0.0f, way.y, 0.0f)) * (key(GLFW_KEY_LEFT_SHIFT) ? 12.0f : 3.0f) * dt;
    if (const float gone = glm::distance(at_, from_); leash > 0.0f && gone > leash) at_ = from_ + (at_ - from_) * (leash / gone);
    roll_ = std::clamp(roll_ + (two(key(GLFW_KEY_Q), key(GLFW_KEY_E)) + two(button(GLFW_GAMEPAD_BUTTON_LEFT_BUMPER), button(GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER))) * 30.0f * dt, -90.0f, 90.0f);
    strength_ = std::clamp(strength_ + two(key(GLFW_KEY_C), key(GLFW_KEY_X)) * 0.5f * dt, 0.05f, 1.0f);
    look(axis(GLFW_GAMEPAD_AXIS_RIGHT_X, 0.14f) * 1200.0f * dt, axis(GLFW_GAMEPAD_AXIS_RIGHT_Y, 0.14f) * 1200.0f * dt,
         (trigger(GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER) - trigger(GLFW_GAMEPAD_AXIS_LEFT_TRIGGER)) * 10.0f * dt);
}

void PhotoMode::look(float dx, float dy, float wheel) {
    if (!on_) return;
    const float speed = 0.1f * fov_ / 60.0f * play_settings().map.mouse_sensitivity;      // slower through a long lens
    yaw_   = std::remainder(yaw_ - dx * speed, 360.0f);
    pitch_ = std::clamp(pitch_ - dy * speed, -89.0f, 89.0f);
    fov_   = std::clamp(fov_ * std::pow(0.92f, wheel), 5.0f, 120.0f);
}

ViewCamera PhotoMode::camera(float aspect) const {
    ViewCamera cam;
    const glm::quat q = turned(yaw_, pitch_, roll_);
    cam.position = at_;
    cam.view = glm::lookAt(at_, at_ + q * glm::vec3(0.0f, 0.0f, -1.0f), q * glm::vec3(0.0f, 1.0f, 0.0f));
    cam.proj = glm::perspective(glm::radians(fov_), aspect, 0.1f, 10000.0f);
    return cam;
}

void PhotoMode::lens(gws::renderer::gpu::LensLook& look) const {
    if (!on_) return;
    look.motion = false;      // nothing moves but the camera
    if (!blur_) return;
    look.focus          = true;
    look.distance       = 0.0f;
    look.strength       = strength_;
    look.strength_front = 1.0f;
}

void PhotoMode::draw(ImDrawList* dl, const ImVec2& min, const ImVec2& max) const {
    if (!on_) return;
    const float k = std::clamp((max.y - min.y) / 1080.0f, 0.7f, 2.0f), size = 18.0f * k;
    ImFont*     font = ImGui::GetFont();
    const auto line = [&](const std::string& s, float from_bottom) {
        const ImVec2 wide = font->CalcTextSizeA(size, FLT_MAX, 0.0f, s.c_str());
        const ImVec2 at((min.x + max.x - wide.x) * 0.5f, max.y - from_bottom * k - wide.y);
        dl->AddRectFilled(ImVec2(at.x - 12.0f * k, at.y - 6.0f * k), ImVec2(at.x + wide.x + 12.0f * k, at.y + wide.y + 6.0f * k), IM_COL32(10, 14, 20, 170), 5.0f * k);
        dl->AddText(font, size, at, IM_COL32(235, 240, 250, 255), s.c_str());
    };
    if (said_for_ > 0.0f) line(said_, 64.0f);
    if (!text_) return;
    char percent[16];
    std::snprintf(percent, sizeof percent, "%.0f", static_cast<double>(strength_ * 100.0f));
    line(game_texts().shown(ui::engine_says("engine.photo.keys", {blur_ ? ui::engine_says("engine.photo.sharp", {percent}) : ui::engine_says("engine.photo.blur")})), 24.0f);
}

std::optional<fs::path> PhotoMode::take() {
    if (!on_ || !std::exchange(shoot_, false)) return std::nullopt;
    const fs::path folder = pictures() / utf8_path(as_folder(game_));
    std::error_code ec;
    fs::create_directories(folder, ec);
    const std::time_t now = std::time(nullptr);
    char stamp[40] = "picture";
    if (const std::tm* t = std::localtime(&now)) std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H.%M.%S", t);
    fs::path file = folder / (std::string(stamp) + ".png");
    for (int n = 2; fs::exists(file, ec) && n < 100; ++n) file = folder / (std::string(stamp) + " (" + std::to_string(n) + ").png");
    return file;
}

void PhotoMode::saved(const fs::path& file, bool ok) {
    said_     = game_texts().shown(ok ? ui::engine_says("engine.photo.saved", {utf8_text(file)}) : ui::engine_says("engine.photo.not_saved", {utf8_text(file.parent_path())}));
    said_for_ = 4.0f;
    if (ok) spdlog::info("[photo] {}", said_);
    else spdlog::error("[photo] {}", said_);
}

}  // namespace schizo::editor
