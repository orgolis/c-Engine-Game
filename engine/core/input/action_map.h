#pragma once

// ============================================================================
// Action map -- which key, mouse button or pad button does what, by name.
// ============================================================================
//
// The player's controls are actions (move_forward, jump, fire, ability_1,
// ...), each bound to a key or a mouse button, and to an input of a gamepad
// (input/gamepad.h). The engine knows the defaults;
// a project can change them and add its own actions (input.cfg in the
// project: `inventory = I`); a player can rebind them in the game (saved per
// user and project). Scripts ask for actions, not keys (Action Pressed), so a
// rebinding reaches them too.
//
// Codes are GLFW key codes; mouse buttons are kMouseButton + 0..7; the mouse
// wheel is kMouseWheelUp / kMouseWheelDown (one press per notch).
//
//   # input.cfg / controls.txt
//   jump = Space, Pad A
//   fire = Mouse Left, Pad RT
//   ability_1 = 1, Pad LB+X      (X while LB is held)
//   inventory = I                (a line without a pad leaves the pad as it was;
//                                 `Pad None` takes it away)
//   mouse_sensitivity = 1.0
//   invert_y = false
//   pad_sensitivity = 1.0        (how fast the right stick turns the view)
//
// Pure: names, defaults and the text format. Checked by tools/controls_check.

#include "input/gamepad.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace schizo::input {

inline constexpr int kMouseButton = 1000;   // + 0 left, 1 right, 2 middle, 3.. extra
inline constexpr int kMouseWheelUp = 1008, kMouseWheelDown = 1009;

/// "Space", "Left Shift", "Mouse Left", "F6", "A"...; "None" for 0 / unknown.
inline std::string key_name(int code) {
    if (is_pad_code(code)) return pad_name(code);
    if (code >= kMouseButton && code < kMouseButton + 8) {
        static const char* m[] = {"Mouse Left", "Mouse Right", "Mouse Middle", "Mouse 4", "Mouse 5", "Mouse 6", "Mouse 7", "Mouse 8"};
        return m[code - kMouseButton];
    }
    if (code == kMouseWheelUp) return "Wheel Up";
    if (code == kMouseWheelDown) return "Wheel Down";
    if ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')) return std::string(1, static_cast<char>(code));
    if (code >= 290 && code <= 314) return "F" + std::to_string(code - 289);
    if (code >= 320 && code <= 329) return "Numpad " + std::to_string(code - 320);
    static const struct { int code; const char* name; } k[] = {
        {32, "Space"}, {39, "'"}, {44, ","}, {45, "-"}, {46, "."}, {47, "/"}, {59, ";"}, {61, "="},
        {91, "["}, {92, "\\"}, {93, "]"}, {96, "`"},
        {256, "Escape"}, {257, "Enter"}, {258, "Tab"}, {259, "Backspace"}, {260, "Insert"}, {261, "Delete"},
        {262, "Right"}, {263, "Left"}, {264, "Down"}, {265, "Up"}, {266, "Page Up"}, {267, "Page Down"},
        {268, "Home"}, {269, "End"}, {280, "Caps Lock"},
        {340, "Left Shift"}, {341, "Left Ctrl"}, {342, "Left Alt"}, {344, "Right Shift"}, {345, "Right Ctrl"}, {346, "Right Alt"},
    };
    for (const auto& e : k) if (e.code == code) return e.name;
    return "None";
}

/// The code for a name (case does not matter); 0 when unknown or "None".
inline int key_code(const std::string& name) {
    std::string n;
    for (char c : name) n += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    while (!n.empty() && std::isspace(static_cast<unsigned char>(n.back()))) n.pop_back();
    if (n.empty() || n == "none") return 0;
    if (const int pad = pad_code_for(n)) return pad;
    for (int c = 1; c <= kMouseWheelDown; ++c) {
        if (c == 400) c = kMouseButton;   // skip the gap between keys and mouse buttons
        const std::string kn = key_name(c);
        if (kn == "None") continue;
        std::string l;
        for (char ch : kn) l += static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (l == n) return c;
    }
    // A few other spellings.
    if (n == "shift") return 340;
    if (n == "ctrl" || n == "control") return 341;
    if (n == "alt") return 342;
    if (n == "esc") return 256;
    if (n == "lmb") return kMouseButton;
    if (n == "rmb") return kMouseButton + 1;
    return 0;
}

struct ActionBinding {
    std::string action;
    int         key = 0;
    std::string label;   // shown in a controls menu ("Move forward")
    int         pad = 0; // the same action on a gamepad
};

class ActionMap {
public:
    ActionMap() { reset(); }

    /// The engine's defaults for the player's controls.
    void reset() {
        b_.clear();
        auto add = [&](const char* a, int k, const char* l, int pad = 0) { b_.push_back({a, k, l, pad}); };
        add("move_forward", 'W', "Move forward", pad_code(PadLeftStickUp));
        add("move_back", 'S', "Move back", pad_code(PadLeftStickDown));
        add("move_left", 'A', "Move left", pad_code(PadLeftStickLeft));
        add("move_right", 'D', "Move right", pad_code(PadLeftStickRight));
        add("jump", 32, "Jump / climb up", pad_code(PadA));
        add("sprint", 340, "Sprint", pad_code(PadLS));
        add("crouch", 341, "Crouch / slide", pad_code(PadDown));
        add("dash", 'V', "Dash", pad_code(PadB));
        add("fire", kMouseButton, "Fire", pad_code(PadRT));
        add("aim", kMouseButton + 1, "Aim", pad_code(PadLT));
        add("reload", 'R', "Reload", pad_code(PadX));
        add("interact", 'E', "Use / pick up", pad_code(PadY));
        add("guard", 342, "Guard (hold)", pad_code(PadLB));           // Left Alt
        add("parry", 'F', "Parry", pad_code(PadRB));
        add("lock_on", kMouseButton + 2, "Lock on", pad_code(PadRS));  // the middle button
        // The abilities: one of eight buttons while LB is held.
        static constexpr int ability_pad[8] = {PadX, PadY, PadB, PadA, PadUp, PadRight, PadDown, PadLeft};
        for (int i = 1; i <= 8; ++i)
            b_.push_back({"ability_" + std::to_string(i), '0' + i, "Ability " + std::to_string(i), pad_code(ability_pad[i - 1], PadLB)});
        add("next_weapon", kMouseWheelDown, "Next weapon", pad_code(PadRight));
        add("prev_weapon", kMouseWheelUp, "Previous weapon", pad_code(PadLeft));
        add("last_weapon", 'Q', "Last weapon", pad_code(PadUp));
        for (int i = 1; i <= 4; ++i)
            b_.push_back({"weapon_" + std::to_string(i), 0, "Weapon " + std::to_string(i)});
        add("journal", 'J', "Quests");
        add("map", 'M', "Map");
        add("factions", 'U', "Factions");
        add("players", 'O', "Players");
        add("boards", 'L', "Leaderboards");
        add("chat", 257, "Chat");                // Enter
        add("build", 'B', "Build");
        add("take_down", 'H', "Take a building down");
        add("quick_save", 295, "Quick save");    // F6
        add("quick_load", 298, "Quick load");    // F9
        add("photo_mode", 297, "Photo mode");    // F8
        pad_sensitivity = 1.0f;
        mouse_sensitivity = 1.0f;
        invert_y = false;
    }

    int key(const std::string& action) const {
        for (const auto& x : b_) if (x.action == action) return x.key;
        return 0;
    }
    /// Its input on a gamepad (0: none).
    int pad(const std::string& action) const {
        for (const auto& x : b_) if (x.action == action) return x.pad;
        return 0;
    }
    std::string label(const std::string& action) const {
        for (const auto& x : b_) if (x.action == action) return x.label.empty() ? action : x.label;
        return action;
    }
    bool has(const std::string& action) const {
        for (const auto& x : b_) if (x.action == action) return true;
        return false;
    }
    /// Bind `action` to `key` (a new action is added), or to an input of a pad when
    /// `key` is one: an action has one of each. Another action that had it gives it
    /// up, so one key never does two things.
    void set(const std::string& action, int key) { bind(action, key, is_pad_code(key) ? &ActionBinding::pad : &ActionBinding::key); }
    const std::vector<ActionBinding>& bindings() const { return b_; }

    float mouse_sensitivity = 1.0f;   // multiplies the engine's look speed
    bool  invert_y = false;
    float pad_sensitivity = 1.0f;     // multiplies how fast the right stick turns the view

    /// Read `action = Key` lines over what is there (unknown keys are
    /// reported, the rest still read). `label action = Text` names an action.
    std::vector<std::string> read(const std::string& text) {
        std::vector<std::string> errors;
        std::istringstream in(text);
        std::string line;
        int ln = 0;
        while (std::getline(in, line)) {
            ++ln;
            const size_t hash = line.find('#');
            if (hash != std::string::npos) line = line.substr(0, hash);
            const size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
            if (k.empty()) continue;
            if (k == "mouse_sensitivity") { mouse_sensitivity = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.05f, 10.0f); continue; }
            if (k == "pad_sensitivity") { pad_sensitivity = std::clamp(static_cast<float>(std::atof(v.c_str())), 0.05f, 10.0f); continue; }
            if (k == "invert_y") { invert_y = v == "true" || v == "1" || v == "on"; continue; }
            if (k.rfind("label ", 0) == 0) {
                const std::string a = trim(k.substr(6));
                if (!has(a)) b_.push_back({a, 0, v, 0});
                for (auto& x : b_) if (x.action == a) x.label = v;
                continue;
            }
            // `Key`, `Key, Pad Input` or `Pad Input` (the key called , stands alone).
            std::string pad;
            if (is_pad_text(v)) pad.swap(v);
            else if (const size_t comma = v.rfind(','); comma != std::string::npos && is_pad_text(trim(v.substr(comma + 1)))) {
                pad = trim(v.substr(comma + 1));
                v = trim(v.substr(0, comma));
            }
            auto unknown = [&](const std::string& name) { errors.push_back("line " + std::to_string(ln) + ": unknown key '" + name + "'"); };
            if (!v.empty()) {
                const int code = key_code(v);
                if (code != 0 || v == "None") bind(k, code, &ActionBinding::key);
                else unknown(v);
            }
            if (!pad.empty()) {
                const int code = pad_code_for(pad);
                if (code != 0 || pad == "Pad None") bind(k, code, &ActionBinding::pad);
                else unknown(pad);
            }
        }
        return errors;
    }
    std::string text() const {
        static const ActionMap engine;   // the defaults: a pad input taken away from one is written down
        std::string s;
        for (const auto& x : b_)
            s += x.action + " = " + key_name(x.key) + (x.pad ? ", " + pad_name(x.pad) : engine.pad(x.action) ? ", Pad None" : "") + "\n";
        char buf[64];
        std::snprintf(buf, sizeof buf, "mouse_sensitivity = %.2f\n", static_cast<double>(mouse_sensitivity));
        s += buf;
        std::snprintf(buf, sizeof buf, "pad_sensitivity = %.2f\n", static_cast<double>(pad_sensitivity));
        s += buf;
        s += std::string("invert_y = ") + (invert_y ? "true" : "false") + "\n";
        return s;
    }

private:
    void bind(const std::string& action, int code, int ActionBinding::* which) {
        if (code != 0)
            for (auto& x : b_) if (x.*which == code && x.action != action) x.*which = 0;
        for (auto& x : b_)
            if (x.action == action) { x.*which = code; return; }
        b_.push_back({action, 0, {}, 0});
        b_.back().*which = code;
    }
    static bool is_pad_text(const std::string& s) {
        return s.size() > 4 && std::tolower(static_cast<unsigned char>(s[0])) == 'p' && std::tolower(static_cast<unsigned char>(s[1])) == 'a' &&
               std::tolower(static_cast<unsigned char>(s[2])) == 'd' && s[3] == ' ';
    }
    static std::string trim(const std::string& s) {
        const size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) return {};
        return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
    }
    std::vector<ActionBinding> b_;
};

/// Pressed this frame, held, released this frame -- from what a reader says
/// about each action's key and its input on a pad (call update once a frame).
class ActionStates {
public:
    template <class KeyDown>
    void update(const ActionMap& m, KeyDown&& key_down) {
        update(m, key_down, [](int) { return 0.0f; });
    }
    /// `pad_amount(input)`: how far a pad's input is pressed, 0 to 1.
    template <class KeyDown, class PadAmount>
    void update(const ActionMap& m, KeyDown&& key_down, PadAmount&& pad_amount) {
        prev_.swap(now_);
        now_.clear();
        std::array<float, kPadInputs> pad{};
        for (int i = 0; i < kPadInputs; ++i) pad[static_cast<size_t>(i)] = pad_amount(i);
        // `LB+X` and `X` are two bindings. Which of them a press is was decided when X
        // went down, and stays so until X is let go.
        for (int i = 0; i < kPadInputs; ++i) {
            int& with = pressed_with_[static_cast<size_t>(i)];
            if (pad[static_cast<size_t>(i)] < kPadDown) { with = kUp; continue; }
            if (with != kUp) continue;
            with = -1;
            for (const auto& b : m.bindings())
                if (b.pad && pad_input(b.pad) == i && pad_held(b.pad) >= 0 && pad[static_cast<size_t>(pad_held(b.pad))] >= kPadDown) with = pad_held(b.pad);
        }
        for (const auto& b : m.bindings()) {
            float v = b.key != 0 && key_down(b.key) ? 1.0f : 0.0f;
            if (b.pad) {
                const auto i = static_cast<size_t>(pad_input(b.pad));
                const int held = pad_held(b.pad);
                const bool its_own = pressed_with_[i] == kUp ? held < 0 : pressed_with_[i] == held;
                if (its_own) v = std::max(v, pad[i]);
            }
            now_.push_back({b.action, v});
        }
    }
    /// How far it is pressed: 1 for a key, anything up to 1 for a trigger or a stick.
    float value(const std::string& a) const { return find(now_, a); }
    bool  down(const std::string& a) const { return find(now_, a) >= kPadDown; }
    bool  pressed(const std::string& a) const { return down(a) && find(prev_, a) < kPadDown; }
    bool  released(const std::string& a) const { return !down(a) && find(prev_, a) >= kPadDown; }
    void  clear() { now_.clear(); prev_.clear(); pressed_with_ = all_up(); }

private:
    static constexpr int kUp = -2;   // not pressed; -1: pressed alone; else what was held when it went down
    static std::array<int, kPadInputs> all_up() { std::array<int, kPadInputs> a; a.fill(kUp); return a; }
    static float find(const std::vector<std::pair<std::string, float>>& v, const std::string& a) {
        for (const auto& x : v) if (x.first == a) return x.second;
        return 0.0f;
    }
    std::vector<std::pair<std::string, float>> now_, prev_;
    std::array<int, kPadInputs> pressed_with_ = all_up();
};

}  // namespace schizo::input
