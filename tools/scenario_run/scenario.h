#pragma once

// ============================================================
// Scenarios: a view of a scene, rendered the same way every time and
// compared to how it looked before (engine development tool)
// ============================================================
//
// A scenario is a small text file in a project's scenarios/ folder:
//
//   # the lake from the south shore, waves on
//   scene    = scenes/main.scene
//   frames   = 240                    # render this many, then exit
//   camera   = 0,30,60, 0,0,0         # eye x,y,z  then what it looks at
//   shots    = 200, 240               # frames to keep (default: the last)
//   play     = 0                      # enter Play at this frame (0: stay in the editor)
//   settings = FROXEL=1;DDGI=0        # render settings for this run only
//   env      = GWS_WATER_FFT=1        # any switch; one a line, as many as needed
//   press    = E @ 60 for 5           # play it: keys, and what must come of them
//   expect   = flag door_open by 200  # (engine/core/playtest/play_test.h has all of these)
//   never    = event died
//
// scenario_run renders it, keeps the viewport of each shot, the trace and the
// log, and compares them to the scenario's baseline: the pictures pixel by
// pixel (with a tolerance), the frame and every zone's cost, and the errors in
// the log. This file is the part that needs no editor and no GPU, so
// scenario_check can test it anywhere.

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "playtest/play_test.h"
#include "profiler/capture.h"

namespace gws::scenario {

struct Scenario {
    std::string name;                 // the file's name without .scenario
    std::string scene;                // relative to the project
    int         frames = 300;
    std::string camera;               // "x,y,z,tx,ty,tz" (empty: the scene's own view)
    std::vector<int> shots;           // empty: the last frame
    int         play = 0;
    std::string settings;             // GWS_RENDER_SETTINGS_OVERRIDE
    bool        vsync = false;        // off: a frame's time is its cost, not the wait for the display
    int         warmup = -1;          // timings from this frame on (-1: the second half; loading is not judged)
    std::vector<std::pair<std::string, std::string>> env;
    double      fixed_dt = 1.0 / 60.0; // every frame advances time by this: frame N looks the same every run
    int         timeout_s = 300;
    bool        validation = false;   // a second run with the Vulkan validation layers, for their errors only
    // Pictures: a pixel has changed when a channel moved more than pixel_delta;
    // the shot fails when more than max_changed of the viewport has.
    int         pixel_delta = 16;
    double      max_changed = 0.005;
    // Timings: a zone is slower when it costs perf_change more AND perf_floor_ms
    // more a frame. "warn" reports it, "fail" fails the scenario, "off" skips.
    double      perf_change = 0.15;
    double      perf_floor_ms = 0.2;
    std::string perf = "warn";
    /// What it may use: a counter of the trace (cmd.draws, gpu.kind.textures_MB ...), its mean from
    /// the warm-up on. Shown every time; the scenario fails at `times` as much.
    struct Budget { std::string counter; double value = 0.0, times = 4.0; };
    std::vector<Budget> budgets;
    // What it presses and expects. Its frames are those of Play, which begins at
    // frame `play` of the run and lasts to the end of it.
    schizo::playtest::Plan play_test;
    bool                   expects() const { return !play_test.expectations.empty(); }
    /// Whether pictures are compared: not when it only expects something.
    bool                   pictures() const { return !expects() || !shots.empty() || !camera.empty(); }

    /// The frames to keep, sorted, the last frame included when none are given.
    std::vector<int> shot_frames() const;
    int warmup_frame() const { return warmup >= 0 ? warmup : frames / 2; }
};

/// Reads a scenario file's text. Unknown keys and bad values are errors (a
/// typo silently ignored would make a scenario test less than it says).
bool parse(const std::string& text, Scenario& out, std::string& error);

// ---- pictures -------------------------------------------------------------

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> bgr;         // top row first, 3 bytes a pixel
    bool empty() const { return w <= 0 || h <= 0; }
};

/// Uncompressed 24/32-bit TGA, either row order (what --screenshot writes).
bool read_tga(const std::string& path, Image& out);
bool write_tga(const std::string& path, const Image& img);
/// 24-bit BMP: what a browser shows without help (the HTML report).
bool write_bmp(const std::string& path, const Image& img);
/// The part of an image inside a rectangle (clipped to it).
Image crop(const Image& img, int x, int y, int w, int h);
/// Every other pixel in both directions (smaller pictures for the report).
Image half(const Image& img);

struct ImageDiff {
    bool   size_mismatch = false;
    size_t changed = 0;               // pixels with a channel past the tolerance
    double changed_frac = 0.0;
    int    max_delta = 0;             // the largest channel change anywhere
    double mean_delta = 0.0;          // over all pixels and channels
    int    x0 = 0, y0 = 0, x1 = -1, y1 = -1;  // the box around the changed pixels (x1 < x0: none)
    Image  picture;                   // the new shot in grey, changed pixels in red
};

ImageDiff diff_images(const Image& baseline, const Image& now, int pixel_delta);

// ---- the log --------------------------------------------------------------

struct LogScan {
    int errors = 0, criticals = 0, validation = 0;
    /// Each distinct problem once, digits masked ("buffer 12 lost" and
    /// "buffer 7 lost" are one), in the order first seen.
    std::vector<std::string> shapes;
};

LogScan scan_log(const std::string& text);
/// A line's shape: timestamps and the logger name stripped, digits as '#'.
std::string shape_of(const std::string& line);

// ---- timings --------------------------------------------------------------

struct PerfVerdict {
    bool   judged = false;            // false: no baseline trace, or the machine was slower overall
    bool   machine_slow = false;
    double scale = 1.0;               // how much slower everything got (the typical zone's ratio)
    double p50_a = 0, p50_b = 0;      // frame median before and now
    std::vector<std::string> slower, faster;  // "water: 1.10 -> 1.62 ms a frame (+47%)"
    bool regressed() const { return judged && !slower.empty(); }
};

/// The capture from frame `first` on (times shifted to start there): the
/// loading at the start of a run costs differently every time.
gws::trace::Capture from_frame(const gws::trace::Capture& c, uint64_t first);

/// `by_turns`: both were measured at the same time on one machine, so everything slower is
/// the program and not the machine.
PerfVerdict judge_perf(const gws::trace::Comparison& c, const Scenario& s, bool by_turns = false);

/// Several comparisons of the same two programs as one: of each number the middle one, so a
/// run beside which something else was busy does not count.
gws::trace::Comparison middle_of(const std::vector<gws::trace::Comparison>& runs);

struct BudgetVerdict { std::string text; bool failed = false; };
/// Each budget and what was used of it ("cmd.draws: 143 of 200").
std::vector<BudgetVerdict> judge_budgets(const gws::trace::Summary& now, const Scenario& s);

}  // namespace gws::scenario
