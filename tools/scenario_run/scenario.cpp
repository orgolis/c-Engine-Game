#include "scenario.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace gws::scenario {

namespace {

std::string trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    const size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool to_int(const std::string& v, int& out) {
    char* end = nullptr;
    const long x = std::strtol(v.c_str(), &end, 10);
    if (end == v.c_str() || trim(end).size()) return false;
    out = static_cast<int>(x);
    return true;
}

bool to_double(const std::string& v, double& out) {
    char* end = nullptr;
    const double x = std::strtod(v.c_str(), &end);
    if (end == v.c_str() || trim(end).size()) return false;
    out = x;
    return true;
}

// "0.5%" -> 0.005, "0.005" -> 0.005.
bool to_fraction(std::string v, double& out) {
    const bool pct = !v.empty() && v.back() == '%';
    if (pct) v.pop_back();
    if (!to_double(trim(v), out)) return false;
    if (pct) out /= 100.0;
    return out >= 0.0;
}

bool to_bool(const std::string& v, bool& out) {
    if (v == "1" || v == "on" || v == "yes" || v == "true") { out = true; return true; }
    if (v == "0" || v == "off" || v == "no" || v == "false") { out = false; return true; }
    return false;
}

}  // namespace

std::vector<int> Scenario::shot_frames() const {
    std::vector<int> v = shots;
    if (v.empty()) v.push_back(frames);
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
    return v;
}

bool parse(const std::string& text, Scenario& s, std::string& error) {
    std::istringstream in(text);
    std::string line;
    int n = 0;
    bool frames_said = false, play_said = false;
    auto fail = [&](const std::string& why) {
        error = "line " + std::to_string(n) + ": " + why;
        return false;
    };
    while (std::getline(in, line)) {
        ++n;
        if (const size_t hash = line.find('#'); hash != std::string::npos) line.erase(hash);
        line = trim(line);
        if (line.empty()) continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) return fail("expected key = value");
        const std::string key = trim(line.substr(0, eq));
        const std::string val = trim(line.substr(eq + 1));
        if (key == "scene") {
            s.scene = val;
        } else if (key == "frames") {
            if (!to_int(val, s.frames) || s.frames < 4) return fail("frames: a whole number, 4 or more");
            frames_said = true;
        } else if (key == "camera") {
            double v[6];
            std::string c = val;
            for (char& ch : c) if (ch == ',') ch = ' ';
            std::istringstream cs(c);
            int k = 0;
            while (k < 6 && (cs >> v[k])) ++k;
            std::string rest;
            if (k != 6 || (cs >> rest)) return fail("camera: six numbers, eye x,y,z then target x,y,z");
            char buf[192];
            std::snprintf(buf, sizeof buf, "%g,%g,%g,%g,%g,%g", v[0], v[1], v[2], v[3], v[4], v[5]);
            s.camera = buf;
        } else if (key == "shots") {
            s.shots.clear();
            std::string c = val;
            for (char& ch : c) if (ch == ',') ch = ' ';
            std::istringstream cs(c);
            std::string tok;
            while (cs >> tok) {
                int f = 0;
                if (!to_int(tok, f) || f < 3) return fail("shots: frame numbers, 3 or more");
                s.shots.push_back(f);
            }
        } else if (key == "play") {
            if (!to_int(val, s.play) || s.play < 0) return fail("play: a frame number (0: no Play)");
            play_said = true;
        } else if (key == "settings") {
            s.settings = val;
        } else if (key == "env") {
            const size_t e = val.find('=');
            const std::string k = trim(val.substr(0, e));
            if (k.empty()) return fail("env: NAME=value");
            s.env.emplace_back(k, e == std::string::npos ? std::string("1") : trim(val.substr(e + 1)));
        } else if (key == "vsync") {
            if (!to_bool(val, s.vsync)) return fail("vsync: on or off");
        } else if (key == "warmup") {
            if (!to_int(val, s.warmup) || s.warmup < 0) return fail("warmup: a frame number");
        } else if (key == "fixed_dt") {
            if (!to_double(val, s.fixed_dt) || s.fixed_dt < 0.0) return fail("fixed_dt: seconds a frame (0: real time)");
        } else if (key == "timeout") {
            if (!to_int(val, s.timeout_s) || s.timeout_s < 5) return fail("timeout: seconds, 5 or more");
        } else if (key == "validation") {
            if (!to_bool(val, s.validation)) return fail("validation: on or off");
        } else if (key == "pixel_delta") {
            if (!to_int(val, s.pixel_delta) || s.pixel_delta < 0 || s.pixel_delta > 255) return fail("pixel_delta: 0..255");
        } else if (key == "max_changed") {
            if (!to_fraction(val, s.max_changed) || s.max_changed > 1.0) return fail("max_changed: a share, like 0.5%");
        } else if (key == "perf_change") {
            if (!to_fraction(val, s.perf_change)) return fail("perf_change: a share, like 15%");
        } else if (key == "perf_floor") {
            if (!to_double(val, s.perf_floor_ms) || s.perf_floor_ms < 0.0) return fail("perf_floor: milliseconds");
        } else if (key == "budget") {
            std::istringstream in(val);
            Scenario::Budget b;
            std::string times, rest;
            const std::string bad = "budget: a counter of the trace, how much, and from how many times that on it fails (4x): cmd.draws 200 2x";
            if (!(in >> b.counter >> b.value) || !(b.value > 0.0)) return fail(bad);
            if (in >> times && (times.back() != 'x' || !to_double(times.substr(0, times.size() - 1), b.times) || b.times < 1.0 || in >> rest)) return fail(bad);
            s.budgets.push_back(b);
        } else if (key == "perf") {
            if (val != "warn" && val != "fail" && val != "off") return fail("perf: warn, fail or off");
            s.perf = val;
        } else if (schizo::playtest::is_play_key(key)) {
            std::string why;
            if (!schizo::playtest::read_line(key, val, s.play_test, why)) return fail(why);
        } else {
            return fail("unknown key '" + key + "'");
        }
    }
    if (s.scene.empty()) { n = 0; return fail("no scene = ..."); }
    if (!s.play_test.empty()) {
        n = 0;
        if (play_said && s.play == 0) return fail("it presses or expects something, so it needs Play: play = 10, or leave play out");
        if (!play_said) s.play = 10;
        if (s.fixed_dt <= 0.0) return fail("it presses or expects something at a frame, so it needs a fixed_dt");
        const int last = s.play_test.last_frame();
        // The run's frames count from 0, and Play's first one is the one after it began.
        if (!frames_said && last > 0) {
            s.frames = s.play + 1 + last;
            for (int f : s.shots) s.frames = std::max(s.frames, f);
        }
        s.play_test.frames = s.frames - s.play - 1;
        if (s.play_test.frames < std::max(1, last))
            return fail("frame " + std::to_string(std::max(1, last)) + " of Play is asked for, and frames = " + std::to_string(s.frames) + " with play = " +
                        std::to_string(s.play) + " leaves " + std::to_string(std::max(0, s.play_test.frames)));
    }
    for (int f : s.shots)
        if (f > s.frames) { n = 0; return fail("shot frame " + std::to_string(f) + " is past frames = " + std::to_string(s.frames)); }
    return true;
}

// ---- pictures -------------------------------------------------------------

bool read_tga(const std::string& path, Image& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    uint8_t h[18];
    if (!f.read(reinterpret_cast<char*>(h), 18)) return false;
    if (h[2] != 2) return false;                       // uncompressed true colour only
    const int w = h[12] | (h[13] << 8), ht = h[14] | (h[15] << 8);
    const int bpp = h[16];
    if (w <= 0 || ht <= 0 || (bpp != 24 && bpp != 32)) return false;
    f.seekg(18 + h[0] + (h[1] ? (h[5] | (h[6] << 8)) * ((h[7] + 7) / 8) : 0));
    const int bytes = bpp / 8;
    std::vector<uint8_t> raw(static_cast<size_t>(w) * ht * bytes);
    if (!f.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()))) return false;
    const bool top_first = (h[17] & 0x20) != 0;
    out.w = w; out.h = ht;
    out.bgr.resize(static_cast<size_t>(w) * ht * 3);
    for (int y = 0; y < ht; ++y) {
        const uint8_t* src = raw.data() + static_cast<size_t>(top_first ? y : ht - 1 - y) * w * bytes;
        uint8_t* dst = out.bgr.data() + static_cast<size_t>(y) * w * 3;
        for (int x = 0; x < w; ++x) {
            dst[x * 3 + 0] = src[x * bytes + 0];
            dst[x * 3 + 1] = src[x * bytes + 1];
            dst[x * 3 + 2] = src[x * bytes + 2];
        }
    }
    return true;
}

bool write_tga(const std::string& path, const Image& img) {
    if (img.empty()) return false;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    const uint8_t h[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                           uint8_t(img.w & 0xFF), uint8_t(img.w >> 8), uint8_t(img.h & 0xFF), uint8_t(img.h >> 8),
                           24, 0x20};                  // top row first
    f.write(reinterpret_cast<const char*>(h), 18);
    f.write(reinterpret_cast<const char*>(img.bgr.data()), static_cast<std::streamsize>(img.bgr.size()));
    return static_cast<bool>(f);
}

bool write_bmp(const std::string& path, const Image& img) {
    if (img.empty()) return false;
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    const uint32_t row = (static_cast<uint32_t>(img.w) * 3 + 3) & ~3u;
    const uint32_t data = row * static_cast<uint32_t>(img.h);
    uint8_t h[54] = {'B', 'M'};
    auto put = [&](int at, uint32_t v) { for (int i = 0; i < 4; ++i) h[at + i] = uint8_t(v >> (8 * i)); };
    put(2, 54 + data); put(10, 54); put(14, 40); put(18, static_cast<uint32_t>(img.w));
    put(22, static_cast<uint32_t>(img.h)); h[26] = 1; h[28] = 24; put(34, data);
    f.write(reinterpret_cast<const char*>(h), 54);
    std::vector<uint8_t> line(row, 0);
    for (int y = img.h - 1; y >= 0; --y) {                 // BMP rows run bottom-up
        std::copy_n(img.bgr.data() + static_cast<size_t>(y) * img.w * 3, img.w * 3, line.data());
        f.write(reinterpret_cast<const char*>(line.data()), row);
    }
    return static_cast<bool>(f);
}

Image crop(const Image& img, int x, int y, int w, int h) {
    const int x0 = std::clamp(x, 0, img.w), y0 = std::clamp(y, 0, img.h);
    const int x1 = std::clamp(x + w, 0, img.w), y1 = std::clamp(y + h, 0, img.h);
    Image out;
    if (x1 <= x0 || y1 <= y0) return out;
    out.w = x1 - x0; out.h = y1 - y0;
    out.bgr.resize(static_cast<size_t>(out.w) * out.h * 3);
    for (int r = 0; r < out.h; ++r)
        std::copy_n(img.bgr.data() + (static_cast<size_t>(y0 + r) * img.w + x0) * 3, out.w * 3,
                    out.bgr.data() + static_cast<size_t>(r) * out.w * 3);
    return out;
}

Image half(const Image& img) {
    Image out;
    out.w = std::max(1, img.w / 2); out.h = std::max(1, img.h / 2);
    out.bgr.resize(static_cast<size_t>(out.w) * out.h * 3);
    for (int y = 0; y < out.h; ++y)
        for (int x = 0; x < out.w; ++x)
            for (int c = 0; c < 3; ++c)
                out.bgr[(static_cast<size_t>(y) * out.w + x) * 3 + c] =
                    img.bgr[(static_cast<size_t>(std::min(y * 2, img.h - 1)) * img.w + std::min(x * 2, img.w - 1)) * 3 + c];
    return out;
}

ImageDiff diff_images(const Image& a, const Image& b, int pixel_delta) {
    ImageDiff d;
    if (a.w != b.w || a.h != b.h) { d.size_mismatch = true; return d; }
    d.picture.w = b.w; d.picture.h = b.h;
    d.picture.bgr.resize(b.bgr.size());
    d.x0 = b.w; d.y0 = b.h;
    double sum = 0.0;
    for (int y = 0; y < b.h; ++y)
        for (int x = 0; x < b.w; ++x) {
            const size_t i = (static_cast<size_t>(y) * b.w + x) * 3;
            int m = 0;
            for (int c = 0; c < 3; ++c) {
                const int dc = std::abs(int(a.bgr[i + c]) - int(b.bgr[i + c]));
                m = std::max(m, dc);
                sum += dc;
            }
            d.max_delta = std::max(d.max_delta, m);
            const uint8_t grey = uint8_t((b.bgr[i] * 29 + b.bgr[i + 1] * 150 + b.bgr[i + 2] * 77) >> 9);  // dimmed
            if (m > pixel_delta) {
                ++d.changed;
                d.x0 = std::min(d.x0, x); d.y0 = std::min(d.y0, y);
                d.x1 = std::max(d.x1, x); d.y1 = std::max(d.y1, y);
                d.picture.bgr[i + 0] = 0; d.picture.bgr[i + 1] = 0;
                d.picture.bgr[i + 2] = uint8_t(std::min(255, 128 + m));
            } else {
                d.picture.bgr[i + 0] = d.picture.bgr[i + 1] = d.picture.bgr[i + 2] = grey;
            }
        }
    const double px = double(b.w) * b.h;
    d.changed_frac = px > 0 ? double(d.changed) / px : 0.0;
    d.mean_delta = px > 0 ? sum / (px * 3.0) : 0.0;
    if (d.changed == 0) { d.x0 = d.y0 = 0; d.x1 = d.y1 = -1; }
    return d;
}

// ---- the log --------------------------------------------------------------

std::string shape_of(const std::string& line) {
    // "[2026-12-19 10:00:01.123] [editor] [error] text" -> "[error] text"
    std::string s = line;
    if (const size_t lvl = s.find("] ["); lvl != std::string::npos) {
        for (const char* tag : {"[error]", "[critical]", "[warning]"})
            if (const size_t at = s.find(tag); at != std::string::npos) { s = s.substr(at); break; }
    }
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (std::isdigit(static_cast<unsigned char>(c))) {
            if (out.empty() || out.back() != '#') out += '#';
        } else if (c != '\r') {
            out += c;
        }
    }
    if (out.size() > 220) out = out.substr(0, 220) + "...";
    return trim(out);
}

LogScan scan_log(const std::string& text) {
    LogScan r;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        const bool err = line.find("[error]") != std::string::npos;
        const bool crit = line.find("[critical]") != std::string::npos;
        const bool val = line.find("Validation Error") != std::string::npos || line.find("VUID-") != std::string::npos;
        if (!err && !crit && !val) continue;
        r.errors += err; r.criticals += crit; r.validation += val;
        const std::string sh = shape_of(line);
        if (std::find(r.shapes.begin(), r.shapes.end(), sh) == r.shapes.end()) r.shapes.push_back(sh);
    }
    return r;
}

// ---- timings --------------------------------------------------------------

gws::trace::Capture from_frame(const gws::trace::Capture& c, uint64_t first) {
    size_t k = 0;
    while (k < c.frames.size() && c.frames[k].index < first) ++k;
    if (k == 0 || k >= c.frames.size()) return c;
    gws::trace::Capture o;
    o.source = c.source;
    o.zone_cost_ns = c.zone_cost_ns;
    const double t0 = c.frames[k].begin_us;
    for (size_t i = k; i < c.frames.size(); ++i) {
        auto f = c.frames[i];
        f.begin_us -= t0;
        o.frames.push_back(f);
    }
    for (const auto& t : c.tracks) {
        gws::trace::CapTrack nt = t;
        nt.zones.clear();
        for (const auto& z : t.zones)
            if (z.start_us >= t0) { auto nz = z; nz.start_us -= t0; nt.zones.push_back(nz); }
        o.tracks.push_back(std::move(nt));
    }
    for (const auto& [name, v] : c.counters)
        o.counters[name] = v.size() == c.frames.size() ? std::vector<double>(v.begin() + static_cast<std::ptrdiff_t>(k), v.end()) : v;
    for (const auto& in : c.instants)
        if (in.ts_us >= t0) { auto ni = in; ni.ts_us -= t0; o.instants.push_back(ni); }
    return o;
}

namespace {
double middle(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) * 0.5;
}
}  // namespace

gws::trace::Comparison middle_of(const std::vector<gws::trace::Comparison>& runs) {
    gws::trace::Comparison out;
    if (runs.empty()) return out;
    const auto of = [&](auto&& number) {
        std::vector<double> v;
        for (const auto& r : runs) v.push_back(number(r));
        return middle(std::move(v));
    };
    for (const bool b : {false, true}) {
        const auto side = [b](const gws::trace::Comparison& r) -> const gws::trace::Summary& { return b ? r.b : r.a; };
        gws::trace::Summary& s = b ? out.b : out.a;
        s = side(runs.front());
        s.frame_avg = of([&](const auto& r) { return side(r).frame_avg; });
        s.frame_p50 = of([&](const auto& r) { return side(r).frame_p50; });
        s.frame_p95 = of([&](const auto& r) { return side(r).frame_p95; });
        s.frame_p99 = of([&](const auto& r) { return side(r).frame_p99; });
        s.frame_max = of([&](const auto& r) { return side(r).frame_max; });
        s.gpu_busy_ms = of([&](const auto& r) { return side(r).gpu_busy_ms; });
    }
    // A zone or counter that a run did not have cost nothing in it.
    std::map<std::pair<bool, std::string>, std::array<std::vector<double>, 4>> zones;
    std::map<std::string, std::array<std::vector<double>, 2>> counters;
    for (size_t i = 0; i < runs.size(); ++i) {
        for (const auto& z : runs[i].zones) {
            auto& v = zones[{z.gpu, z.name}];
            for (auto& one : v) one.resize(runs.size(), 0.0);
            v[0][i] = z.a_ms; v[1][i] = z.b_ms; v[2][i] = z.a_calls; v[3][i] = z.b_calls;
        }
        for (const auto& c : runs[i].counters) {
            auto& v = counters[c.name];
            for (auto& one : v) one.resize(runs.size(), 0.0);
            v[0][i] = c.a; v[1][i] = c.b;
        }
    }
    for (auto& [key, v] : zones) {
        gws::trace::ZoneDelta z;
        z.gpu = key.first; z.name = key.second;
        z.a_ms = middle(v[0]); z.b_ms = middle(v[1]); z.a_calls = middle(v[2]); z.b_calls = middle(v[3]);
        out.zones.push_back(std::move(z));
    }
    std::stable_sort(out.zones.begin(), out.zones.end(),
                     [](const auto& x, const auto& y) { return std::abs(x.delta()) > std::abs(y.delta()); });
    for (auto& [name, v] : counters) out.counters.push_back({name, middle(v[0]), middle(v[1])});
    return out;
}

std::vector<BudgetVerdict> judge_budgets(const gws::trace::Summary& now, const Scenario& s) {
    std::vector<BudgetVerdict> out;
    for (const auto& b : s.budgets) {
        char t[256];
        const auto it = now.counter_mean.find(b.counter);
        if (it == now.counter_mean.end()) {      // (a renamed counter would otherwise never fail again)
            std::snprintf(t, sizeof t, "budget %s: the trace has no such counter", b.counter.c_str());
            out.push_back({t, true});
            continue;
        }
        const bool failed = it->second > b.value * b.times;
        std::snprintf(t, sizeof t, "budget %s: %.6g of %.6g%s", b.counter.c_str(), std::round(it->second * 10.0) / 10.0, b.value,
                      failed ? ", far too much" : it->second > b.value ? ", over it" : "");
        out.push_back({t, failed});
    }
    return out;
}

PerfVerdict judge_perf(const gws::trace::Comparison& c, const Scenario& s, bool by_turns) {
    PerfVerdict v;
    v.p50_a = c.a.frame_p50; v.p50_b = c.b.frame_p50;
    if (c.a.frames == 0 || c.b.frames == 0) return v;
    // How much everything moved: the median ratio over the zones big enough to
    // time well. A machine that got slower overall (power saving, another
    // program, a display asleep) moves them all together; a regression moves a few.
    std::vector<double> ratios;
    for (const auto& z : c.zones)
        if (z.a_ms >= s.perf_floor_ms && z.b_ms > 0.0) ratios.push_back(z.b_ms / z.a_ms);
    if (ratios.size() >= 5) {
        std::nth_element(ratios.begin(), ratios.begin() + ratios.size() / 2, ratios.end());
        v.scale = ratios[ratios.size() / 2];
    }
    const double frame_ratio = v.p50_a > 0 ? v.p50_b / v.p50_a : 1.0;
    if (!by_turns && v.scale > 1.5 && frame_ratio > 1.4) { v.machine_slow = true; return v; }
    v.judged = true;
    auto line = [](const std::string& name, bool gpu, double a, double b) {
        char buf[320];
        std::snprintf(buf, sizeof buf, "%s%s: %.2f -> %.2f ms a frame (%+.0f%%)", gpu ? "GPU " : "", name.c_str(), a, b,
                      a > 0 ? (b / a - 1.0) * 100.0 : 100.0);
        return std::string(buf);
    };
    if (v.p50_b - v.p50_a > s.perf_floor_ms && v.p50_b > v.p50_a * (1.0 + s.perf_change))
        v.slower.push_back(line("frame (median)", false, v.p50_a, v.p50_b));
    else if (v.p50_a - v.p50_b > s.perf_floor_ms && v.p50_a > v.p50_b * (1.0 + s.perf_change))
        v.faster.push_back(line("frame (median)", false, v.p50_a, v.p50_b));
    for (const auto& z : c.zones) {             // largest change first
        const double d = z.b_ms - z.a_ms;
        if (d > s.perf_floor_ms && z.b_ms > z.a_ms * (1.0 + s.perf_change)) {
            if (v.slower.size() < 10) v.slower.push_back(line(z.name, z.gpu, z.a_ms, z.b_ms));
        } else if (-d > s.perf_floor_ms && z.a_ms > z.b_ms * (1.0 + s.perf_change)) {
            if (v.faster.size() < 10) v.faster.push_back(line(z.name, z.gpu, z.a_ms, z.b_ms));
        }
    }
    return v;
}

}  // namespace gws::scenario
