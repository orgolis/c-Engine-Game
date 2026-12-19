// scenario_check: the half of scenario_run that needs no editor and no GPU --
// reading scenario files, reading and comparing pictures, reading the log,
// judging timings -- on made-up inputs with known answers. CI runs it; the
// rendering half needs a GPU and runs on a developer's machine.

#include "../scenario_run/scenario.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>

namespace sc = gws::scenario;
namespace tr = gws::trace;

static int g_failed = 0, g_passed = 0;
#define CHECK(cond, ...)                                                              \
    do {                                                                              \
        if (cond) { ++g_passed; }                                                     \
        else { ++g_failed; std::printf("FAIL %s:%d  ", __FILE__, __LINE__);           \
               std::printf(__VA_ARGS__); std::printf("\n"); }                         \
    } while (0)

static sc::Image noise_image(int w, int h, unsigned seed) {
    sc::Image img;
    img.w = w; img.h = h;
    img.bgr.resize(static_cast<size_t>(w) * h * 3);
    unsigned s = seed;
    for (auto& b : img.bgr) { s = s * 1664525u + 1013904223u; b = uint8_t(40 + (s >> 24) % 160); }
    return img;
}

static void parsing() {
    sc::Scenario s;
    std::string err;
    const char* text =
        "# a lake\n"
        "scene  = scenes/main.scene\n"
        "frames = 240   # then exit\n"
        "camera = 0, 30, 60,  0, 0, 0\n"
        "shots  = 240, 200\n"
        "env    = GWS_WATER_FFT=1\n"
        "env    = GWS_NO_FX\n"
        "max_changed = 0.5%\n"
        "perf = fail\n";
    CHECK(sc::parse(text, s, err), "parse: %s", err.c_str());
    CHECK(s.scene == "scenes/main.scene" && s.frames == 240, "scene/frames");
    CHECK(s.camera == "0,30,60,0,0,0", "camera normalised: %s", s.camera.c_str());
    CHECK(s.shot_frames() == std::vector<int>({200, 240}), "shots sorted");
    CHECK(s.env.size() == 2 && s.env[1].first == "GWS_NO_FX" && s.env[1].second == "1", "env, bare name means 1");
    CHECK(std::fabs(s.max_changed - 0.005) < 1e-12, "0.5%% is 0.005: %g", s.max_changed);
    CHECK(s.perf == "fail", "perf");

    sc::Scenario d;
    CHECK(sc::parse("scene = a.scene\n", d, err) && d.shot_frames() == std::vector<int>({300}), "default: the last frame");

    auto bad_ = [] { return sc::Scenario{}; };
    sc::Scenario bad = bad_();
    CHECK(!sc::parse("scene = a\nframs = 10\n", bad, err) && err.find("frams") != std::string::npos, "a typo is an error: %s", err.c_str());
    bad = bad_();
    CHECK(!sc::parse("frames = 10\n", bad, err), "no scene is an error");
    bad = bad_();
    CHECK(!sc::parse("scene = a\nframes = 100\nshots = 150\n", bad, err), "a shot past the end is an error");
    bad = bad_();
    CHECK(!sc::parse("scene = a\ncamera = 1,2,3\n", bad, err), "a camera needs six numbers");
}

static void pictures() {
    namespace fs = std::filesystem;
    const sc::Image a = noise_image(64, 48, 7);

    // A file round trip, both row orders.
    const fs::path dir = fs::temp_directory_path() / "scenario_check";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string p = (dir / "a.tga").string();
    sc::Image back;
    CHECK(sc::write_tga(p, a) && sc::read_tga(p, back) && back.w == a.w && back.h == a.h && back.bgr == a.bgr, "tga round trip");
    {   // bottom-up 24-bit, what --screenshot writes
        std::vector<uint8_t> f = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 2, 0, 24, 0};
        const uint8_t rows[2][6] = {{1, 2, 3, 4, 5, 6}, {7, 8, 9, 10, 11, 12}};   // bottom row first
        for (auto& r : rows) f.insert(f.end(), r, r + 6);
        const std::string q = (dir / "b.tga").string();
        FILE* h = std::fopen(q.c_str(), "wb");
        std::fwrite(f.data(), 1, f.size(), h);
        std::fclose(h);
        sc::Image b;
        CHECK(sc::read_tga(q, b) && b.bgr[0] == 7 && b.bgr[6] == 1, "bottom-up rows come out top first");
    }
    CHECK(sc::write_bmp((dir / "a.bmp").string(), a) && fs::file_size(dir / "a.bmp") == 54 + 64 * 3 * 48, "bmp size");

    // The same picture: nothing changed.
    sc::ImageDiff d = sc::diff_images(a, a, 16);
    CHECK(d.changed == 0 && d.max_delta == 0 && d.x1 < d.x0, "identical: no change");

    // Small noise everywhere (TAA, dithering): under the tolerance.
    sc::Image n = a;
    for (size_t i = 0; i < n.bgr.size(); i += 7) n.bgr[i] = uint8_t(n.bgr[i] + 9);
    d = sc::diff_images(a, n, 16);
    CHECK(d.changed == 0 && d.max_delta == 9, "noise under the tolerance: changed %zu max %d", d.changed, d.max_delta);

    // A block that moved: found, boxed, counted.
    sc::Image m = a;
    for (int y = 10; y < 20; ++y)
        for (int x = 30; x < 40; ++x)
            for (int c = 0; c < 3; ++c) m.bgr[(static_cast<size_t>(y) * m.w + x) * 3 + c] = 255;
    d = sc::diff_images(a, m, 16);
    CHECK(d.changed > 80 && d.changed <= 100, "block: %zu changed", d.changed);
    CHECK(d.x0 >= 30 && d.x1 <= 39 && d.y0 >= 10 && d.y1 <= 19, "block box %d-%d %d-%d", d.x0, d.x1, d.y0, d.y1);
    CHECK(d.changed_frac > 0.005, "a 10x10 block in 64x48 is over 0.5%%");
    CHECK(d.picture.bgr[(15 * 64 + 35) * 3 + 2] >= 128 && d.picture.bgr[(15 * 64 + 35) * 3 + 0] == 0, "changed pixels drawn red");

    // A different size is its own failure.
    d = sc::diff_images(a, noise_image(32, 48, 7), 16);
    CHECK(d.size_mismatch, "size mismatch");

    // Cropping to the viewport, clipped to the picture.
    const sc::Image c = sc::crop(a, 60, 40, 10, 10);
    CHECK(c.w == 4 && c.h == 8 && c.bgr[0] == a.bgr[(40 * 64 + 60) * 3], "crop clips: %dx%d", c.w, c.h);
    CHECK(sc::half(a).w == 32 && sc::half(a).h == 24, "half");
    fs::remove_all(dir, ec);
}

static void logs() {
    const std::string log =
        "[2026-12-19 10:00:01.123] [info] started\n"
        "[2026-12-19 10:00:01.200] [editor] [error] buffer 12 lost\n"
        "[2026-12-19 10:00:01.300] [editor] [error] buffer 7 lost\n"
        "[2026-12-19 10:00:01.400] [critical] device lost\n"
        "Validation Error: [ VUID-vkCmdDraw-None-02699 ] Object 0: handle = 0x1234\n"
        "[2026-12-19 10:00:01.500] [warning] slow frame\n";
    const sc::LogScan s = sc::scan_log(log);
    CHECK(s.errors == 2 && s.criticals == 1 && s.validation == 1, "counts %d %d %d", s.errors, s.criticals, s.validation);
    CHECK(s.shapes.size() == 3, "two 'buffer N lost' are one problem: %zu shapes", s.shapes.size());
    CHECK(!s.shapes.empty() && s.shapes[0] == "[error] buffer # lost", "shape: '%s'", s.shapes.empty() ? "" : s.shapes[0].c_str());
}

static tr::Comparison comparison(double p50a, double p50b, std::vector<std::pair<double, double>> zones) {
    tr::Comparison c;
    c.a.frames = c.b.frames = 100;
    c.a.frame_p50 = p50a; c.b.frame_p50 = p50b;
    int i = 0;
    for (const auto& [a, b] : zones) {
        tr::ZoneDelta z;
        z.name = "zone" + std::to_string(i++);
        z.a_ms = a; z.b_ms = b;
        c.zones.push_back(z);
    }
    return c;
}

static void timings() {
    sc::Scenario s;   // 15% and 0.2 ms
    // One zone got slower, the rest the same.
    sc::PerfVerdict v = sc::judge_perf(comparison(16.0, 17.2, {{1.0, 2.2}, {3, 3}, {2, 2}, {1, 1.02}, {0.5, 0.5}, {4, 4.1}}), s);
    CHECK(v.judged && v.slower.size() == 1 && v.slower[0].find("zone0") != std::string::npos, "one zone slower: %zu", v.slower.size());

    // Below the floor: 0.05 -> 0.12 ms is +140% but nothing to chase.
    v = sc::judge_perf(comparison(16.0, 16.0, {{0.05, 0.12}, {3, 3}}), s);
    CHECK(v.judged && v.slower.empty(), "tiny zones are not regressions");

    // The whole machine got slower: every zone x3, the frame x3 -- not 6 regressions.
    v = sc::judge_perf(comparison(16.0, 48.0, {{1, 3}, {2, 6}, {3, 9}, {1, 3.1}, {0.5, 1.5}, {4, 12}}), s);
    CHECK(v.machine_slow && !v.judged && !v.regressed() && v.scale > 2.5, "machine slow, scale %.2f", v.scale);

    // The frame itself slower.
    v = sc::judge_perf(comparison(16.0, 21.0, {{1, 1}, {2, 2}}), s);
    CHECK(v.regressed() && v.slower[0].find("frame") != std::string::npos, "frame median slower");

    // Faster is reported, not failed.
    v = sc::judge_perf(comparison(16.0, 16.0, {{3.0, 1.0}}), s);
    CHECK(v.judged && v.slower.empty() && v.faster.size() == 1, "faster");
}

static void warmup() {
    tr::Capture c;
    for (uint64_t i = 0; i < 10; ++i) c.frames.push_back({i, i * 10000.0, i < 5 ? 9000.0 : 4000.0});
    tr::CapTrack t;
    t.name = "main";
    for (uint64_t i = 0; i < 10; ++i) t.zones.push_back({"work", i * 10000.0, i < 5 ? 8000.0 : 3000.0, 0});
    c.tracks.push_back(t);
    c.counters["heap"] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    const tr::Capture w = sc::from_frame(c, 5);
    CHECK(w.frames.size() == 5 && w.frames[0].index == 5 && w.frames[0].begin_us == 0.0, "frames from 5, shifted");
    CHECK(w.tracks.size() == 1 && w.tracks[0].zones.size() == 5 && w.tracks[0].zones[0].start_us == 0.0, "zones from 5");
    CHECK(w.counters.at("heap").size() == 5 && w.counters.at("heap")[0] == 6, "counters sliced");
    const tr::Summary s = tr::summarize(w);
    CHECK(std::fabs(s.frame_p50 - 4.0) < 0.01, "loading frames left out: median %.3f", s.frame_p50);
    CHECK(sc::from_frame(c, 50).frames.size() == 10, "past the end: the whole capture");
}

int main() {
    parsing();
    pictures();
    logs();
    timings();
    warmup();
    std::printf("scenario_check: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed ? 1 : 0;
}
