#pragma once
/**
 * @file photo_mode.h
 * @brief The game stands still, and the camera is the player's: fly around, zoom, tilt, blur what
 *        is out of focus, save the picture.
 *
 * The action `photo_mode` (F8) begins and ends it in Play, also in the middle of a replay
 * (play_record.h), which goes on where it stood. An exported game has it when its export
 * settings say so, and never while others play along: their game does not wait.
 *
 * It reads the real keyboard, mouse and gamepad itself: the game hears nothing meanwhile.
 */

#include "view_camera.h"
#include "vulkan/lens_numbers.h"

#include <glm/glm.hpp>

#include <array>
#include <filesystem>
#include <optional>
#include <string>

struct EditorState;
struct GLFWwindow;
struct ImDrawList;
struct ImVec2;

namespace schizo::editor {

class PhotoMode {
public:
    bool  allowed = true;            // an exported game may not have it
    float leash = 0.0f;              // how far the camera gets from where it began, in m; 0: as far as it likes

    bool on() const { return on_; }

    /// Once a frame, before the game's input is read. `listens`: the keys are meant for the game's
    /// view. `test_key`: one that an automated run holds (0: none).
    void frame(EditorState& st, GLFWwindow* window, float dt, bool listens, int test_key);
    /// The way the mouse has gone since the last frame, and its wheel.
    void look(float dx, float dy, float wheel);

    ViewCamera camera(float aspect) const;
    /// Its own depth of field, over the scene's.
    void lens(gws::renderer::gpu::LensLook& look) const;

    /// What the keys do, and where the last picture went.
    void draw(ImDrawList* dl, const ImVec2& min, const ImVec2& max) const;

    /// A picture of this frame is wanted: the file it goes to. Once for each.
    std::optional<std::filesystem::path> take();
    /// What became of it.
    void saved(const std::filesystem::path& file, bool ok);

private:
    enum Press : unsigned char { Toggle, Leave, Shoot, Blur, Text, kPresses };
    void begin(EditorState& st);
    void end(EditorState& st);

    bool       on_ = false, was_paused_ = false, text_ = true;
    std::array<bool, kPresses> held_{};
    glm::vec3  from_{0.0f}, at_{0.0f};
    float      yaw_ = 0.0f, pitch_ = 0.0f, roll_ = 0.0f, fov_ = 60.0f;       // degrees
    bool       blur_ = false;
    float      strength_ = 0.5f;
    bool       shoot_ = false;
    std::string game_, said_;
    float      said_for_ = 0.0f;
};

/// The one of this program.
PhotoMode& photo_mode();

}  // namespace schizo::editor
