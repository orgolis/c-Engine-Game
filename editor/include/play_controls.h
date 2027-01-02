#pragma once

// ============================================================================
// PlayControls -- what the player presses in Play, once a frame.
// ============================================================================
//
// Reads the keyboard, the mouse buttons, the wheel and the gamepad, and says by
// action what is pressed (play_settings().states): movement, weapons, abilities
// and scripts ask that. With it:
//
//   - the right stick turns the view, slower while aiming;
//   - a click on the pad's sprint input holds until the left stick is let go;
//   - while a menu is shown the pad walks through its buttons: the left stick or
//     the cross moves, A presses, B and Start are its Escape;
//   - Rebind Action takes the next key, mouse button or pad input (LB, RB, LT and RT
//     when they are let go, so that LB+X can be chosen too);
//   - play_settings().pad_used says which device was used last.
//
// The pad is the one that was pressed last of those plugged in. GWS_TEST_PAD
// (input/gamepad.h) pretends one for a test run.

#include "input/gamepad.h"

#include <array>
#include <string>
#include <vector>

struct GLFWwindow;

namespace schizo::editor {

class ScenePlaybackManager;

class PlayControls {
public:
    struct Frame {
        GLFWwindow*           window = nullptr;
        ScenePlaybackManager* play = nullptr;
        float dt = 0.0f;
        bool  stunned = false;             // the player: nothing it presses counts
        bool  ignore_real_input = false;   // an automated run: the person at the computer is not the player
        bool  menu = false;                // a menu is shown (a modal document, the game's own pause menu, online)
        bool  focused = true;              // the window has the keyboard
    };
    /// Read everything. Returns the action that a rebinding just gave a new key ("" none).
    std::string frame(const Frame& f);

    /// The wheel turned (+ up), as the window reports it.
    void wheel(double notches) { wheel_notches_ += notches; }
    /// Hold these keys for so many frames, as the player would (tests).
    void hold_keys(std::vector<int> keys, int frames) { test_keys_ = std::move(keys); test_frames_ = frames; }
    /// The key held by hold_keys (0 none): the editor's own checks see it as a real one.
    int  held_test_key() const { return test_down_; }
    /// The wheel's notches since the last frame, for somebody else than the game.
    double take_wheel() { const double n = wheel_notches_; wheel_notches_ = 0.0; return n; }
    /// The pad says Escape: Start, or B in a menu.
    bool pad_escape() const { return pad_escape_; }

private:
    bool key_held(const Frame& f, int code) const;
    void read_pad(const Frame& f);
    void menu_input(const Frame& f);
    std::string rebind(const Frame& f);

    double wheel_notches_ = 0.0;
    int    wheel_up_left_ = 0, wheel_down_left_ = 0;   // notches still to give, each a frame down and a frame up
    bool   wheel_up_ = false, wheel_down_ = false;

    std::vector<int> test_keys_;
    int              test_frames_ = 0, test_down_ = 0;

    input::PadState pad_, pad_before_;
    int    pad_id_ = -1;
    int    frame_ = 0;
    bool   sprint_on_ = false;
    bool   pad_escape_ = false;
    double mouse_x_ = 0.0, mouse_y_ = 0.0;
    std::array<bool, input::kPadInputs> menus_{};   // pressed while a menu was up: not the game's until let go
    float  repeat_ = 0.0f;                          // until a held direction steps again
    int    menu_dir_ = -1;

    std::string      waiting_for_;                  // the action being rebound, and what was held when it began
    std::vector<int> held_at_start_;
};

PlayControls& play_controls();

}  // namespace schizo::editor
