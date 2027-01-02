#pragma once

#include <array>

namespace schizo::scene {

/// How a scene is shown: the effects over the picture, the strength of its ambient light, how soft
/// its shadows are, its clouds and light shafts. Kept in the scene file like its fog, so every
/// scene has its own and an exported game looks like the editor. What the player's machine
/// decides (whether clouds are drawn at all, in how many steps) is not here: render_settings.h.
struct SceneLook {
    bool  bloom = true;
    bool  auto_exposure = true;
    float ambient = 0.25f;              // sky and ambient light; 0: what no lamp reaches is black
    float shadow_softness = 0.35f;      // how far light spreads into a shadow
    float shadow_light = 0.05f;         // the light that is left in the middle of one

    bool  chromatic = false;   float chromatic_amount = 0.005f;
    bool  vignette = false;    float vignette_strength = 0.5f, vignette_radius = 0.75f;
    bool  grain = false;       float grain_amount = 0.05f;
    bool  sharpen = false;     float sharpen_amount = 0.5f;
    bool  lens = false;        float lens_amount = 0.15f;
    bool  grade = false;       float temperature = 0.0f, tint = 0.0f, saturation = 1.0f, contrast = 1.0f, brightness = 1.0f;
    bool  posterize = false;   float posterize_levels = 8.0f;
    bool  pixelate = false;    float pixelate_size = 4.0f;
    bool  scanlines = false;   float scanline_strength = 0.3f;

    // The camera's lens and shutter. A distance of 0 is whatever is in the middle of the picture.
    bool  focus = false;       float focus_distance = 0.0f, focus_strength = 0.3f, focus_front = 1.0f;
    bool  motion = false;      float motion_amount = 0.5f;

    float shafts_strength = 1.0f, shafts_density = 0.03f, shafts_glow = 0.8f, shafts_distance = 80.0f;

    float cloud_cover = 0.52f, cloud_scale = 0.0012f, cloud_wisps = 0.25f, cloud_brightness = 2.0f, cloud_density = 1.5f;
    float cloud_extinction = 0.08f, cloud_wind = 8.0f, cloud_bottom = 600.0f, cloud_top = 1200.0f, cloud_flatness = 50000.0f;

    bool operator==(const SceneLook&) const = default;
};

/// One value of a look: its line in the scene file and how the editor shows it.
struct LookField {
    const char* key;                       // LOOK_<key>= in the file
    const char* group;                     // the heading it stands under
    const char* label;
    bool  SceneLook::* flag = nullptr;     // one of the two
    float SceneLook::* number = nullptr;
    float low = 0.0f, high = 1.0f;
    const char* format = "%.2f";
    bool  SceneLook::* only_with = nullptr;   // shown while this is on
    const char* hint = nullptr;
};

inline constexpr auto kLookFields = [] {
    using L = SceneLook;
    constexpr const char *light = "Light", *camera = "Camera", *fx = "Color FX", *grade = "Color grade", *style = "Stylized", *shafts = "Light shafts", *clouds = "Clouds";
    return std::array{
        LookField{"BLOOM", light, "Bloom", &L::bloom},
        LookField{"AUTO_EXPOSURE", light, "Auto-exposure", &L::auto_exposure},
        LookField{"AMBIENT", light, "Ambient / sky light", nullptr, &L::ambient, 0.0f, 1.0f, "%.2f", nullptr, "0: surfaces with no light on them are black."},
        LookField{"SHADOW_SOFTNESS", light, "Shadow softness", nullptr, &L::shadow_softness, 0.0f, 1.0f, "%.2f", nullptr, "How far light spreads into a shadow. 0 is a hard edge."},
        LookField{"SHADOW_LIGHT", light, "Light in shadows", nullptr, &L::shadow_light, 0.0f, 0.5f, "%.2f", nullptr, "Light that still reaches the middle of a shadow. 0 is pure black, which looks flat."},

        LookField{"FOCUS", camera, "Depth of field", &L::focus, nullptr, 0.0f, 1.0f, "", nullptr, "What is nearer or farther than the focus is blurred."},
        LookField{"FOCUS_DISTANCE", camera, "Focus", nullptr, &L::focus_distance, 0.0f, 1000.0f, "%.1f m", &L::focus, "0: whatever is in the middle of the picture."},
        LookField{"FOCUS_STRENGTH", camera, "Blur", nullptr, &L::focus_strength, 0.0f, 1.0f, "%.2f", &L::focus, "How quickly things get blurred away from the focus."},
        LookField{"FOCUS_FRONT", camera, "Blur in front", nullptr, &L::focus_front, 0.0f, 1.0f, "%.2f", &L::focus, "0: what is nearer than the focus stays sharp, such as a weapon in the hand."},
        LookField{"MOTION", camera, "Motion blur", &L::motion, nullptr, 0.0f, 1.0f, "", nullptr, "What moves fast is smeared along its way. Seen in Play."},
        LookField{"MOTION_AMOUNT", camera, "Shutter", nullptr, &L::motion_amount, 0.0f, 1.0f, "%.2f", &L::motion, "How long it is open: 1 is a 60th of a second."},

        LookField{"CHROMATIC", fx, "Chromatic aberration", &L::chromatic},
        LookField{"CHROMATIC_AMOUNT", fx, "Chroma amount", nullptr, &L::chromatic_amount, 0.0f, 0.05f, "%.4f", &L::chromatic},
        LookField{"VIGNETTE", fx, "Vignette", &L::vignette},
        LookField{"VIGNETTE_STRENGTH", fx, "Vignette strength", nullptr, &L::vignette_strength, 0.0f, 1.0f, "%.2f", &L::vignette},
        LookField{"VIGNETTE_RADIUS", fx, "Vignette radius", nullptr, &L::vignette_radius, 0.2f, 1.2f, "%.2f", &L::vignette},
        LookField{"GRAIN", fx, "Film grain", &L::grain},
        LookField{"GRAIN_AMOUNT", fx, "Grain amount", nullptr, &L::grain_amount, 0.0f, 0.3f, "%.2f", &L::grain},
        LookField{"SHARPEN", fx, "Sharpen", &L::sharpen},
        LookField{"SHARPEN_AMOUNT", fx, "Sharpen amount", nullptr, &L::sharpen_amount, 0.0f, 2.0f, "%.2f", &L::sharpen},
        LookField{"LENS", fx, "Lens distortion", &L::lens},
        LookField{"LENS_AMOUNT", fx, "Distort (barrel/pincushion)", nullptr, &L::lens_amount, -0.5f, 0.5f, "%.2f", &L::lens},

        LookField{"GRADE", grade, "Enable grading", &L::grade},
        LookField{"TEMPERATURE", grade, "Temperature", nullptr, &L::temperature, -1.0f, 1.0f, "%.2f", &L::grade},
        LookField{"TINT", grade, "Tint", nullptr, &L::tint, -1.0f, 1.0f, "%.2f", &L::grade},
        LookField{"SATURATION", grade, "Saturation", nullptr, &L::saturation, 0.0f, 2.0f, "%.2f", &L::grade},
        LookField{"CONTRAST", grade, "Contrast", nullptr, &L::contrast, 0.5f, 2.0f, "%.2f", &L::grade},
        LookField{"BRIGHTNESS", grade, "Brightness", nullptr, &L::brightness, 0.5f, 2.0f, "%.2f", &L::grade},

        LookField{"POSTERIZE", style, "Posterize", &L::posterize},
        LookField{"POSTERIZE_LEVELS", style, "Levels", nullptr, &L::posterize_levels, 2.0f, 32.0f, "%.0f", &L::posterize},
        LookField{"PIXELATE", style, "Pixelate", &L::pixelate},
        LookField{"PIXELATE_SIZE", style, "Block size (px)", nullptr, &L::pixelate_size, 1.0f, 32.0f, "%.0f", &L::pixelate},
        LookField{"SCANLINES", style, "Scanlines (CRT)", &L::scanlines},
        LookField{"SCANLINE_STRENGTH", style, "Scanline strength", nullptr, &L::scanline_strength, 0.0f, 1.0f, "%.2f", &L::scanlines},

        LookField{"SHAFTS", shafts, "Strength##shafts", nullptr, &L::shafts_strength, 0.0f, 5.0f, "%.2f", nullptr, "Sunlight that is seen in the air. 0: none."},
        LookField{"SHAFTS_DENSITY", shafts, "Density##shafts", nullptr, &L::shafts_density, 0.0f, 0.2f, "%.3f", nullptr, "How thick the air is. A scene with fog takes the fog's."},
        LookField{"SHAFTS_GLOW", shafts, "Glow toward sun##shafts", nullptr, &L::shafts_glow, 0.0f, 0.95f},
        LookField{"SHAFTS_DISTANCE", shafts, "Reach##shafts", nullptr, &L::shafts_distance, 10.0f, 300.0f, "%.0f m"},

        LookField{"CLOUD_COVER", clouds, "Coverage", nullptr, &L::cloud_cover, 0.0f, 1.0f, "%.2f", nullptr, "How much of the sky they cover. 0: a clear sky."},
        LookField{"CLOUD_SCALE", clouds, "Fineness", nullptr, &L::cloud_scale, 0.0004f, 0.004f, "%.4f", nullptr, "Lower: larger clouds."},
        LookField{"CLOUD_WISPS", clouds, "Wispiness", nullptr, &L::cloud_wisps},
        LookField{"CLOUD_BRIGHTNESS", clouds, "Brightness##clouds", nullptr, &L::cloud_brightness, 0.5f, 6.0f},
        LookField{"CLOUD_DENSITY", clouds, "Density##clouds", nullptr, &L::cloud_density, 0.1f, 4.0f},
        LookField{"CLOUD_EXTINCTION", clouds, "Extinction", nullptr, &L::cloud_extinction, 0.01f, 0.4f, "%.3f", nullptr, "How much light they swallow."},
        LookField{"CLOUD_WIND", clouds, "Wind speed", nullptr, &L::cloud_wind, 0.0f, 40.0f, "%.1f m/s"},
        LookField{"CLOUD_BOTTOM", clouds, "Bottom", nullptr, &L::cloud_bottom, 100.0f, 2000.0f, "%.0f m"},
        LookField{"CLOUD_TOP", clouds, "Top", nullptr, &L::cloud_top, 200.0f, 4000.0f, "%.0f m"},
        LookField{"CLOUD_FLATNESS", clouds, "Sky flatness", nullptr, &L::cloud_flatness, 10000.0f, 200000.0f, "%.0f"},
    };
}();

}  // namespace schizo::scene
