#pragma once

// ============================================================================
// Gamepad -- what a pad says, as numbers and as names the action map can bind.
// ============================================================================
//
// A pad's input is a button, a trigger, or one of the four directions of a stick.
// Each has an amount, 0 to 1: a button is one or the other, a trigger and a stick
// anything between. An action is bound to one of them (`jump = Space, Pad A`) or to
// one while another is held (`ability_1 = 1, Pad LB+X`).
//
//   buttons    Pad A, B, X, Y, LB, RB, Back, Start, Guide, LS, RS, Up, Right, Down, Left
//   triggers   Pad LT, RT
//   sticks     Pad Left Stick Up / Right / Down / Left, Pad Right Stick Up / ...
//
// Pure: the window's own reading of a pad is in the editor's play_controls.cpp.
// Checked by tools/controls_check.

#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace schizo::input {

/// The inputs of a pad. The buttons are in GLFW's order.
enum PadInput : int {
    PadA, PadB, PadX, PadY, PadLB, PadRB, PadBack, PadStart, PadGuide, PadLS, PadRS, PadUp, PadRight, PadDown, PadLeft,
    PadLT, PadRT,
    PadLeftStickUp, PadLeftStickRight, PadLeftStickDown, PadLeftStickLeft,
    PadRightStickUp, PadRightStickRight, PadRightStickDown, PadRightStickLeft,
    kPadInputs
};

inline constexpr int   kPadButtons = PadLeft + 1;
inline constexpr int   kPadFirst = 1100;   // the codes from here on are a pad's (see action_map.h for keys and the mouse)
inline constexpr int   kPadLast = kPadFirst + 32 * (kPadInputs + 1) - 1;
inline constexpr float kPadDown = 0.5f;    // from this amount on an input counts as pressed

/// The code of an input, or of an input while `held` (another one) is held.
constexpr int  pad_code(int input, int held = -1) { return kPadFirst + 32 * (held + 1) + input; }
constexpr bool is_pad_code(int code) { return code >= kPadFirst && code <= kPadLast && (code - kPadFirst) % 32 < kPadInputs; }
constexpr int  pad_input(int code) { return (code - kPadFirst) % 32; }
constexpr int  pad_held(int code) { return (code - kPadFirst) / 32 - 1; }   // -1: nothing has to be held

inline const char* pad_input_name(int input) {
    static const char* const names[kPadInputs] = {
        "A", "B", "X", "Y", "LB", "RB", "Back", "Start", "Guide", "LS", "RS", "Up", "Right", "Down", "Left", "LT", "RT",
        "Left Stick Up", "Left Stick Right", "Left Stick Down", "Left Stick Left",
        "Right Stick Up", "Right Stick Right", "Right Stick Down", "Right Stick Left"};
    return input >= 0 && input < kPadInputs ? names[input] : "None";
}

/// "A", "LB+X": as a prompt on the screen shows it.
inline std::string pad_short_name(int code) {
    if (!is_pad_code(code)) return "None";
    const int held = pad_held(code);
    return (held >= 0 ? std::string(pad_input_name(held)) + "+" : std::string()) + pad_input_name(pad_input(code));
}
/// "Pad A", "Pad LB+X": as a settings file has it.
inline std::string pad_name(int code) { return is_pad_code(code) ? "Pad " + pad_short_name(code) : std::string("None"); }

/// The code for "Pad A" or "Pad LB+X" (case does not matter); 0 when it is none.
inline int pad_code_for(const std::string& name) {
    auto lower = [](const std::string& s) {
        std::string l;
        for (char c : s) l += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        while (!l.empty() && std::isspace(static_cast<unsigned char>(l.back()))) l.pop_back();
        size_t a = 0;
        while (a < l.size() && std::isspace(static_cast<unsigned char>(l[a]))) ++a;
        return l.substr(a);
    };
    const std::string n = lower(name);
    if (n.rfind("pad ", 0) != 0) return 0;
    auto input = [&](const std::string& s) {
        const std::string l = lower(s);
        for (int i = 0; i < kPadInputs; ++i) if (lower(pad_input_name(i)) == l) return i;
        return -1;
    };
    const size_t plus = n.find('+');
    const int held = plus == std::string::npos ? -1 : input(n.substr(4, plus - 4));
    const int in = input(plus == std::string::npos ? n.substr(4) : n.substr(plus + 1));
    if (in < 0 || (plus != std::string::npos && (held < 0 || held == in))) return 0;
    return pad_code(in, held);
}

/// What a pad says now. Sticks: right and up are positive.
struct PadState {
    std::array<bool, kPadButtons> button{};
    glm::vec2 left{0.0f}, right{0.0f};
    float     left_trigger = 0.0f, right_trigger = 0.0f;

    /// A stick without its dead zone: 0 in the middle (no stick rests there exactly), 1 at the rim.
    static glm::vec2 without_dead_zone(glm::vec2 v, float dead) {
        const float len = glm::length(v);
        if (len <= dead) return glm::vec2(0.0f);
        return v / len * std::min(1.0f, (len - dead) / (0.97f - dead));
    }
    glm::vec2 left_stick() const { return without_dead_zone(left, 0.18f); }
    glm::vec2 right_stick() const { return without_dead_zone(right, 0.14f); }

    float amount(int input) const {
        if (input < 0 || input >= kPadInputs) return 0.0f;
        if (input < kPadButtons) return button[static_cast<size_t>(input)] ? 1.0f : 0.0f;
        if (input == PadLT) return left_trigger;
        if (input == PadRT) return right_trigger;
        const bool is_left = input < PadRightStickUp;
        const glm::vec2 s = is_left ? left_stick() : right_stick();
        switch ((input - PadLeftStickUp) % 4) {
            case 0:  return std::max(0.0f, s.y);
            case 1:  return std::max(0.0f, s.x);
            case 2:  return std::max(0.0f, -s.y);
            default: return std::max(0.0f, -s.x);
        }
    }
    bool down(int input) const { return amount(input) >= kPadDown; }
};

/// How fast the right stick turns the view: parts of a full turn speed, right and up.
/// Little near the middle, for aiming.
inline glm::vec2 pad_look(const PadState& p) {
    const glm::vec2 s = p.right_stick();
    const float len = glm::length(s);
    return len > 0.0f ? s / len * std::pow(len, 1.8f) : s;
}

/// A pretended pad for a test run, one entry after the other, separated by commas:
///   <input>@<frame>[~<frames>]            Pad A@60, or RT@80~30: held that long (4 frames without a number)
///   <input>+<input>@...                   both
///   LS:<x>/<y>@..., RS:<x>/<y>@...        a stick, right and up positive
inline PadState pretended_pad(const std::string& script, int frame) {
    PadState p;
    size_t from = 0;
    while (from < script.size()) {
        size_t to = script.find(',', from);
        if (to == std::string::npos) to = script.size();
        std::string item = script.substr(from, to - from);
        from = to + 1;
        const size_t at = item.rfind('@');
        if (at == std::string::npos) continue;
        int first = 0, frames = 4;
        std::sscanf(item.c_str() + at + 1, "%d~%d", &first, &frames);
        if (frame < first || frame >= first + frames) continue;
        item.resize(at);
        float x = 0.0f, y = 0.0f;
        if (std::sscanf(item.c_str(), "LS:%f/%f", &x, &y) == 2) { p.left = {x, y}; continue; }
        if (std::sscanf(item.c_str(), "RS:%f/%f", &x, &y) == 2) { p.right = {x, y}; continue; }
        const int code = pad_code_for(item.rfind("Pad ", 0) == 0 ? item : "Pad " + item);
        if (!code) continue;
        for (const int i : {pad_input(code), pad_held(code)}) {
            if (i < 0) continue;
            if (i < kPadButtons) p.button[static_cast<size_t>(i)] = true;
            else if (i == PadLT) p.left_trigger = 1.0f;
            else if (i == PadRT) p.right_trigger = 1.0f;
        }
    }
    return p;
}

}  // namespace schizo::input
