#pragma once
// Live switches: the engine's debug views, A/B switches, tunables and logs in
// one list, each still set by its environment variable at start (GWS_NO_SSR=1
// ...), and each changeable while the editor runs (View > Debug switches).
//
//   if (gws::live::on(gws::live::NoSsr)) ...           // a flag
//   int v = gws::live::int_or(gws::live::WaterDebug, 0);  // a number, or a default
//
// A read is one relaxed atomic load, cheap enough for a per-entity loop. The
// code that reads a switch reads it where it is used, every time -- never into
// a `static const` -- or the switch is only ever its value at start.
//
// `Start` switches are read once while the engine starts (device features,
// target sizes); the list shows them, read-only, so the panel tells the whole
// story and their scenario lines can be copied with the rest.

#include <atomic>
#include <cstdint>
#include <string>

namespace gws::live {

enum class Kind : uint8_t {
    Flag,       // on when its variable is set (any value)
    FlagZero,   // on when its variable is "0" (GWS_WATER_FFT=0: the FFT waves off)
    Int,        // a number in [min, max]; `choices` names each value ("off|a|b")
    Float,      // a number in [min, max]
};
enum class When : uint8_t { Live, Start };

// X(id, variable, group, kind, when, min, max, label, help, choices)
#define GWS_LIVE_SWITCHES(X)                                                                                         \
    /* ---- Effects ------------------------------------------------------------------------------------------ */  \
    X(NoFx,          "GWS_NO_FX",          "Effects", Flag, Live, 0, 1, "All effects off",                          \
      "DDGI, reflections, water, clouds, light shafts, fog and caustics all off", "")                              \
    X(NoDdgi,        "GWS_NO_DDGI",        "Effects", Flag, Live, 0, 1, "No DDGI",                                  \
      "The probe-grid bounce light is not updated or composited", "")                                              \
    X(NoSsr,         "GWS_NO_SSR",         "Effects", Flag, Live, 0, 1, "No screen-space reflections", "", "")       \
    X(NoSunRays,     "GWS_NO_SUN_RAYS",    "Effects", Flag, Live, 0, 1, "The lighting traces every shadow ray itself", "", "")\
    X(NoWater,       "GWS_NO_WATER",       "Effects", Flag, Live, 0, 1, "No water",                                 \
      "The water pass and everything under the water (tint, light shafts, caustics) off", "")                      \
    X(NoClouds,      "GWS_NO_CLOUDS",      "Effects", Flag, Live, 0, 1, "No clouds", "", "")                         \
    X(NoVolumetric,  "GWS_NO_VOLUMETRIC",  "Effects", Flag, Live, 0, 1, "No light shafts", "", "")                   \
    X(NoFroxel,      "GWS_NO_FROXEL",      "Effects", Flag, Live, 0, 1, "No volumetric fog", "", "")                 \
    X(CausticsDebug, "GWS_CAUSTICS_DEBUG", "Effects", Int,  Live, 0, 2, "Caustics view",                            \
      "What the caustics pass lights, alone", "off|on the screen|the sun's, through the casters")                  \
    /* ---- Water -------------------------------------------------------------------------------------------- */  \
    X(WaterDebug,    "GWS_WATER_DEBUG",    "Water", Int, Live, 0, 13, "Water view",                                 \
      "One channel of the water, in false colour",                                                                 \
      "off|current|distance to shore|depth|which body|normal's tilt (x4)|depth along the view|through the water "  \
      "only|reflection only|swell only|ripples only|the editor's depth view|open water's grid level|under-water "  \
      "test")                                                                                                       \
    X(WaterFftOff,   "GWS_WATER_FFT",      "Water", FlagZero, Live, 0, 1, "No ocean waves (FFT)",                   \
      "The sea and big lakes without the FFT waves", "")                                                            \
    X(NoRipples,     "GWS_TEST_NO_RIPPLES","Water", Flag, Live, 0, 1, "No ripple rings",                            \
      "Play: no rings where things touch the water", "")                                                            \
    /* ---- Foliage ------------------------------------------------------------------------------------------ */  \
    X(NoNearFade,    "GWS_TEST_NO_NEAR_FADE","Foliage", Flag, Live, 0, 1, "No near fade",                           \
      "Plants right at the camera are not faded out", "")                                                           \
    X(FoliageVoxelPx,"GWS_FOLIAGE_VOXEL_PX","Foliage", Float, Live, 1, 64, "Voxel switch (px)",                     \
      "A grown tree smaller than this on screen is drawn as voxel bricks", "")                                      \
    X(FoliageVoxelStart,"GWS_FOLIAGE_VOXEL_START","Foliage", Float, Live, 0.5, 8, "Voxel start (x size)",           \
      "How far out the voxel bricks may start, in tree sizes", "")                                                  \
    X(FoliageNearPx, "GWS_FOLIAGE_NEAR_PX","Foliage", Float, Live, 16, 1024, "Near detail (px)",                    \
      "A plant bigger than this on screen gets its full-detail mesh", "")                                           \
    /* ---- Rendering ---------------------------------------------------------------------------------------- */  \
    X(NoIndirect,    "GWS_NO_INDIRECT",    "Rendering", Flag, Live, 0, 1, "No indirect draws",                      \
      "Every draw recorded directly (A/B of the indirect path)", "")                                                \
    X(NoInstancing,  "GWS_NO_INSTANCING",  "Rendering", Flag, Live, 0, 1, "No instancing",                          \
      "Every object its own draw in the G-buffer", "")                                                              \
    X(NoLodFade,     "GWS_NO_LOD_FADE",    "Rendering", Flag, Live, 0, 1, "No fade of detail",                      \
      "A model jumps from one level of detail to the next", "")                                                     \
    X(DrawFull,      "GWS_DRAW_FULL",      "Rendering", Flag, Live, 0, 1, "Rebuild every draw",                     \
      "The draw list rebuilt from the scene every frame, not only what changed", "")                                \
    X(DrawVerify,    "GWS_DRAW_VERIFY",    "Rendering", Flag, Live, 0, 1, "Verify the draw list",                   \
      "Compare the kept draw list with a full rebuild every frame (slow; logs any difference)", "")                 \
    X(RtFull,        "GWS_RT_FULL",        "Rendering", Flag, Live, 0, 1, "Rebuild ray tracing every frame",        \
      "The TLAS and instance data rebuilt even when nothing moved", "")                                             \
    X(NoHiddenTest,  "GWS_NO_HIDDEN_TEST", "Rendering", Flag, Live, 0, 1, "Draw what is hidden too",                 \
      "Nothing is left out for being behind something else: no solid object, plant or water (to compare)", "")      \
    X(LoadAtOnce,    "GWS_LOAD_AT_ONCE",   "Rendering", Flag, Live, 0, 1, "Wait for everything",                      \
      "A frame waits for the plants, the grown trees, the characters and the ground it needs, as it used to; "      \
      "without it they are made beside the picture, near ones first (to compare)", "")                              \
    X(TerrainFull,   "GWS_TERRAIN_FULL",   "Rendering", Flag, Live, 0, 1, "Ground in full detail",                  \
      "Every piece of a terrain as fine as it gets, however far away and however many (to compare)", "")            \
    X(MotionView,    "GWS_MOTION_VIEW",    "Rendering", Flag, Live, 0, 1, "Motion view",                            \
      "How far each point has come on the screen since the last frame, as colours. Grey: it stands still", "")      \
    X(FramePacing,   "GWS_FRAME_PACING",   "Rendering", Int, Live, 0, 3, "Frame pacing (vsync)",                    \
      "With vsync on, a frame starts once the one before last is on screen, so every frame is one refresh long, "   \
      "or once the one before that is, when the work does not fit (VK_KHR_present_wait; without it the frame time " \
      "is smoothed). Low latency waits for the last frame. Two at a time: always the one before last (to compare)", \
      "steady|off|low latency|two at a time")                                                                       \
    X(InputFirst,    "GWS_INPUT_FIRST",    "Rendering", Flag, Live, 0, 1, "Input before the waits",                  \
      "Keys and mouse are read before the loop waits for the screen and the card, as they used to be; "             \
      "the picture shows an input that is older by the wait (to compare)", "")                                       \
    /* ---- Animation ---------------------------------------------------------------------------------------- */  \
    X(NoAnimLod,     "GWS_NO_ANIM_LOD",    "Animation", Flag, Live, 0, 1, "No animation LOD",                       \
      "Far characters animated every frame like near ones", "")                                                     \
    X(NoFootIk,      "GWS_NO_FOOT_IK",     "Animation", Flag, Live, 0, 1, "No foot IK", "", "")                      \
    X(NoFootLock,    "GWS_NO_FOOT_LOCK",   "Animation", Flag, Live, 0, 1, "No foot locking", "", "")                 \
    X(NoSprings,     "GWS_NO_SPRINGS",     "Animation", Flag, Live, 0, 1, "No spring bones", "", "")                 \
    X(NoLean,        "GWS_NO_LEAN",        "Animation", Flag, Live, 0, 1, "No lean into turns", "", "")              \
    X(NoLocoWarp,    "GWS_NO_LOCO_WARP",   "Animation", Flag, Live, 0, 1, "No stride warping",                      \
      "Walk and run clips play at their own speed, feet may slide", "")                                             \
    X(NoRagdoll,     "GWS_NO_RAGDOLL",     "Animation", Flag, Live, 0, 1, "No ragdolls", "", "")                     \
    X(NoKnockdown,   "GWS_NO_KNOCKDOWN",   "Animation", Flag, Live, 0, 1, "No knockdowns", "", "")                   \
    X(NoSupportHand, "GWS_NO_SUPPORT_HAND","Animation", Flag, Live, 0, 1, "No support hand IK",                     \
      "The off hand does not hold the weapon", "")                                                                  \
    X(NoLunge,       "GWS_NO_LUNGE",       "Animation", Flag, Live, 0, 1, "No melee lunge", "", "")                  \
    X(AnimLegacy,    "GWS_ANIM_LEGACY",    "Animation", Flag, Live, 0, 1, "Old animation path",                     \
      "Characters animated without their animation graph", "")                                                      \
    X(AnimSerial,    "GWS_ANIM_SERIAL",    "Animation", Flag, Live, 0, 1, "Pose on one thread",                     \
      "Characters posed on the main thread, not the workers (to compare)", "")                                      \
    /* ---- Play view ---------------------------------------------------------------------------------------- */  \
    X(NoViewmodel,   "GWS_TEST_NO_VIEWMODEL","Play view", Flag, Live, 0, 1, "No first-person weapon", "", "")        \
    X(NoArms,        "GWS_TEST_NO_ARMS",   "Play view", Flag, Live, 0, 1, "No first-person arms",                   \
      "The weapon alone", "")                                                                                       \
    X(VmLag,         "GWS_TEST_VM_LAG",    "Play view", Flag, Live, 0, 1, "Weapon a frame late",                    \
      "The first-person weapon follows last frame's camera (the old lag)", "")                                      \
    X(KeepNearClip,  "GWS_TEST_NEAR_CLIP", "Play view", Flag, Live, 0, 1, "Old near clip",                          \
      "The camera's near plane as it was before close weapons were fixed", "")                                      \
    /* ---- ECS ---------------------------------------------------------------------------------------------- */  \
    X(EcsFullReconcile,"GWS_ECS_FULL_RECONCILE","ECS", Flag, Live, 0, 1, "Reconcile every entity",                  \
      "The scene-to-ECS sync redoes the whole list every frame", "")                                                \
    X(EcsFullMirror, "GWS_ECS_FULL_MIRROR","ECS", Flag, Live, 0, 1, "Mirror every entity",                          \
      "Every entity's components copied every frame", "")                                                           \
    X(EcsFullTransforms,"GWS_ECS_FULL_TRANSFORMS","ECS", Flag, Live, 0, 1, "Every transform every frame",           \
      "Every world matrix recomputed every frame", "")                                                              \
    X(EcsVerifyAll,  "GWS_ECS_VERIFY_ALL", "ECS", Flag, Live, 0, 1, "Verify every transform",                       \
      "Check every ECS world matrix against the scene's each frame (not a slice)", "")                              \
    /* ---- Physics ------------------------------------------------------------------------------------------ */  \
    X(PlayAllAtOnce, "GWS_PLAY_ALL_AT_ONCE","Physics", Flag, Live, 0, 1, "Play waits for every collider",           \
      "Play on a large map begins once everything is solid, not only what is near (to compare)", "")                \
    /* ---- Tracking ----------------------------------------------------------------------------------------- */  \
    X(NoSpikeCatcher,"GWS_NO_SPIKE_CATCHER","Tracking", Flag, Live, 0, 1, "No spike catcher",                      \
      "The editor records the last frames and saves them, with why the frame was slow, when a spike, a stall, a "  \
      "run of hitches or a memory jump happens (diagnostics/spikes). On: none of that (no recording cost)", "")    \
    /* ---- Logging ------------------------------------------------------------------------------------------ */  \
    X(LogAnim,       "GWS_TEST_LOG_ANIM",  "Logging", Flag, Live, 0, 1, "Animation", "The player's animation state", "") \
    X(LogAnimEvents, "GWS_TEST_LOG_ANIM_EVENTS","Logging", Flag, Live, 0, 1, "Animation events", "", "")             \
    X(LogFeet,       "GWS_TEST_LOG_FEET",  "Logging", Flag, Live, 0, 1, "Feet", "Foot IK and locking", "")           \
    X(LogMelee,      "GWS_TEST_LOG_MELEE", "Logging", Flag, Live, 0, 1, "Melee bodies", "", "")                      \
    X(LogPull,       "GWS_TEST_LOG_PULL",  "Logging", Flag, Live, 0, 1, "Weapon pull-in", "", "")                    \
    X(LogArms,       "GWS_TEST_LOG_ARMS",  "Logging", Flag, Live, 0, 1, "First-person arms", "", "")                 \
    X(LogEnvironment,"GWS_TEST_LOG_ENVIRONMENT","Logging", Flag, Live, 0, 1, "Environment", "Sun, sky and fog", "")   \
    X(WaterLog,      "GWS_WATER_LOG",      "Logging", Flag, Live, 0, 1, "Water", "Water builds and fields", "")      \
    X(LogWaterPlay,  "GWS_TEST_WATER_LOG", "Logging", Flag, Live, 0, 1, "Water in Play", "Swimming and floating", "") \
    X(CullLog,       "GWS_CULL_LOG",       "Logging", Flag, Live, 0, 1, "Culling", "", "")                           \
    X(HealthAllGpu,  "GWS_HEALTH_ALL_GPU", "Logging", Flag, Live, 0, 1, "Every GPU pass in health lines",           \
      "The periodic health line lists every timed pass, not the top 3", "")                                         \
    X(GpuFrameZone,  "GWS_GPU_FRAME_ZONE", "Logging", Flag, Live, 0, 1, "GPU frame zone",                           \
      "One GPU zone around the whole frame in the tracking tool", "")                                               \
    X(GpuStats,      "GWS_GPU_STATS",      "Logging", Flag, Live, 0, 1, "GPU pass statistics",                      \
      "Vertices, primitives, pixel and compute shader runs of every GPU pass, in the trace and the tracking tool", "") \
    /* ---- Set at start (read once; restart to change) ------------------------------------------------------ */  \
    X(Validation,    "GWS_VALIDATION",     "Set at start", Flag, Start, 0, 1, "Validation layers", "", "")           \
    X(Vsync,         "GWS_VSYNC",          "Set at start", Int,  Start, 0, 1, "Vsync", "", "off|on")                 \
    X(ForceNoRt,     "GWS_FORCE_NO_RT",    "Set at start", Flag, Start, 0, 1, "No ray tracing", "", "")              \
    X(ForceNoBindless,"GWS_FORCE_NO_BINDLESS","Set at start", Flag, Start, 0, 1, "No bindless textures", "", "")     \
    X(NoSubgroupVote,"GWS_NO_SUBGROUP_VOTE","Set at start", Flag, Start, 0, 1, "No subgroup vote", "", "")           \
    X(NoHzb,         "GWS_NO_HZB",         "Set at start", Flag, Start, 0, 1, "No HZB occlusion culling", "", "")    \
    X(SsrHalf,       "GWS_SSR_HALF",       "Set at start", Flag, Start, 0, 1, "Reflections at half size", "", "")    \
    X(NoViewportResize,"GWS_NO_VIEWPORT_RESIZE","Set at start", Flag, Start, 0, 1, "Window-sized targets",           \
      "The scene drawn at the window's size, not the viewport's", "")                                               \
    X(RenderScale,   "GWS_TEST_RENDER_SCALE","Set at start", Float, Start, 0.25, 1, "Render scale", "", "")          \
    X(NoPrimitiveLod,"GWS_NO_PRIMITIVE_LOD","Set at start", Flag, Start, 0, 1, "No primitive LODs", "", "")          \
    X(SkinHost,      "GWS_TEST_SKIN_HOST", "Set at start", Flag, Start, 0, 1, "Skinning input in host memory",      \
      "The old, slow way (A/B)", "")                                                                                \
    X(ShaderHotOff,  "GWS_SHADER_HOT",     "Set at start", FlagZero, Start, 0, 1, "No shader hot reload", "", "")  \
    X(SelfChecks,    "GWS_SELF_CHECKS",    "Set at start", Flag, Start, 0, 1, "Startup self-checks",                \
      "Play-mode physics, parallel_for and the ECS snapshot checked at start, with a 100,000-entity draw "        \
      "benchmark (every start before 0.9.36)", "")                                                                  \
    /* ---- Graphics memory ---------------------------------------------------------------------------------- */  \
    X(RtAll,         "GWS_RT_ALL",         "Graphics memory", Flag, Live, 0, 1, "Ray tracing keeps everything",     \
      "Every object in the ray-traced scene, at its first size, and never let go (to compare)", "")                \
    X(KeepTargets,   "GWS_KEEP_TARGETS",   "Graphics memory", Flag, Live, 0, 1, "Keep every effect's pictures",     \
      "Caustics, water, glass and fog hold their full-size pictures also without any of it (to compare)", "")          \
    /* ---- Loading ------------------------------------------------------------------------------------------ */  \
    X(NoKeptModels,  "GWS_NO_KEPT_MODELS", "Loading", Flag, Live, 0, 1, "Make every model anew",               \
      "Models are made from their files as if for the first time, and not kept for the next start", "")             \
    X(ModelsAtOnce,  "GWS_MODELS_AT_ONCE", "Loading", Flag, Live, 0, 1, "All models at once",                       \
      "Every model of the scene is read in no order and stays on the graphics card, whatever there is room for", "")

enum Id : uint16_t {
#define GWS_LIVE_ID(id, ...) id,
    GWS_LIVE_SWITCHES(GWS_LIVE_ID)
#undef GWS_LIVE_ID
    kCount
};

struct Info {
    Id          id;
    const char* env;
    const char* group;
    Kind        kind;
    When        when;
    float       min, max;
    const char* label;
    const char* help;
    const char* choices;   // "a|b|c" for an Int, one name per value from min; else ""
};

struct Slot {
    std::atomic<bool>  set{false};   // a flag: on; a number: overridden
    std::atomic<float> value{0.0f};
};
extern Slot g_slots[kCount];

inline bool  on(Id id) { return g_slots[id].set.load(std::memory_order_relaxed); }
inline bool  is_set(Id id) { return on(id); }
inline float value(Id id) { return g_slots[id].value.load(std::memory_order_relaxed); }
inline int   int_or(Id id, int fallback) { return on(id) ? static_cast<int>(value(id) + (value(id) < 0 ? -0.5f : 0.5f)) : fallback; }
inline float float_or(Id id, float fallback) { return on(id) ? value(id) : fallback; }

const Info& info(Id id);
/// The switch a variable names ("GWS_NO_SSR"); false when none does.
bool find(const char* env, Id& out);
/// Turn a flag on or off, or override a number (set false: back to the code's default).
void set(Id id, bool set, float value = 1.0f);
/// Every live switch back to what its variable said at start.
void reset_to_start();
/// Whether a switch differs from what its variable said at start.
bool changed(Id id);
/// Bumped by every set(): readers that apply a switch once (not every frame) compare it.
uint32_t generation();
/// The switches now set, as scenario lines ("env = GWS_NO_SSR=1"), one a line.
std::string scenario_lines(bool include_start = true);

}  // namespace gws::live
