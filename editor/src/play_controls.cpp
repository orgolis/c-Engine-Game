#include "play_controls.h"

#include "play_input.h"
#include "play_settings.h"
#include "play_test_host.h"
#include "play_ui.h"
#include "scene_playback_manager.h"

#include <GLFW/glfw3.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <utility>

namespace schizo::editor {

using namespace schizo::input;

namespace {

/// Every key, mouse button and wheel notch that has a name.
const std::vector<int>& named_keys() {
    static const std::vector<int> all = [] {
        std::vector<int> v;
        for (int c = 32; c <= kMouseWheelDown; ++c) {
            if (c == 349) c = kMouseButton;
            if (key_name(c) != "None") v.push_back(c);
        }
        return v;
    }();
    return all;
}

bool read_real_pad(int id, PadState& out) {
    GLFWgamepadstate g;
    if (!glfwJoystickPresent(id) || !glfwGetGamepadState(id, &g)) return false;
    static_assert(kPadButtons == GLFW_GAMEPAD_BUTTON_LAST + 1);
    for (int i = 0; i < kPadButtons; ++i) out.button[static_cast<size_t>(i)] = g.buttons[i] == GLFW_PRESS;
    out.left = {g.axes[GLFW_GAMEPAD_AXIS_LEFT_X], -g.axes[GLFW_GAMEPAD_AXIS_LEFT_Y]};
    out.right = {g.axes[GLFW_GAMEPAD_AXIS_RIGHT_X], -g.axes[GLFW_GAMEPAD_AXIS_RIGHT_Y]};
    out.left_trigger = g.axes[GLFW_GAMEPAD_AXIS_LEFT_TRIGGER] * 0.5f + 0.5f;
    out.right_trigger = g.axes[GLFW_GAMEPAD_AXIS_RIGHT_TRIGGER] * 0.5f + 0.5f;
    return true;
}

bool any_down(const PadState& p) {
    for (int i = 0; i < kPadInputs; ++i) if (p.down(i)) return true;
    return false;
}

/// What works a menu, and therefore is not the game's while one is shown.
bool works_a_menu(int input) {
    return input == PadA || input == PadB || (input >= PadUp && input <= PadLeft) || (input >= PadLeftStickUp && input <= PadLeftStickLeft);
}

}  // namespace

PlayControls& play_controls() { static PlayControls c; return c; }

bool PlayControls::key_held(const Frame& f, int code) const {
    if (f.stunned) return false;
    if (play_test().holds(code)) return true;
    if (test_frames_ > 0 && std::find(test_keys_.begin(), test_keys_.end(), code) != test_keys_.end()) return true;
    if (is_pad_code(code)) return pad_.down(pad_input(code)) && (pad_held(code) < 0 || pad_.down(pad_held(code)));
    if (code == kMouseWheelUp) return wheel_up_;
    if (code == kMouseWheelDown) return wheel_down_;
    return play_input().down(code);
}

void PlayControls::read_pad(const Frame& f) {
    static const char* const pretended = std::getenv("GWS_TEST_PAD");
    pad_before_ = pad_;
    pad_ = PadState{};
    ++frame_;
    if (pretended) {
        pad_ = pretended_pad(pretended, frame_);
    } else if (f.focused && !f.ignore_real_input) {
        PadState p;
        if (pad_id_ >= 0 && read_real_pad(pad_id_, p)) pad_ = p;
        else pad_id_ = -1;
        // Another one that is pressed takes over.
        if (!any_down(pad_))
            for (int id = 0; id <= GLFW_JOYSTICK_LAST; ++id)
                if (id != pad_id_ && read_real_pad(id, p) && any_down(p)) {
                    pad_id_ = id;
                    pad_ = p;
                    spdlog::info("[controls] gamepad: {}", glfwGetGamepadName(id));
                    break;
                }
    }

    play_input().pad(pad_);
    // The device used last: its names stand on the screen.
    auto& ps = play_settings();
    double mx = mouse_x_, my = mouse_y_;
    if (!f.ignore_real_input) glfwGetCursorPos(f.window, &mx, &my);
    const bool mouse_moved = play_input().is(playtest::TapeFrame::MouseMoved, std::abs(mx - mouse_x_) + std::abs(my - mouse_y_) > 3.0);
    mouse_x_ = mx; mouse_y_ = my;
    if (any_down(pad_)) {
        ps.pad_used = true;
    } else if (ps.pad_used && f.focused) {
        if (mouse_moved || std::any_of(named_keys().begin(), named_keys().end(), [&](int c) { return key_held(f, c); })) ps.pad_used = false;
    }
}

void PlayControls::menu_input(const Frame& f) {
    auto& ps = play_settings();
    // (An input that was just chosen for an action does nothing else until it is let go.)
    const int chosen = is_pad_code(ps.swallowed_key) ? pad_input(ps.swallowed_key) : -1;
    pad_escape_ = ps.rebinding.empty() && ((chosen != PadStart && pad_.down(PadStart)) || (f.menu && chosen != PadB && pad_.down(PadB)));
    for (int i = 0; i < kPadInputs; ++i) {
        bool& held = menus_[static_cast<size_t>(i)];
        if (f.menu && works_a_menu(i)) held = true;
        else if (held && pad_.amount(i) < 0.3f) held = false;
    }
    PlayUi::PadStep step;
    step.on = f.menu && ps.pad_used;
    if (step.on && ps.rebinding.empty() && chosen < 0) {
        static constexpr int from[4][2] = {{PadUp, PadLeftStickUp}, {PadRight, PadLeftStickRight}, {PadDown, PadLeftStickDown}, {PadLeft, PadLeftStickLeft}};
        int dir = -1;
        for (int d = 0; d < 4; ++d) if (pad_.down(from[d][0]) || pad_.down(from[d][1])) dir = d;
        bool go = dir >= 0 && dir != menu_dir_;
        if (go) repeat_ = 0.4f;
        else if (dir >= 0 && (repeat_ -= f.dt) <= 0.0f) { go = true; repeat_ = 0.12f; }
        menu_dir_ = dir;
        static constexpr glm::vec2 way[4] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
        if (go) step.step = way[dir];
        step.press = pad_.down(PadA) && !pad_before_.down(PadA);
        step.release = !pad_.down(PadA) && pad_before_.down(PadA);
    } else {
        menu_dir_ = -1;
    }
    play_ui().pad = step;
}

std::string PlayControls::rebind(const Frame& f) {
    auto& ps = play_settings();
    std::vector<int> codes = named_keys();
    for (int i = 0; i < kPadInputs; ++i) codes.push_back(pad_code(i));
    if (ps.rebinding != waiting_for_) {
        waiting_for_ = ps.rebinding;
        held_at_start_.clear();
        if (!waiting_for_.empty())
            for (int c : codes) if (key_held(f, c)) held_at_start_.push_back(c);
    }
    if (waiting_for_.empty()) return {};
    held_at_start_.erase(std::remove_if(held_at_start_.begin(), held_at_start_.end(), [&](int c) { return !key_held(f, c); }), held_at_start_.end());
    auto was_held = [&](int c) { return std::find(held_at_start_.begin(), held_at_start_.end(), c) != held_at_start_.end(); };
    static constexpr int shoulders[] = {PadLB, PadRB, PadLT, PadRT};
    int got = 0;
    for (int c : codes) {
        if (is_pad_code(c) && std::find(std::begin(shoulders), std::end(shoulders), pad_input(c)) != std::end(shoulders)) continue;
        if (key_held(f, c) && !was_held(c)) { got = c; break; }
    }
    if (is_pad_code(got)) {
        for (int s : shoulders)
            if (pad_.down(s) && !was_held(pad_code(s))) got = pad_code(pad_input(got), s);
    } else if (!got) {
        for (int s : shoulders)
            if (!pad_.down(s) && pad_before_.down(s) && !was_held(pad_code(s))) got = pad_code(s);
    }
    if (!got) return {};
    const bool cancelled = got == GLFW_KEY_ESCAPE || (is_pad_code(got) && pad_input(got) == PadStart);
    if (!cancelled) {
        ps.map.set(waiting_for_, got);
        ps.save();
    }
    spdlog::info("[controls] {} -> {}", waiting_for_, cancelled ? std::string("(cancelled)") : key_name(got));
    ps.rebinding.clear();
    ps.swallowed_key = got;
    return std::exchange(waiting_for_, {});
}

std::string PlayControls::frame(const Frame& f) {
    auto& ps = play_settings();
    auto& pm = *f.play;
    // The wheel: each notch one press (down a frame, up a frame), only while the game has the mouse.
    {
        int steps = static_cast<int>(wheel_notches_);
        wheel_notches_ -= steps;
        steps = static_cast<int>(play_input().wheel(static_cast<float>(steps)));
        if (!pm.IsCursorCaptured()) { wheel_notches_ = 0.0; wheel_up_left_ = wheel_down_left_ = 0; }
        else if (steps > 0) wheel_up_left_ = std::min(4, wheel_up_left_ + steps);
        else if (steps < 0) wheel_down_left_ = std::min(4, wheel_down_left_ - steps);
        wheel_up_ = !wheel_up_ && wheel_up_left_ > 0;
        if (wheel_up_) --wheel_up_left_;
        wheel_down_ = !wheel_down_ && wheel_down_left_ > 0;
        if (wheel_down_) --wheel_down_left_;
    }
    read_pad(f);
    menu_input(f);

    // The key that just ended a rebinding is not the game's until it is let go.
    if (ps.swallowed_key && !key_held(f, ps.swallowed_key)) ps.swallowed_key = 0;
    const int swallowed_pad = is_pad_code(ps.swallowed_key) ? pad_input(ps.swallowed_key) : -1;
    // Sprint on the pad: pressed once, it holds until the stick is let go.
    const int sprint = is_pad_code(ps.map.pad("sprint")) ? pad_input(ps.map.pad("sprint")) : -1;
    if (sprint >= 0 && pad_.down(sprint)) sprint_on_ = true;
    if (glm::length(pad_.left_stick()) < 0.5f) sprint_on_ = false;
    ps.states.update(
        ps.map, [&](int code) { return code != ps.swallowed_key && key_held(f, code); },
        [&](int input) {
            if (f.stunned || input == swallowed_pad || menus_[static_cast<size_t>(input)]) return 0.0f;
            return input == sprint && sprint_on_ ? 1.0f : pad_.amount(input);
        });

    // The right stick turns the view.
    if (!f.stunned && !f.menu) {
        const glm::vec2 look = pad_look(pad_) * ps.map.pad_sensitivity * (ps.states.down("aim") ? 0.5f : 1.0f) * std::min(f.dt, 0.1f);
        pm.OnStickLook(look.x * 3.2f, look.y * 2.0f);
    }
    pm.SetActions(&ps.states);
    pm.SetLook(ps.map.mouse_sensitivity, ps.map.invert_y);

    const std::string rebound = rebind(f);
    test_down_ = test_frames_ > 0 && !test_keys_.empty() ? test_keys_.front() : 0;
    if (test_frames_ > 0) --test_frames_;
    return rebound;
}

}  // namespace schizo::editor
