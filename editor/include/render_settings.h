#pragma once
// ============================================================================
// render_settings — the graphics quality a person can actually choose
// (performance audit items F3, F4, F6, F7).
//
// WHAT WAS WRONG. The engine had a master off-switch for every expensive
// effect -- GWS_NO_FX, plus GWS_NO_SSR, GWS_NO_CLOUDS, GWS_NO_DDGI,
// GWS_NO_VOLUMETRIC, GWS_NO_FROXEL and GWS_NO_WATER -- and they were
// ENVIRONMENT VARIABLES. This engine is launched from the Hub, so the single
// most effective performance control in the codebase was unreachable by the
// people who needed it most. That is a recorded prior failure repeating: ray
// -traced reflections were once gated behind GWS_SSR_RT and the user had no
// way to set it.
//
// There was also no preset of any kind. The per-effect toggles existed and
// worked, scattered through the Post-Processing panel, so a user on weak
// hardware had to find each one and already know which were expensive.
//
// WHY A PRESET BEATS TURNING THE DIALS DOWN. A pass that does not run costs
// nothing. A pass at reduced sample count still pays its full-screen read and
// write, which on integrated graphics -- where bandwidth, not arithmetic, is
// the scarce resource -- is most of its cost. So Low DISABLES passes rather
// than lowering their quality.
//
// This file is deliberately free of Vulkan, ImGui and the filesystem-in-header
// so the decision logic (which preset implies which effects, what a malformed
// file falls back to, how a custom edit is detected) is testable headlessly.
// ============================================================================

#include <cstdint>
#include <filesystem>
#include <string>

namespace schizo::editor {

enum class QualityPreset { Low, Medium, High, Custom };

const char* quality_preset_name(QualityPreset p);
/// Parse a preset name; unknown text yields High, because a settings file we
/// cannot read must not silently downgrade someone's visuals.
QualityPreset quality_preset_from_name(const std::string& s);

struct RenderSettings {
    QualityPreset preset = QualityPreset::High;

    /// Fraction of the window's framebuffer the 3D scene renders at.
    ///
    /// The single control that scales every resolution-dependent cost at once,
    /// and the reason it exists: before this the renderer drew at a hardcoded
    /// 1920x1080 no matter the window, so a smaller display did MORE pixel work
    /// than it could display.
    float render_scale = 1.0f;
    /// Below 100 %: make the full-size picture out of the small one and the frames before it
    /// (picture_upscale.h), instead of stretching it. In no preset, and neither is how much
    /// it sharpens (0..1).
    bool  upscaling = true;
    float upscale_sharpness = 0.5f;
    /// Frames per second the card shall reach by drawing the scene smaller when it must
    /// (held_rate.h), never below `hold_smallest` of each side. 0: off. In no preset. It upscales
    /// whatever `upscaling` says; render_scale is the largest size then.
    int   hold_fps      = 0;
    float hold_smallest = 0.5f;

    bool ssao       = true;
    /// Which ambient-occlusion technique, as gpu::AoTechnique's index:
    /// 0 SSAO, 1 HBAO, 2 HDAO, 3 GTAO, 4 VXAO, 5 RT. Not part of a preset --
    /// a preset decides whether AO runs, this decides how. The editor's
    /// dropdown used to forget the choice every launch (create() hardcodes
    /// GTAO). A technique the device cannot run falls back to GTAO.
    int  ao_technique = 3;
    bool ssr        = true;
    bool clouds     = true;
    bool volumetric = true;
    /// Volumetric fog ALLOWED (0.9.4): it runs where the scene has fog (its Atmosphere,
    /// its fog volumes) and costs nothing where it has none. On at Medium and High
    /// (~0.2 ms at 1080p); before 0.9.4 it was a global fog, opt-in everywhere.
    bool froxel     = true;
    /// Caustics (0.9.3): the sun through glass and water, focused and coloured.
    /// 0 off (glass casts a plain shadow), 1 low, 2 medium, 3 high -- the photon
    /// map's size (512, 1024, 2048 per side). Costs only where something throws them.
    int  caustics   = 2;
    bool ddgi       = false;   // also needs hardware ray tracing

    /// How far the sun's shadow reaches from the camera (0.9.5; metres). It fades over
    /// its last 15%; beyond, the ground is lit -- and no shadow ray is traced, which is
    /// most of a ray-traced frame. Before 0.9.5 ray-traced shadows reached 1000 m.
    float shadow_distance = 250.0f;
    /// How far detail reaches (0.9.5): every mesh's LOD distances, how far out the ground
    /// stays fine, every foliage layer's draw distance and the light shafts' reach, times this.
    /// 1 is what they were authored at.
    float detail_distance = 1.5f;
    /// How far the editor's own camera shows (metres); the game's cameras have their
    /// Far. The default reaches from corner to corner of a map of 16 km. In no preset:
    /// what it costs depends on the map, not on the machine.
    float editor_view_distance = 25000.0f;
    /// How many minutes after a change the editor makes a copy of what is not saved
    /// (autosave.h); 0: never. In no preset either.
    int  autosave_minutes = 2;
    /// The editor draws less often while nobody works with it (editor_rest.h). In no preset.
    bool editor_rests = true;
    /// Each Play is written down (play_record.h), for "once more" and for a crash report. In no
    /// preset, and off until somebody wants it.
    bool record_play = false;
    /// Whether an AI assistant may work in the editor (assistant_link.h): 0 it asks, 1 always,
    /// 2 never. In no preset.
    int  assistant = 0;
    /// What View > Show draws over the picture (debug_shapes.h, show_to_text). In no preset.
    std::string show;
    /// Foliage drawn as GPU-culled instances (0.9.14, FOLIAGE_PATH=gpu) instead
    /// of one draw item per plant (classic). GWS_FOLIAGE_GPU=1/0 overrides it.
    bool foliage_gpu = false;
    /// Leave out the parts of a detailed model that only show their backs before the card
    /// sees them (VulkanGBuffer::set_cull_cluster_backs, CLUSTER_BACKFACES). The same
    /// picture either way. In no preset: whether it pays depends on the models.
    bool cluster_backfaces = false;

    /// How much of the graphics card the models of a scene may take, in MB; 0: what the driver
    /// gives, less a reserve (near_first.h). What has no room is not shown, the furthest first.
    /// In no preset: it depends on the card.
    int model_memory_mb = 0;

    /// A folder or web address where several computers keep finished models and collision shapes
    /// together (assets/shared_store.h); empty: none. In no preset.
    std::string shared_cache;
    bool        shared_cache_give = true;      // and put there what is made here

    /// Take hardware ray tracing when the device offers it.
    ///
    /// The single most expensive thing measured in this engine. On an RTX 3060
    /// with a trivial scene -- 18 draws, 96k triangles -- the deferred lighting
    /// pass costs **10-12 ms**, about 94% of measured GPU time, because its
    /// ray-query variant casts shadow rays per pixel and loops them for soft
    /// shadows. Off, the lighting pass compiles its non-RT shader instead.
    ///
    /// Applies at startup: the shader variant is chosen when the pipeline is
    /// created, and the device must be told before it enables the extension.
    bool ray_tracing = true;

    /// Rays per pixel for ray-traced soft shadows, per light (1..8).
    /// Linear in cost, and the cost it is linear in is the largest in the frame.
    int shadow_rays = 8;

    /// Present with vsync. Off uncaps the frame rate where the driver allows it.
    ///
    /// Not a performance setting so much as a MEASUREMENT one: with vsync on,
    /// the CPU's fence wait absorbs both "the GPU is busy" and "the frame is
    /// waiting for the monitor", and the two are indistinguishable. Turn it off
    /// to find out which you have.
    bool vsync = true;

    /// Set every effect flag and the render scale from `p`. Custom is a no-op:
    /// it means "the user has hand-edited these", so applying it must not
    /// overwrite the very choices it stands for.
    void apply_preset(QualityPreset p);

    /// Which preset these flags correspond to, or Custom when they match none.
    /// Used to move the UI back off "Custom" when a hand edit happens to land
    /// exactly on a preset.
    QualityPreset detect_preset() const;

    /// Clamp to the supported range. Called on load, because a hand-edited file
    /// with render_scale = 0 would produce a zero-sized swapchain image and a
    /// device loss rather than a visible mistake.
    void sanitize();

    static constexpr float kMinScale = 0.25f;
    static constexpr float kMaxScale = 1.0f;
    static constexpr int   kMinModelMemory = 64, kMaxModelMemory = 1024 * 1024;   // MB
    static constexpr float kMinViewDistance = 100.0f;
    static constexpr float kMaxViewDistance = 100000.0f;
    static constexpr int   kMaxAutosaveMinutes = 60;
};

/// Serialise to the same shape every other document in this engine uses:
/// KEY=VALUE lines, every field written, unknown keys ignored, parsing that
/// always succeeds.
std::string render_settings_to_text(const RenderSettings& s);
void        render_settings_from_text(const std::string& text, RenderSettings& out);

/// Per-machine, not per-project: this is about the hardware in front of you.
/// False only when the file cannot be read or written.
bool load_render_settings(RenderSettings& out);
bool save_render_settings(const RenderSettings& s);
/// After this, save_render_settings() does nothing (and reports success): a
/// process running with GWS_RENDER_SETTINGS_OVERRIDE must not write its
/// overridden values into the user's file.
void block_render_settings_saves();
/// An exported game: its graphics settings in this file, not the machine's
/// (the editor's) -- a player's choices for one game, picked on first start
/// from the GPU like the editor's.
void set_render_settings_file(const std::filesystem::path& file);

/// A sane starting preset for the device actually present. An integrated GPU
/// should get a usable first launch without anyone finding the settings menu,
/// because the first launch is where a person decides whether the engine works.
QualityPreset preset_for_device(bool is_integrated, uint64_t vram_bytes);

}  // namespace schizo::editor
