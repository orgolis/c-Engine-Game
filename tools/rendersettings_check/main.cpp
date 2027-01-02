// ====================
// rendersettings_check — quality presets and render scale (F3/F4/F6/F7)
// ====================
//
// The point of this data model is that a person on weak hardware can reach the
// controls that were previously environment variables. So the assertions are
// about the ways such a control quietly fails to help:
//
//   * a "Low" that lowers sample counts instead of DISABLING passes -- on
//     integrated hardware a pass still pays its full-screen read and write, so
//     that Low is barely cheaper than High;
//   * a preset that overwrites the hand-edits it is supposed to represent;
//   * a malformed settings file that silently downgrades someone's visuals, or
//     produces a render scale of 0 and a device loss.

#include "render_settings.h"
#include "editor_rest.h"
#include "held_share.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

using namespace schizo::editor;

static int g_failures = 0;
static void check(const char* name, bool ok) {
    std::printf("  [%s] %s\n", ok ? "OK  " : "FAIL", name);
    if (!ok) ++g_failures;
}
static bool approx(float a, float b) { return std::fabs(a - b) < 1e-4f; }

int main() {
    std::printf("rendersettings_check — presets and render scale\n");

    std::printf("\n[group] Low actually turns things OFF\n");
    {
        RenderSettings s;
        s.apply_preset(QualityPreset::Low);
        // The whole argument for a preset over a quality dial: a pass that does
        // not run costs nothing, a pass at reduced quality still pays its
        // full-screen traffic, and bandwidth is what weak hardware lacks.
        check("SSAO off",       !s.ssao);
        check("SSR off",        !s.ssr);
        check("clouds off",     !s.clouds);
        check("volumetric off", !s.volumetric);
        check("froxel off",     !s.froxel);
        check("DDGI off",       !s.ddgi);
        check("caustics off",   s.caustics == 0);
        // The measured headline: on an RTX 3060 with 18 draws the lighting pass
        // costs 10-12 ms because its ray-query variant casts per-pixel shadow
        // rays. A Low that leaves that on is not a Low.
        check("ray tracing off",  !s.ray_tracing);
        check("shadow rays down to 1", s.shadow_rays == 1);
        check("and the render scale drops", approx(s.render_scale, 0.5f));
        check("preset is recorded", s.preset == QualityPreset::Low);
    }

    std::printf("\n[group] the presets are actually different from each other\n");
    {
        RenderSettings lo, mid, hi;
        lo.apply_preset(QualityPreset::Low);
        mid.apply_preset(QualityPreset::Medium);
        hi.apply_preset(QualityPreset::High);

        // A preset ladder where the rungs are the same is a UI that lies.
        check("Medium keeps SSAO but drops the raymarchers",
              mid.ssao && !mid.ssr && !mid.clouds && !mid.volumetric);
        check("High enables the expensive four",
              hi.ssao && hi.ssr && hi.clouds && hi.volumetric);
        check("Medium also drops ray tracing", !mid.ray_tracing);
        check("only High takes ray tracing",   hi.ray_tracing && !lo.ray_tracing);
        check("shadow rays rise with quality",
              lo.shadow_rays < mid.shadow_rays && mid.shadow_rays < hi.shadow_rays);
        check("scale increases with quality",
              lo.render_scale < mid.render_scale && mid.render_scale < hi.render_scale);
        check("volumetric fog allowed at Medium and High (0.9.4: it runs only where the scene has fog)",
              mid.froxel && hi.froxel && !lo.froxel);
        check("DDGI stays off at High (needs hardware RT)", !hi.ddgi);
        check("caustics rise with quality (off, low, medium)",
              lo.caustics == 0 && mid.caustics == 1 && hi.caustics == 2);
        check("shadow and detail distances rise with quality (0.9.5)",
              lo.shadow_distance < mid.shadow_distance && mid.shadow_distance < hi.shadow_distance &&
              lo.detail_distance < mid.detail_distance && mid.detail_distance < hi.detail_distance);
    }

    std::printf("\n[group] Custom does not destroy what it stands for\n");
    {
        RenderSettings s;
        s.apply_preset(QualityPreset::High);
        s.clouds = false;                    // a hand edit
        check("hand edit reads as Custom", s.detect_preset() == QualityPreset::Custom);

        s.preset = QualityPreset::Custom;
        s.apply_preset(QualityPreset::Custom);
        check("applying Custom changes no flag", !s.clouds && s.ssao && s.ssr);
        check("and stays Custom", s.preset == QualityPreset::Custom);

        // A hand edit that lands exactly on a preset should stop saying Custom.
        s.clouds = true;
        check("editing back onto High is detected", s.detect_preset() == QualityPreset::High);
        s.editor_view_distance = 3000.0f;
        s.autosave_minutes     = 10;
        check("how far the editor shows and how often it copies belong to no preset", s.detect_preset() == QualityPreset::High);
        s.apply_preset(QualityPreset::Low);
        check("and choosing a preset leaves them alone", approx(s.editor_view_distance, 3000.0f) && s.autosave_minutes == 10);
    }

    std::printf("\n[group] round trip\n");
    {
        RenderSettings a;
        a.apply_preset(QualityPreset::Medium);
        a.ssr    = true;              // non-default for Medium
        a.preset = QualityPreset::Custom;
        a.render_scale = 0.625f;
        a.caustics = 3;               // high: no preset's
        a.shadow_distance = 333.0f;   // 0.9.5: no preset's
        a.detail_distance = 2.25f;
        a.editor_view_distance = 6400.0f;
        a.autosave_minutes = 5;
        a.cluster_backfaces = true;
        a.model_memory_mb = 5120;
        a.shared_cache = "D:/Team/shared cache";
        a.shared_cache_give = false;
        a.upscaling = false;
        a.upscale_sharpness = 0.25f;
        a.hold_fps = 75;
        a.hold_smallest = 0.6f;

        RenderSettings b;
        render_settings_from_text(render_settings_to_text(a), b);
        check("preset survives",       b.preset == QualityPreset::Custom);
        check("render scale survives", approx(b.render_scale, 0.625f));
        check("upscaling and its sharpness survive, and it is on to begin with",
              !b.upscaling && approx(b.upscale_sharpness, 0.25f) && RenderSettings{}.upscaling);
        check("the held frame rate survives, and is off to begin with",
              b.hold_fps == 75 && approx(b.hold_smallest, 0.6f) && RenderSettings{}.hold_fps == 0);
        check("every flag survives",   b.ssao == a.ssao && b.ssr == a.ssr &&
                                       b.clouds == a.clouds && b.volumetric == a.volumetric &&
                                       b.froxel == a.froxel && b.ddgi == a.ddgi &&
                                       b.ray_tracing == a.ray_tracing &&
                                       b.shadow_rays == a.shadow_rays && b.caustics == 3);
        check("the shadow and detail distances survive (0.9.5)",
              approx(b.shadow_distance, 333.0f) && approx(b.detail_distance, 2.25f));
        check("how far the editor shows survives", approx(b.editor_view_distance, 6400.0f));
        check("how often it copies what is not saved survives", b.autosave_minutes == 5);
        check("leaving out what shows its back survives, and is off to begin with",
              b.cluster_backfaces && !RenderSettings{}.cluster_backfaces);
        check("how much the models may take survives, and is automatic to begin with",
              b.model_memory_mb == 5120 && RenderSettings{}.model_memory_mb == 0 &&
              b.shared_cache == a.shared_cache && !b.shared_cache_give && RenderSettings{}.shared_cache.empty());
        check("text is stable", render_settings_to_text(b) == render_settings_to_text(a));
    }

    std::printf("\n[group] the editor rests while nobody works with it (editor_rest.h)\n");
    {
        EditorRest rest;
        double at = 100.0;
        const auto after = [&](double seconds, bool in_front, bool touched, bool at_work) {
            return rest.least({at += seconds, in_front, touched, at_work});
        };
        check("not right after the start",             after(0, true, false, false) == 0.0 && after(5, true, false, false) == 0.0);
        check("ten seconds untouched: 30 a second",    approx(float(after(6, true, false, false)), 1.0f / 30.0f));
        check("a touch wakes it in the same frame",    after(0.1, true, true, false) == 0.0 && after(5, true, false, false) == 0.0);
        check("behind another window: 10 a second",    after(0.1, false, false, false) == 0.0 && approx(float(after(3, false, false, false)), 0.1f));
        check("the mouse over it wakes it there too",  after(0.1, false, true, false) == 0.0 && after(0.1, false, false, false) > 0.0);
        check("in front again: full speed",            after(0.1, true, true, false) == 0.0);
        check("never in Play or during a task",        after(60, false, false, true) == 0.0 && after(1, false, false, false) == 0.0);
        rest.on = false;
        check("switched off, never",                   after(60, false, false, false) == 0.0 && rest.resting() == 0.0);
        RenderSettings off;
        off.editor_rests = false;
        off.show = "colliders,fog";
        RenderSettings back;
        render_settings_from_text(render_settings_to_text(off), back);
        check("and that is kept",                      !back.editor_rests && RenderSettings{}.editor_rests);
        check("what View > Show draws is kept",        back.show == off.show && RenderSettings{}.show.empty());
    }

    std::printf("\n[group] a broken file must not make things worse\n");
    {
        RenderSettings s;
        render_settings_from_text("garbage\n=\nPRESET=Nonsense\n", s);
        // Falling back to Low would silently degrade someone's visuals because
        // a file failed to parse; falling back to High is the safe direction.
        check("an unknown preset name falls back to High", s.preset == QualityPreset::High);

        RenderSettings z;
        render_settings_from_text("RENDER_SCALE=0\n", z);
        check("scale 0 is clamped, not passed through",
              approx(z.render_scale, RenderSettings::kMinScale));

        RenderSettings big;
        render_settings_from_text("RENDER_SCALE=9\n", big);
        check("scale above 1 is clamped", approx(big.render_scale, RenderSettings::kMaxScale));

        RenderSettings rays;
        render_settings_from_text("SHADOW_RAYS=99\n", rays);
        check("an absurd ray count is clamped", rays.shadow_rays == 8);
        render_settings_from_text("SHADOW_RAYS=0\n", rays);
        check("zero rays is clamped to 1", rays.shadow_rays == 1);

        // The AO technique survives a save/load (it used to be forgotten every
        // launch) and an unknown index falls back to GTAO (3).
        RenderSettings ao_a;
        ao_a.ao_technique = 1;   // HBAO
        RenderSettings ao_b;
        render_settings_from_text(render_settings_to_text(ao_a), ao_b);
        check("the AO technique round-trips", ao_b.ao_technique == 1);
        RenderSettings ao_c;
        render_settings_from_text("AO_TECHNIQUE=42\n", ao_c);
        check("an unknown AO technique falls back to GTAO", ao_c.ao_technique == 3);
        RenderSettings ao_d;
        render_settings_from_text("PRESET=High\n", ao_d);
        check("a file from before AO_TECHNIQUE existed keeps GTAO", ao_d.ao_technique == 3);

        RenderSettings far_s;
        check("a file from before it existed shows a whole map of 16 km", far_s.editor_view_distance > 16000.0f * 1.41f);
        render_settings_from_text("EDITOR_VIEW_DISTANCE=0\n", far_s);
        check("a view distance of 0 is clamped", approx(far_s.editor_view_distance, RenderSettings::kMinViewDistance));
        render_settings_from_text("EDITOR_VIEW_DISTANCE=1e12\n", far_s);
        check("and one without end too", approx(far_s.editor_view_distance, RenderSettings::kMaxViewDistance));

        RenderSettings copies;
        check("a file from before autosave existed has it on", copies.autosave_minutes > 0);
        render_settings_from_text("AUTOSAVE_MINUTES=0\n", copies);
        check("0 minutes switches it off", copies.autosave_minutes == 0);
        render_settings_from_text("AUTOSAVE_MINUTES=-5\n", copies);
        check("fewer than none is none", copies.autosave_minutes == 0);
        render_settings_from_text("AUTOSAVE_MINUTES=1e12\n", copies);
        check("and never more than an hour", copies.autosave_minutes == RenderSettings::kMaxAutosaveMinutes);

        RenderSettings nan_s;
        render_settings_from_text("RENDER_SCALE=notanumber\n", nan_s);
        check("an unparseable scale keeps a usable value",
              nan_s.render_scale >= RenderSettings::kMinScale &&
              nan_s.render_scale <= RenderSettings::kMaxScale);

        RenderSettings empty;
        render_settings_from_text("", empty);
        check("an empty file leaves the defaults", empty.preset == QualityPreset::High &&
                                                   approx(empty.render_scale, 1.0f));
    }

    std::printf("\n[group] first launch picks something usable\n");
    {
        constexpr uint64_t kGiB = 1024ull * 1024ull * 1024ull;
        // The whole reason this exists: a person on integrated graphics should
        // not have to find the settings menu to get a usable first run.
        check("integrated starts at Low",     preset_for_device(true,  2 * kGiB) == QualityPreset::Low);
        check("integrated with lots of RAM is still Low",
                                              preset_for_device(true, 16 * kGiB) == QualityPreset::Low);
        check("a small discrete card starts Medium",
                                              preset_for_device(false, 2 * kGiB) == QualityPreset::Medium);
        // A large VRAM figure used to auto-select High, which turns ray tracing
        // ON at 8 shadow rays per pixel per light. Measured live on an RTX 3060
        // (12 GiB, comfortably clears any VRAM bar) on a real 30-draw project:
        // the lighting pass alone cost 8.7-9ms of a ~15ms frame -- 55-65% of it,
        // for a scene with nothing unusual in it. VRAM capacity says nothing
        // about ray-tracing throughput, and this engine has no query that does,
        // so auto-detection must not gamble a new user's first impression on
        // that correlation. High stays reachable -- a person who picks it
        // manually has made an informed trade, which auto-detection cannot.
        check("a large discrete card ALSO starts Medium, not High -- ray tracing is never auto-enabled",
                                              preset_for_device(false, 8 * kGiB) == QualityPreset::Medium);
        check("even an implausibly large VRAM figure does not imply RT throughput",
                                              preset_for_device(false, 64 * kGiB) == QualityPreset::Medium);
    }

    std::printf("\n[group] preset names round-trip\n");
    {
        for (QualityPreset p : {QualityPreset::Low, QualityPreset::Medium,
                                QualityPreset::High, QualityPreset::Custom}) {
            if (quality_preset_from_name(quality_preset_name(p)) != p) {
                check(quality_preset_name(p), false);
            }
        }
        check("all four names round-trip", true);
    }

    std::printf("\n[group] a settings file from before 0.9.4 (FROXEL then meant a global fog)\n");
    {
        const std::filesystem::path f = std::filesystem::temp_directory_path() / "gws_rendersettings_check.txt";
        set_render_settings_file(f);
        auto load_text = [&](const char* text) {
            { std::ofstream o(f, std::ios::trunc); o << text; }
            RenderSettings s;
            load_render_settings(s);
            return s;
        };
        check("an old High file's FROXEL=0 (the old default) now allows the scene's fog",
              load_text("PRESET=High\nFROXEL=0\n").froxel);
        check("an old Low file keeps it off", !load_text("PRESET=Low\nFROXEL=0\n").froxel);
        check("a file written since keeps its choice", !load_text("PRESET=Custom\nFROXEL=0\nSETTINGS_VERSION=2\n").froxel);
        RenderSettings w;
        w.froxel = false;
        check("and what is written says it is new", render_settings_to_text(w).find("SETTINGS_VERSION=2") != std::string::npos);
        // 0.9.5: the distances. A file without them takes its preset's.
        const RenderSettings med = load_text("PRESET=Medium\nSETTINGS_VERSION=2\n");
        RenderSettings med_ref;
        med_ref.apply_preset(QualityPreset::Medium);
        check("a Medium file from before 0.9.5 gets Medium's shadow and detail distances",
              approx(med.shadow_distance, med_ref.shadow_distance) && approx(med.detail_distance, med_ref.detail_distance));
        const RenderSettings mine = load_text("PRESET=Custom\nSHADOW_DISTANCE=400\nDETAIL_DISTANCE=2.5\nSETTINGS_VERSION=2\n");
        check("a file's own distances are kept", approx(mine.shadow_distance, 400.0f) && approx(mine.detail_distance, 2.5f));
        std::error_code ec;
        std::filesystem::remove(f, ec);
    }

    std::printf("\n[group] a held frame rate\n");
    {
        // A card that needs 4 ms for what does not depend on the size and `whole` for the rest,
        // and tells it two frames later.
        schizo::editor::HeldShare held;
        const float allowed = 15.0f;
        float shares[2] = {1.0f, 1.0f};
        const auto run = [&](float whole, int frames, float smallest, float* lowest, float* highest, float* most) {
            float before = held.now();
            for (int k = 0; k < frames; ++k) {
                const float was = shares[k % 2], ms = 4.0f + whole * was * was;
                shares[k % 2] = held.next(ms, was, allowed, smallest);
                if (lowest) *lowest = std::fmin(*lowest, held.now());
                if (highest) *highest = std::fmax(*highest, held.now());
                if (most) *most = std::fmax(*most, std::fabs(held.now() - before));
                before = held.now();
            }
            return 4.0f + whole * held.now() * held.now();
        };
        float step = 0.0f;
        const float soon = run(25.0f, 25, 0.5f, nullptr, nullptr, &step);
        check("a scene twice too heavy is in time within 25 frames, in steps too small to see", soon < 16.0f && step < 0.051f);
        float low = 1.0f, high = 0.0f;
        run(25.0f, 600, 0.5f, &low, &high, nullptr);
        check("then the size stays: it does not swing", high - low < 0.03f && high < 0.75f);
        const float then = held.now();
        held.next(90.0f, then, allowed, 0.5f);
        check("one long frame changes nothing", std::fabs(held.now() - then) < 0.011f);
        run(8.0f, 600, 0.5f, nullptr, nullptr, nullptr);
        check("with time to spare it is drawn whole again", approx(held.now(), 1.0f));
        run(400.0f, 200, 0.5f, nullptr, nullptr, nullptr);
        check("never smaller than allowed", approx(held.now(), 0.5f));
        const schizo::editor::TestShare sweep("0.5,1,10"), none(nullptr);
        check("a test can sweep it", !none.set() && sweep.set() && approx(sweep.at(0), 0.5f) && approx(sweep.at(10), 1.0f) && approx(sweep.at(15), 0.75f));
    }

    std::printf("\n%s — %d failure(s)\n", g_failures ? "FAILED" : "PASSED", g_failures);
    return g_failures ? 1 : 0;
}
