#include "render_settings.h"

#include "gws/platform/user_dirs.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace schizo::editor {
namespace {

fs::path& settings_file_override() { static fs::path p; return p; }

fs::path settings_path() {
    // An exported game keeps its own (set_render_settings_file).
    if (!settings_file_override().empty()) return settings_file_override();
    // Per-machine, beside the Hub's own config. This describes the hardware in
    // front of the user, not the project they happen to have open.
    const fs::path dir = gws::platform::user_dir(gws::platform::UserDir::Config);
    return (dir.empty() ? fs::path(".") : dir) / "render_settings.txt";
}

std::string trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool as_bool(const std::string& v) { return trim(v) == "1" || trim(v) == "true"; }

float as_float(const std::string& v, float fallback) {
    try { return std::stof(v); } catch (...) { return fallback; }
}

// What does not fit into a whole number stays large, or small.
int as_int(const std::string& v, float fallback) {
    const float f = as_float(v, fallback);
    return static_cast<int>(std::clamp(f == f ? f : fallback, -1e9f, 1e9f));
}

}  // namespace

const char* quality_preset_name(QualityPreset p) {
    switch (p) {
        case QualityPreset::Low:    return "Low";
        case QualityPreset::Medium: return "Medium";
        case QualityPreset::High:   return "High";
        default:                    return "Custom";
    }
}

QualityPreset quality_preset_from_name(const std::string& s) {
    const std::string t = trim(s);
    if (t == "Low")    return QualityPreset::Low;
    if (t == "Medium") return QualityPreset::Medium;
    if (t == "Custom") return QualityPreset::Custom;
    return QualityPreset::High;   // unreadable must not silently downgrade
}

void RenderSettings::apply_preset(QualityPreset p) {
    // Custom means "these flags ARE the user's choice"; overwriting them would
    // destroy the thing the value stands for.
    if (p == QualityPreset::Custom) { preset = p; return; }

    preset = p;
    switch (p) {
        case QualityPreset::Low:
            // Everything scene-independent and expensive goes OFF, and the
            // render scale halves. A pass that does not run costs nothing;
            // a pass at lower quality still pays its full-screen traffic.
            ssao = ssr = clouds = volumetric = froxel = ddgi = false;
            caustics     = 0;
            ray_tracing  = false;   // the 10-12 ms per-pixel shadow rays
            shadow_rays  = 1;
            render_scale = 0.5f;
            shadow_distance = 60.0f;
            detail_distance = 0.75f;
            break;
        case QualityPreset::Medium:
            ssao       = true;
            ssr        = false;   // a screen-space raymarch with dependent reads
            clouds     = false;   // typically the most expensive pass in the frame
            volumetric = false;
            froxel     = true;    // where the scene has fog: its look, not an extra
            ddgi       = false;
            caustics   = 1;
            ray_tracing = false;   // still the dominant cost; Medium cannot afford it
            shadow_rays = 4;
            render_scale = 0.75f;
            shadow_distance = 120.0f;
            detail_distance = 1.0f;
            break;
        case QualityPreset::High:
        default:
            ssao = ssr = clouds = volumetric = true;
            froxel = true;        // where the scene has fog (0.9.4: the scene's, not a global one)
            ddgi   = false;       // needs hardware ray tracing
            caustics = 2;
            ray_tracing = true;
            shadow_rays = 8;
            render_scale = 1.0f;
            shadow_distance = 250.0f;
            detail_distance = 1.5f;
            break;
    }
}

QualityPreset RenderSettings::detect_preset() const {
    for (QualityPreset p : {QualityPreset::Low, QualityPreset::Medium, QualityPreset::High}) {
        RenderSettings probe;
        probe.apply_preset(p);
        if (probe.ssao == ssao && probe.ssr == ssr && probe.clouds == clouds &&
            probe.volumetric == volumetric && probe.froxel == froxel &&
            probe.ddgi == ddgi && probe.caustics == caustics && probe.ray_tracing == ray_tracing &&
            probe.shadow_rays == shadow_rays && probe.vsync == vsync &&
            std::abs(probe.shadow_distance - shadow_distance) < 0.5f &&
            std::abs(probe.detail_distance - detail_distance) < 1e-3f &&
            std::abs(probe.render_scale - render_scale) < 1e-4f) {
            return p;
        }
    }
    return QualityPreset::Custom;
}

void RenderSettings::sanitize() {
    if (!(render_scale >= kMinScale)) render_scale = kMinScale;   // also catches NaN
    if (render_scale > kMaxScale)     render_scale = kMaxScale;
    if (!(upscale_sharpness >= 0.0f)) upscale_sharpness = 0.0f;
    if (upscale_sharpness > 1.0f)     upscale_sharpness = 1.0f;
    if (hold_fps != 0) hold_fps = std::clamp(hold_fps, 15, 500);
    if (!(hold_smallest >= kMinScale)) hold_smallest = kMinScale;
    if (hold_smallest > 1.0f)          hold_smallest = 1.0f;
    if (shadow_rays < 1) shadow_rays = 1;
    if (shadow_rays > 8) shadow_rays = 8;
    if (ao_technique < 0 || ao_technique > 5) ao_technique = 3;
    if (caustics < 0) caustics = 0;
    if (caustics > 3) caustics = 3;
    if (!(shadow_distance >= 20.0f)) shadow_distance = 20.0f;      // also catches NaN
    if (shadow_distance > 2000.0f) shadow_distance = 2000.0f;
    if (!(detail_distance >= 0.5f)) detail_distance = 0.5f;
    if (detail_distance > 4.0f) detail_distance = 4.0f;
    if (!(editor_view_distance >= kMinViewDistance)) editor_view_distance = kMinViewDistance;   // also catches NaN
    if (editor_view_distance > kMaxViewDistance) editor_view_distance = kMaxViewDistance;
    if (model_memory_mb < 0) model_memory_mb = 0;
    if (model_memory_mb > 0 && model_memory_mb < kMinModelMemory) model_memory_mb = kMinModelMemory;
    if (model_memory_mb > kMaxModelMemory) model_memory_mb = kMaxModelMemory;
    if (autosave_minutes < 0) autosave_minutes = 0;
    if (autosave_minutes > kMaxAutosaveMinutes) autosave_minutes = kMaxAutosaveMinutes;
}

std::string render_settings_to_text(const RenderSettings& s) {
    std::ostringstream o;
    o << "# GameWorldshaper render settings (per machine)\n";
    o << "PRESET="       << quality_preset_name(s.preset) << "\n";
    o << "RENDER_SCALE=" << s.render_scale << "\n";
    o << "UPSCALING=" << (s.upscaling ? 1 : 0) << "\n";
    o << "UPSCALE_SHARPNESS=" << s.upscale_sharpness << "\n";
    o << "HOLD_FPS=" << s.hold_fps << "\n";
    o << "HOLD_SMALLEST=" << s.hold_smallest << "\n";
    o << "SSAO="         << (s.ssao ? 1 : 0) << "\n";
    o << "SSR="          << (s.ssr ? 1 : 0) << "\n";
    o << "CLOUDS="       << (s.clouds ? 1 : 0) << "\n";
    o << "VOLUMETRIC="   << (s.volumetric ? 1 : 0) << "\n";
    o << "FROXEL="       << (s.froxel ? 1 : 0) << "\n";
    o << "DDGI="         << (s.ddgi ? 1 : 0) << "\n";
    o << "CAUSTICS="     << s.caustics << "\n";
    o << "RAY_TRACING="  << (s.ray_tracing ? 1 : 0) << "\n";
    o << "SHADOW_RAYS="  << s.shadow_rays << "\n";
    o << "VSYNC="        << (s.vsync ? 1 : 0) << "\n";
    o << "AO_TECHNIQUE=" << s.ao_technique << "\n";
    o << "SHADOW_DISTANCE=" << s.shadow_distance << "\n";
    o << "DETAIL_DISTANCE=" << s.detail_distance << "\n";
    o << "EDITOR_VIEW_DISTANCE=" << s.editor_view_distance << "\n";
    o << "AUTOSAVE_MINUTES=" << s.autosave_minutes << "\n";
    o << "EDITOR_RESTS=" << (s.editor_rests ? 1 : 0) << "\n";
    o << "RECORD_PLAY=" << (s.record_play ? 1 : 0) << "\n";
    o << "ASSISTANT=" << s.assistant << "\n";
    o << "SHOW="         << s.show << "\n";
    o << "FOLIAGE_PATH=" << (s.foliage_gpu ? "gpu" : "classic") << "\n";
    o << "CLUSTER_BACKFACES=" << (s.cluster_backfaces ? 1 : 0) << "\n";
    o << "MODEL_MEMORY_MB=" << s.model_memory_mb << "\n";
    if (!s.shared_cache.empty()) o << "SHARED_CACHE=" << s.shared_cache << "\n";
    if (!s.shared_cache_give) o << "SHARED_CACHE_GIVE=0\n";
    // 2 (0.9.4): FROXEL means "volumetric fog allowed" -- see load_render_settings.
    o << "SETTINGS_VERSION=2\n";
    return o.str();
}

void render_settings_from_text(const std::string& text, RenderSettings& out) {
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        const size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = trim(t.substr(0, eq));
        const std::string v = t.substr(eq + 1);

        if      (k == "PRESET")       out.preset       = quality_preset_from_name(v);
        else if (k == "RENDER_SCALE") out.render_scale = as_float(trim(v), out.render_scale);
        else if (k == "UPSCALING") out.upscaling = as_bool(v);
        else if (k == "UPSCALE_SHARPNESS") out.upscale_sharpness = as_float(trim(v), out.upscale_sharpness);
        else if (k == "HOLD_FPS") out.hold_fps = static_cast<int>(as_float(trim(v), static_cast<float>(out.hold_fps)));
        else if (k == "HOLD_SMALLEST") out.hold_smallest = as_float(trim(v), out.hold_smallest);
        else if (k == "SSAO")         out.ssao         = as_bool(v);
        else if (k == "SSR")          out.ssr          = as_bool(v);
        else if (k == "CLOUDS")       out.clouds       = as_bool(v);
        else if (k == "VOLUMETRIC")   out.volumetric   = as_bool(v);
        else if (k == "FROXEL")       out.froxel       = as_bool(v);
        else if (k == "DDGI")         out.ddgi         = as_bool(v);
        else if (k == "CAUSTICS")     out.caustics     = as_int(trim(v), 2.0f);
        else if (k == "RAY_TRACING")  out.ray_tracing  = as_bool(v);
        else if (k == "SHADOW_RAYS")  out.shadow_rays  = as_int(trim(v), 8.0f);
        else if (k == "VSYNC")        out.vsync        = as_bool(v);
        else if (k == "AO_TECHNIQUE") out.ao_technique = as_int(trim(v), 3.0f);
        else if (k == "SHADOW_DISTANCE") out.shadow_distance = as_float(trim(v), out.shadow_distance);
        else if (k == "DETAIL_DISTANCE") out.detail_distance = as_float(trim(v), out.detail_distance);
        else if (k == "EDITOR_VIEW_DISTANCE") out.editor_view_distance = as_float(trim(v), out.editor_view_distance);
        else if (k == "AUTOSAVE_MINUTES") out.autosave_minutes = as_int(trim(v), static_cast<float>(out.autosave_minutes));
        else if (k == "EDITOR_RESTS") out.editor_rests = as_bool(v);
        else if (k == "RECORD_PLAY") out.record_play = as_bool(v);
        else if (k == "ASSISTANT") out.assistant = std::clamp(std::atoi(v.c_str()), 0, 2);
        else if (k == "SHOW")         out.show = trim(v);
        else if (k == "FOLIAGE_PATH") out.foliage_gpu = trim(v) == "gpu";
        else if (k == "CLUSTER_BACKFACES") out.cluster_backfaces = as_bool(v);
        else if (k == "MODEL_MEMORY_MB") out.model_memory_mb = as_int(trim(v), 0.0f);
        else if (k == "SHARED_CACHE") out.shared_cache = trim(v);
        else if (k == "SHARED_CACHE_GIVE") out.shared_cache_give = as_bool(v);
    }
    out.sanitize();
}

bool load_render_settings(RenderSettings& out) {
    std::ifstream in(settings_path());
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    render_settings_from_text(text, out);
    // A file from before 0.9.4 says FROXEL=0 because the global fog was opt-in at every
    // preset; the setting now only allows a scene's own fog. Such a file gets what its
    // preset gives now (Low: off), not the old default it never chose.
    if (text.find("SETTINGS_VERSION=") == std::string::npos && out.preset != QualityPreset::Low) out.froxel = true;
    // A file from before 0.9.5 has no distances: it gets its preset's (a Custom one,
    // High's -- the struct's defaults), so a Medium file stays Medium.
    if (out.preset != QualityPreset::Custom &&
        (text.find("SHADOW_DISTANCE=") == std::string::npos || text.find("DETAIL_DISTANCE=") == std::string::npos)) {
        RenderSettings probe;
        probe.apply_preset(out.preset);
        if (text.find("SHADOW_DISTANCE=") == std::string::npos) out.shadow_distance = probe.shadow_distance;
        if (text.find("DETAIL_DISTANCE=") == std::string::npos) out.detail_distance = probe.detail_distance;
    }
    return true;
}

namespace { bool g_saves_blocked = false; }

void block_render_settings_saves() { g_saves_blocked = true; }

void set_render_settings_file(const std::filesystem::path& file) {
    settings_file_override() = file;
    std::error_code ec;
    if (file.has_parent_path()) fs::create_directories(file.parent_path(), ec);
}

bool save_render_settings(const RenderSettings& s) {
    if (g_saves_blocked) return true;   // GWS_RENDER_SETTINGS_OVERRIDE: never persist it
    const fs::path p = settings_path();
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::trunc);
    if (!out) return false;
    out << render_settings_to_text(s);
    return static_cast<bool>(out);
}

QualityPreset preset_for_device(bool is_integrated, uint64_t vram_bytes) {
    // Integrated parts share system DRAM with the CPU, so the bandwidth every
    // full-screen pass consumes is the scarce resource regardless of how much
    // memory is reported. Start them at Low; a person can raise it and see.
    if (is_integrated) return QualityPreset::Low;

    // Everything else lands on Medium, never on High -- because High's one
    // real difference from Medium is `ray_tracing = true, shadow_rays = 8`,
    // and that is the single most expensive thing measured in this engine
    // (see RenderSettings::ray_tracing). VRAM capacity says nothing about
    // ray-tracing throughput; the two are only loosely correlated, and this
    // engine has no query that measures the thing that actually matters here.
    //
    // Measured live on an RTX 3060 (12 GiB VRAM -- comfortably clears any
    // VRAM bar this function could reasonably set) on a real 30-draw project:
    // ray-traced soft shadows alone cost 8.7-9ms of a ~15ms frame, 55-65% of
    // it, for a scene with nothing unusual in it. That is not a "high-end
    // card, spend it" cost; it is most of the frame budget, on hardware a
    // VRAM-only heuristic would confidently call capable.
    //
    // High stays fully reachable from the Post-Processing panel. The
    // difference is who is making the bet: a person who selects it has
    // weighed the trade for their own machine, which is a choice
    // auto-detection has no way to make on their behalf.
    (void)vram_bytes;
    return QualityPreset::Medium;
}

}  // namespace schizo::editor
