#pragma once

// Colours for players who see some of them alike. What they would lose of a colour is moved to where
// they do see it: with weak red or green a red turns towards magenta and a green towards yellow-blue
// shades that stay apart, with weak blue the blue goes into the red.
// Used for the game's menus, marks and bars, not for the world.

#include <algorithm>
#include <cmath>
#include <string_view>

namespace schizo::ui {

enum class ColorHelp { Off, WeakRed, WeakGreen, WeakBlue };

inline ColorHelp& color_help() { static ColorHelp now = ColorHelp::Off; return now; }

inline ColorHelp color_help_named(std::string_view name) {
    return name == "Weak red" ? ColorHelp::WeakRed : name == "Weak green" ? ColorHelp::WeakGreen : name == "Weak blue" ? ColorHelp::WeakBlue : ColorHelp::Off;
}

/// What an eye with that weakness sees of a colour (all linear, 0..1).
inline void seen_with(ColorHelp weak, const float in[3], float out[3]) {
    // Red, green: Vienot, Brettel, Mollon 1999. Blue: Machado, Oliveira, Fernandes 2009 at full strength.
    static constexpr float kRed[9]   = {0.11238f, 0.88762f, 0.0f,  0.11238f, 0.88762f, 0.0f,  0.00401f, -0.00401f, 1.0f};
    static constexpr float kGreen[9] = {0.29275f, 0.70725f, 0.0f,  0.29275f, 0.70725f, 0.0f, -0.02234f,  0.02234f, 1.0f};
    static constexpr float kBlue[9]  = {1.255528f, -0.076749f, -0.178779f, -0.078411f, 0.930809f, 0.147602f, 0.004733f, 0.691367f, 0.3039f};
    const float* m = weak == ColorHelp::WeakRed ? kRed : weak == ColorHelp::WeakGreen ? kGreen : kBlue;
    for (int i = 0; i < 3; ++i) out[i] = weak == ColorHelp::Off ? in[i] : std::clamp(m[i * 3] * in[0] + m[i * 3 + 1] * in[1] + m[i * 3 + 2] * in[2], 0.0f, 1.0f);
}

/// A colour as it should look (sRGB, 0..1), changed so that it stays apart from others. Grey stays grey.
inline void help_color(ColorHelp weak, float& r, float& g, float& b) {
    if (weak == ColorHelp::Off) return;
    const auto lin = [](float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); };
    const auto enc = [](float c) { c = std::clamp(c, 0.0f, 1.0f); return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f; };
    const float in[3] = {lin(std::clamp(r, 0.0f, 1.0f)), lin(std::clamp(g, 0.0f, 1.0f)), lin(std::clamp(b, 0.0f, 1.0f))};
    float seen[3];
    seen_with(weak, in, seen);
    const float lost[3] = {in[0] - seen[0], in[1] - seen[1], in[2] - seen[2]};
    if (weak == ColorHelp::WeakBlue) {
        r = enc(in[0] + 0.7f * lost[2]);
        g = enc(in[1]);
        b = enc(in[2]);
    } else {
        r = enc(in[0]);
        g = enc(in[1] + 0.7f * lost[0]);
        b = enc(in[2] + 0.7f * lost[0]);
    }
}

}  // namespace schizo::ui
