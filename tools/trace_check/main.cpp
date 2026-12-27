// trace_check: the tracking tool's trace (engine/core/profiler/trace.h) says
// what happened. A trace that drops a thread, nests zones wrongly, puts the
// GPU somewhere else on the clock or sums to other totals than the profiler
// is worse than none: it is read as the truth.
//
//   trace_check              synthetic frames on two threads, with counters, a
//                            warning, GPU zones, CPU memory, GPU memory and
//                            commands; the written file checked against the
//                            profiler's own totals
//   trace_check file.json    check a real trace and summarise it: frames,
//                            threads, the costliest zones (CPU and GPU),
//                            counters, warnings, and the issues found in it
//   trace_check --compare a.json b.json
//                            the two captures zone by zone: frame times, what
//                            got slower or faster, counters that changed

#include "profiler/profiler.h"
#include "profiler/trace.h"
#include "profiler/memtrack.h"
#include "memory/frame_allocator.h"
#include "profiler/gpumem.h"
#include "profiler/capture.h"
#include "profiler/calm_times.h"
#include "jobs/job_system.h"

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <fstream>
#include "profiler/sampler.h"
#include "profiler/memwatch.h"
#include <cstdlib>
#include <cstring>
#include <vector>

using json = nlohmann::json;

static int g_fail = 0, g_pass = 0;
static void check(bool ok, const std::string& what) {
    if (ok) { ++g_pass; std::printf("  [OK] %s\n", what.c_str()); }
    else    { ++g_fail; std::printf("  [FAIL] %s\n", what.c_str()); }
}

struct Span { double ts, dur; std::string name; };

struct Parsed {
    bool ok = false;
    std::vector<Span> frames;
    std::map<std::pair<int, long long>, std::vector<Span>> tracks;   // (pid, tid) -> X events
    std::map<long long, std::string> thread_names;
    std::map<std::string, std::vector<double>> counters;
    std::vector<std::pair<std::string, std::string>> instants;      // name, message
    json other;
};

static Parsed parse(const std::string& path) {
    Parsed p;
    std::ifstream f(path, std::ios::binary);
    if (!f) return p;
    json j;
    try { f >> j; } catch (...) { return p; }
    if (!j.contains("traceEvents") || !j["traceEvents"].is_array()) return p;
    for (const json& e : j["traceEvents"]) {
        const std::string ph = e.value("ph", "");
        const int pid = e.value("pid", 0);
        const long long tid = e.value("tid", 0ll);
        if (ph == "X") {
            Span s{e.value("ts", 0.0), e.value("dur", 0.0), e.value("name", "")};
            if (pid == 1 && tid == 0) p.frames.push_back(s);
            else p.tracks[{pid, tid}].push_back(s);
        } else if (ph == "C") {
            p.counters[e.value("name", "")].push_back(e["args"].value("value", 0.0));
        } else if (ph == "i") {
            p.instants.emplace_back(e.value("name", ""), e["args"].value("message", ""));
        } else if (ph == "M" && e.value("name", "") == "thread_name" && pid == 1) {
            p.thread_names[tid] = e["args"].value("name", "");
        }
    }
    if (j.contains("otherData")) p.other = j["otherData"];
    p.ok = true;
    return p;
}

// Zones on one track either nest or follow each other: never half-overlap.
static bool nests(std::vector<Span> v, std::string& why) {
    std::sort(v.begin(), v.end(), [](const Span& a, const Span& b) {
        return a.ts != b.ts ? a.ts < b.ts : a.dur > b.dur;
    });
    std::vector<double> stack;   // end times
    const double eps = 0.002;    // the file's rounding (1 ns) twice
    for (const Span& s : v) {
        while (!stack.empty() && s.ts >= stack.back() - eps) stack.pop_back();
        if (!stack.empty() && s.ts + s.dur > stack.back() + eps) {
            char b[200];
            std::snprintf(b, sizeof b, "'%s' at %.3f us runs %.3f us past its parent", s.name.c_str(), s.ts,
                          s.ts + s.dur - stack.back());
            why = b;
            return false;
        }
        stack.push_back(s.ts + s.dur);
    }
    return true;
}

// Coverage of one track: the outermost zones merged, and the gaps between
// them by the zones on either side (what to put a zone round next).
struct Coverage {
    double covered_us = 0, span_us = 0;
    std::map<std::pair<std::string, std::string>, std::pair<double, int>> gaps;   // (before, after) -> (us, count)
    std::map<std::pair<std::string, std::string>, double> gap_max;               // the longest single one
};
static Coverage coverage(std::vector<Span> v, double t0, double t1) {
    Coverage c;
    c.span_us = t1 - t0;
    std::sort(v.begin(), v.end(), [](const Span& a, const Span& b) { return a.ts != b.ts ? a.ts < b.ts : a.dur > b.dur; });
    double end = -1e300;
    std::string last;
    for (const Span& s : v) {
        const double a = std::max(s.ts, t0), b = std::min(s.ts + s.dur, t1);
        if (b <= a) continue;
        if (a > end) {                       // a new outermost zone
            if (end > -1e299) {
                auto& g = c.gaps[{last, s.name}];
                g.first += a - end;
                ++g.second;
                double& m = c.gap_max[{last, s.name}];
                m = std::max(m, a - end);
            }
            c.covered_us += b - a;
            end = b;
            last = s.name;
        } else if (b > end) {                // runs past the one it started in
            c.covered_us += b - end;
            end = b;
            last = s.name;
        }
    }
    return c;
}
static void print_gaps(const Coverage& c, double frames, const char* what) {
    std::vector<std::pair<std::pair<std::string, std::string>, std::pair<double, int>>> g(c.gaps.begin(), c.gaps.end());
    std::sort(g.begin(), g.end(), [](const auto& a, const auto& b) { return a.second.first > b.second.first; });
    std::printf("%s: zones cover %.1f%% (%.3f of %.3f ms a frame); the largest gaps, a frame:\n", what,
                c.span_us > 0 ? 100.0 * c.covered_us / c.span_us : 0.0, c.covered_us / 1000.0 / frames,
                c.span_us / 1000.0 / frames);
    for (size_t i = 0; i < g.size() && i < 8; ++i)
        std::printf("  %8.3f ms  x%-5.1f (longest %8.3f ms)  after %-26s before %s\n", g[i].second.first / 1000.0 / frames,
                    double(g[i].second.second) / frames, c.gap_max.at(g[i].first) / 1000.0, g[i].first.first.c_str(),
                    g[i].first.second.c_str());
}

static int summarise(const std::string& path) {
    std::printf("trace_check %s\n", path.c_str());
    const Parsed p = parse(path);
    check(p.ok, "the file parses as a Chrome trace");
    if (!p.ok) return 1;
    check(!p.frames.empty(), "it has frames (" + std::to_string(p.frames.size()) + ")");
    if (p.frames.empty()) return 1;
    const double t0 = p.frames.front().ts, t1 = p.frames.back().ts + p.frames.back().dur;
    size_t cpu_zones = 0, outside = 0;
    for (const auto& [key, v] : p.tracks) {
        std::string why;
        const std::string tname = key.first == 2 ? "GPU" :
            (p.thread_names.count(key.second) ? p.thread_names.at(key.second) : "thread " + std::to_string(key.second));
        if (key.first == 1) check(nests(v, why), "zones on " + tname + " nest" + (why.empty() ? "" : ": " + why));
        for (const Span& s : v) {
            if (key.first == 1) ++cpu_zones;
            // CPU zones inside the frames (they run end to end); GPU zones
            // overlapping them (the GPU runs a frame or two behind, and the first
            // may still be on the previous frame's work).
            // Another thread's zone may have started before the first frame
            // recorded (a long task): only its end must fall inside.
            const bool main_thread = p.thread_names.count(key.second) && p.thread_names.at(key.second) == "main";
            if (key.first == 1 ? ((main_thread && s.ts < t0 - 1.0) || s.ts + s.dur > t1 + 1.0)
                               : (s.ts + s.dur < t0 || s.ts > t1 + 100000.0)) ++outside;
        }
    }
    check(outside == 0, std::to_string(outside) + " zones outside the frames recorded");
    // Summary.
    std::vector<double> fms;
    for (const Span& f : p.frames) fms.push_back(f.dur / 1000.0);
    std::sort(fms.begin(), fms.end());
    auto pct = [&](double q) { return fms[std::min(fms.size() - 1, size_t(q * double(fms.size() - 1) + 0.5))]; };
    std::printf("\n%zu frames: median %.3f ms, p95 %.3f ms, max %.3f ms; %zu CPU zones on %zu threads\n",
                fms.size(), pct(0.5), pct(0.95), fms.back(), cpu_zones, p.tracks.size());
    for (int pid = 1; pid <= 2; ++pid) {
        std::map<std::string, std::pair<double, int>> tot;   // name -> (us, calls)
        for (const auto& [key, v] : p.tracks)
            if (key.first == pid)
                for (const Span& s : v) { auto& t = tot[s.name]; t.first += s.dur; ++t.second; }
        std::vector<std::pair<std::string, std::pair<double, int>>> rows(tot.begin(), tot.end());
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.first > b.second.first; });
        std::printf("%s, per frame (all threads):\n", pid == 1 ? "CPU zones" : "GPU zones");
        for (size_t i = 0; i < rows.size() && i < 15; ++i)
            std::printf("  %-28s %9.3f ms  x%.1f\n", rows[i].first.c_str(), rows[i].second.first / 1000.0 / double(fms.size()),
                        double(rows[i].second.second) / double(fms.size()));
    }
    // Coverage: the main thread across the frames; each GPU track from its
    // first zone to its last (gaps there: GPU work not in a zone, or idle).
    for (const auto& [key, v] : p.tracks) {
        if (v.empty()) continue;
        if (key.first == 1 && p.thread_names.count(key.second) && p.thread_names.at(key.second) == "main")
            print_gaps(coverage(v, t0, t1), double(fms.size()), "main thread");
        if (key.first == 2) {
            double g0 = 1e300, g1 = -1e300;
            for (const Span& sp : v) { g0 = std::min(g0, sp.ts); g1 = std::max(g1, sp.ts + sp.dur); }
            print_gaps(coverage(v, g0, g1), double(fms.size()), ("GPU track " + std::to_string(key.second)).c_str());
        }
    }
    {
        std::vector<Span> all;
        for (const auto& [key, v] : p.tracks)
            if (key.first == 2) all.insert(all.end(), v.begin(), v.end());
        if (!all.empty()) {
            double g0 = 1e300, g1 = -1e300;
            for (const Span& sp : all) { g0 = std::min(g0, sp.ts); g1 = std::max(g1, sp.ts + sp.dur); }
            print_gaps(coverage(all, g0, g1), double(fms.size()), "GPU, all tracks");
        }
    }
    for (const auto& [name, v] : p.counters) {
        double lo = v[0], hi = v[0], sum = 0;
        for (double x : v) { lo = std::min(lo, x); hi = std::max(hi, x); sum += x; }
        std::printf("counter %-24s mean %.4g  min %.4g  max %.4g\n", name.c_str(), sum / double(v.size()), lo, hi);
    }
    std::printf("%zu instants (warnings, errors, events)\n", p.instants.size());
    for (size_t i = 0; i < p.instants.size() && i < 5; ++i)
        std::printf("  %s: %.150s\n", p.instants[i].first.c_str(), p.instants[i].second.c_str());
    if (!p.other.is_null()) std::printf("otherData %s\n", p.other.dump().c_str());
    {
        gws::trace::Capture cap;
        std::string err;
        check(gws::trace::load(path, cap, &err), "the capture reader reads it" + (err.empty() ? "" : ": " + err));
        const gws::trace::Summary sum = gws::trace::summarize(cap);
        std::printf("\nissues:\n%s", gws::trace::format_issues(sum).c_str());
    }
    std::printf("\ntrace_check: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

static char* g_leak = nullptr;
static bool  g_aligned_ok = false;

static const gws::mem::ZoneMem* find_zone(const std::vector<gws::mem::ZoneMem>& zs, const char* name) {
    for (const auto& z : zs) if (std::string(z.zone) == name) return &z;
    return nullptr;
}

static int compare_files(const std::string& a, const std::string& b) {
    gws::trace::Capture ca, cb;
    std::string err;
    if (!gws::trace::load(a, ca, &err)) { std::printf("trace_check: %s\n", err.c_str()); return 1; }
    if (!gws::trace::load(b, cb, &err)) { std::printf("trace_check: %s\n", err.c_str()); return 1; }
    std::printf("A %s\nB %s\n\n%s", a.c_str(), b.c_str(), gws::trace::format_comparison(gws::trace::compare(ca, cb)).c_str());
    return 0;
}

// Captures (T5) built by hand: what the summary and the comparison must find.
static void synthetic_captures() {
    using namespace gws::trace;
    auto make = [](double stall_ms, double work_ms, double heap_growth_mb) {
        Capture c;
        CapTrack mt;
        mt.name = "main";
        double t = 0.0;
        for (int i = 0; i < 60; ++i) {
            const double dur = (i == 40 ? 50.0 : 10.0) * 1000.0;
            c.frames.push_back({uint64_t(i), t, dur});
            mt.zones.push_back({"update", t, work_ms * 1000.0, 0});
            mt.zones.push_back({"inner", t + 10.0, work_ms * 500.0, 1});
            if (i == 40) {
                mt.zones.push_back({"loading", t + work_ms * 1000.0 + 5.0, stall_ms * 1000.0, 0});
                mt.zones.push_back({"stall", t + work_ms * 1000.0 + 10.0, stall_ms * 900.0, 1});
            }
            auto& heap = c.counters["mem.heap_live_MB"];
            heap.push_back(100.0 + heap_growth_mb * double(i) / 59.0);
            t += dur;
        }
        mt.max_depth = 1;
        c.tracks.push_back(mt);
        c.instants.push_back({500.0, 2, "boom", "log"});
        c.instants.push_back({900.0, 2, "boom", "log"});
        return c;
    };
    const Capture a = make(38.0, 2.0, 0.0), b = make(38.0, 3.0, 20.0);
    const Summary sa = summarize(a);
    check(sa.frames == 60 && std::abs(sa.frame_p50 - 10.0) < 1e-9 && std::abs(sa.frame_max - 50.0) < 1e-9,
          "summary: frame median and max");
    bool spike = false, path_ok = false, err_once = false, grows = false;
    for (const Issue& i : sa.issues) {
        spike = spike || i.text.find("1 spike") != std::string::npos;
        path_ok = path_ok || (i.text.find("frame 40") != std::string::npos && i.text.find("loading 38.00 ms > stall 34.20 ms") != std::string::npos);
        err_once = err_once || i.text.find("error x2: boom") != std::string::npos;
        grows = grows || i.text.find("heap grows") != std::string::npos;
    }
    check(spike && path_ok, "the spike is found, with the zones that ran in it (" + format_issues(sa) + ")");
    check(err_once, "one error logged twice is one issue, counted");
    check(!grows, "a flat heap is not called a leak");
    const Summary sb = summarize(b);
    bool grows_b = false;
    for (const Issue& i : sb.issues) grows_b = grows_b || i.text.find("heap grows: 100.0 -> 120.0 MB") != std::string::npos;
    check(grows_b, "a heap that only grows is reported");
    // Frame verdicts (D1): one frame of each cause among 10 ms frames of
    // 6 ms work and a 4 ms wait, the GPU running 3 ms of passes in each.
    {
        Capture v;
        CapTrack mt; mt.name = "main";
        CapTrack g; g.name = "GPU queue"; g.gpu = true; g.id = 1;
        double t = 0.0;
        for (int i = 0; i < 80; ++i) {
            double work = 6.0, wait = 4.0, gpu_ms = 3.0, stall = 0.0;
            bool gpu_in_wait = false;
            if (i == 20) work = 18.0;                               // CPU work
            if (i == 30) { wait = 16.0; gpu_ms = 15.0; gpu_in_wait = true; }   // GPU work
            if (i == 40 || i == 50) wait = 16.0;                     // display / outside
            if (i == 60) stall = 60.0;                               // stall
            const double dur = (work + stall + wait) * 1000.0;
            v.frames.push_back({uint64_t(i), t, dur});
            mt.zones.push_back({"update", t, work * 1000.0, 0});
            if (i == 20) mt.zones.push_back({"physics", t + 1000.0, 12000.0, 1});
            if (stall > 0) {
                mt.zones.push_back({"load_scene", t + work * 1000.0, stall * 1000.0, 0});
                v.instants.push_back({t + work * 1000.0 + 10.0, 0, "scene: test", "event"});
            }
            const double w0 = t + (work + stall) * 1000.0;
            mt.zones.push_back({"wait_prev_frame_fence", w0, wait * 1000.0, 0});
            g.zones.push_back({i == 30 ? "shadows" : "pass", gpu_in_wait ? w0 + 500.0 : t, gpu_ms * 1000.0, 0});
            v.counters["frame.vsync"].push_back(i == 50 ? 0.0 : 1.0);
            t += dur;
        }
        v.tracks.push_back(mt);
        v.tracks.push_back(g);
        const Summary sv = summarize(v);
        auto cause_of = [&](size_t f, Cause want, const char* must) {
            for (const FrameVerdict& fv : sv.verdicts)
                if (fv.frame == f) return fv.cause == want && fv.text.find(must) != std::string::npos;
            return false;
        };
        std::string all;
        for (const FrameVerdict& fv : sv.verdicts) all += "\n  " + std::to_string(fv.frame) + ": " + fv.text;
        check(sv.verdicts.size() == 5, "verdicts: exactly the five slow frames are judged" + all);
        check(cause_of(20, Cause::CpuWork, "physics +12.00 ms"), "verdict: more main-thread work is CPU work, naming the zone that grew");
        check(cause_of(30, Cause::GpuWork, "shadows"), "verdict: a wait while the GPU ran our passes is GPU work, naming the pass");
        check(cause_of(40, Cause::Display, "vsync"), "verdict: a wait with the GPU idle and vsync on is the display");
        check(cause_of(50, Cause::Outside, "outside"), "verdict: a wait with the GPU idle and vsync off is outside the engine");
        check(cause_of(60, Cause::Stall, "load_scene") && cause_of(60, Cause::Stall, "in this frame: scene: test"),
              "verdict: one long zone is a stall, with the event in that frame");
        bool counted = false;
        for (const Issue& i : sv.issues) counted = counted || i.text.find("5 slow frames") != std::string::npos;
        check(counted, "the issues count the slow frames by cause");
    }
    {
        // Pacing: 23, 4, 23, 4 ms -- fine on average, uneven frame to frame.
        Capture p;
        CapTrack mt; mt.name = "main";
        double t = 0.0;
        for (int i = 0; i < 60; ++i) {
            const double dur = (i % 2 ? 4.0 : 23.0) * 1000.0;
            p.frames.push_back({uint64_t(i), t, dur});
            mt.zones.push_back({"update", t, 2000.0, 0});
            t += dur;
        }
        p.tracks.push_back(mt);
        const Summary sp = summarize(p);
        bool uneven = false;
        for (const Issue& i : sp.issues) uneven = uneven || i.text.find("uneven pacing") != std::string::npos;
        check(uneven && std::abs(sp.frame_jitter_ms - 19.0) < 1e-6, "uneven pacing is reported (frame to frame 19 ms)");
    }
    {
        // Frames that take turns, and what must not count as that.
        const auto turns = [](auto ms_of) {
            std::vector<double> ms;
            for (int i = 0; i < 60; ++i) ms.push_back(ms_of(i));
            return alternation(ms.data(), ms.size());
        };
        uint32_t seed = 7;
        const auto any = [&] { seed = seed * 1664525u + 1013904223u; return double(seed >> 8) / 16777216.0; };
        const Alternation t = turns([&](int i) { return (i % 2 ? 25.0 : 14.0) + any(); });
        check(t.on && std::abs(t.short_ms - 14.5) < 0.6 && std::abs(t.long_ms - 25.5) < 0.6, "14, 25, 14, 25 ms: the frames alternate");
        check(!turns([&](int) { return 17.0 + any(); }).on, "even frames do not");
        int noisy = 0;
        for (int k = 0; k < 2000; ++k) noisy += turns([&](int) { return 10.0 + 15.0 * any(); }).on ? 1 : 0;
        check(noisy == 0, "frames of any length between 10 and 25 ms do not, in 2000 tries");
        check(!turns([&](int i) { return i % 3 == 2 ? 26.7 : 13.3; }).on, "short, short, long does not");
        // In a capture, with the zone that takes turns.
        Capture p;
        CapTrack mt; mt.name = "main";
        double at = 0.0;
        for (int i = 0; i < 100; ++i) {
            const double wait = i % 2 ? 13400.0 : 100.0;
            p.frames.push_back({uint64_t(i), at, 13200.0 + wait});
            mt.zones.push_back({"wait_for_display", at, wait, 0});
            mt.zones.push_back({"update", at + wait, 13000.0, 0});
            at += 13200.0 + wait;
        }
        p.tracks.push_back(mt);
        bool named = false;
        for (const Issue& i : summarize(p).issues)
            named = named || (i.text.find("alternating frames: 13.3 ms / 26.6 ms") == 0 && i.text.find("wait_for_display +13.3 ms") != std::string::npos &&
                              i.text.find("update") == std::string::npos);
        check(named, "the issues name both lengths and the zone the long frames have more of");
        // One refresh or two, not in turn; `card`: the time is the wait for the card instead.
        const auto missed = [](bool card, bool vsync) {
            Capture m;
            CapTrack t; t.name = "main";
            double now = 0.0;
            for (int i = 0; i < 100; ++i) {
                const double wait = i % 7 == 2 || i % 7 == 4 ? 17300.0 : 4000.0 + 300.0 * (i % 3);
                m.frames.push_back({uint64_t(i), now, 9400.0 + wait});
                t.zones.push_back({card ? "wait_prev_frame_fence" : "wait_for_display", now, wait, 0});
                t.zones.push_back({"update", now + wait, 9400.0, 0});
                m.counters["frame.vsync"].push_back(vsync ? 1.0 : 0.0);
                now += 9400.0 + wait;
            }
            m.tracks.push_back(t);
            for (const Issue& i : summarize(m).issues)
                if (i.text.rfind("missed refreshes", 0) == 0) return i.text;
            return std::string();
        };
        const std::string text = missed(false, true);
        check(text.find("28 of 100 frames take two (13.7 ms / 26.7 ms)") != std::string::npos, "13, 13, 27, 13, 27 ms with vsync: missed refreshes (" + text.substr(0, 90) + ")");
        check(missed(true, true).empty() && missed(false, false).empty(), "not when they wait for the card, nor with vsync off");
    }
    const Comparison cmp = compare(a, b);
    check(!cmp.zones.empty() && cmp.zones[0].name == "update" && std::abs(cmp.zones[0].delta() - 1.0) < 1e-9 &&
              std::abs(cmp.zones[1].delta() - 0.5) < 1e-9,
          "compare: zones by how much they changed (update +1 ms, inner +0.5 ms a frame)");
}

static double number_after(const std::string& text, const char* words) {
    const size_t at = text.find(words);
    return at == std::string::npos ? -1.0 : std::strtod(text.c_str() + at + std::strlen(words), nullptr);
}

// The spike catcher (D2) on the live recorder: steady 0.5 ms frames, one of
// 12 ms in a zone of its own; one file, as many frames before as after, its
// verdict naming the zone.
static void spike_catcher_live() {
    namespace fs = std::filesystem;
    auto& prof = gws::profile::Profiler::instance();
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / "gws_trace_check_spikes";
    fs::remove_all(dir, ec);
    gws::trace::set_spike_catcher(dir.string(), true);
    auto busy = [](double ms) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(int64_t(ms * 1000.0));
        while (std::chrono::steady_clock::now() < until) {}
    };
    const size_t cap = gws::trace::capacity();
    const size_t spike_at = cap / 2 + 20;   // the ring full when it is written
    for (size_t f = 0; f < spike_at + cap / 2 + 5; ++f) {
        prof.begin_frame();
        { GWS_PROFILE_ZONE("steady"); busy(0.5); }
        if (f == spike_at) { GWS_PROFILE_ZONE("spiky"); busy(12.0); }
        prof.end_frame();

    }
    std::vector<std::string> notes;
    for (int i = 0; i < 500 && notes.empty(); ++i) {
        notes = gws::trace::take_spike_notices();
        if (notes.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    gws::trace::set_spike_catcher("", false);
    std::vector<fs::path> files;
    for (const auto& de : fs::directory_iterator(dir, ec)) files.push_back(de.path());
    check(files.size() == 1 && notes.size() == 1, "spike catcher: one spike, one file, one notice (" +
                                                  std::to_string(files.size()) + " files)");
    if (!notes.empty())
        check(notes[0].find("CPU work ") != std::string::npos && number_after(notes[0], "spiky +") >= 11.9,
              "spike catcher: the notice gives the cause and the zone (" + notes[0].substr(0, 160) + ")");
    if (files.size() == 1) {
        gws::trace::Capture c;
        const bool ok = gws::trace::load(files[0].string(), c);
        size_t at = 0;
        for (const auto& t : c.tracks)
            for (const auto& z : t.zones)
                if (std::strcmp(z.name, "spiky") == 0 && c.frame_at(z.start_us) >= 0) at = size_t(c.frame_at(z.start_us));
        check(ok && c.frames.size() == cap && at + 1 >= cap / 2 - 1 && at <= cap / 2 + 1,
              "spike catcher: the whole ring, the spike in its middle (frame " + std::to_string(at) + " of " +
                  std::to_string(c.frames.size()) + ")");
    }
    fs::remove_all(dir, ec);
}

// Every second frame long, by less than what counts as a slow frame: one file that says so.
static void alternation_live() {
    namespace fs = std::filesystem;
    auto& prof = gws::profile::Profiler::instance();
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / "gws_trace_check_turns";
    fs::remove_all(dir, ec);
    auto busy = [](double ms) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(int64_t(ms * 1000.0));
        while (std::chrono::steady_clock::now() < until) {}
    };
    // Even first, so that no earlier spike or hitch is in the last 120 frames.
    const auto frames = [&](size_t n, bool turns) {
        for (size_t f = 0; f < n; ++f) {
            prof.begin_frame();
            { GWS_PROFILE_ZONE("steady"); busy(6.0); }
            if (turns && f % 2) { GWS_PROFILE_ZONE("every_other"); busy(2.7); }
            prof.end_frame();
        }
    };
    frames(gws::trace::capacity() + 10, false);
    gws::trace::set_spike_catcher(dir.string(), true);
    frames(gws::trace::capacity() * 5 / 2, true);
    std::vector<std::string> notes;
    for (int i = 0; i < 500 && notes.empty(); ++i) {
        notes = gws::trace::take_spike_notices();
        if (notes.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    gws::trace::set_spike_catcher("", false);
    size_t named = 0;   // (a busy machine may add a real spike)
    for (const std::string& n : notes) named += n.rfind("alternating frames", 0) == 0 && n.find("every_other +") != std::string::npos ? 1 : 0;
    check(named == 1, "spike catcher: frames that take turns are one catch (" + std::to_string(named) + "), named as that" +
                                         (notes.empty() ? std::string() : " (" + notes[0].substr(0, 160) + ")"));
    fs::remove_all(dir, ec);
}

// D4: a known hot loop, in a function of its own.
__attribute__((noinline)) static double sampler_hot_loop(int n) {
    volatile double acc = 0.0;
    for (int i = 1; i < n; ++i) acc = acc + std::sqrt(double(i)) * 1.0000001;   // SAMPLER_HOT_LINE
    return acc;
}

// D4: the sampler finds that loop, down to its line, inside its zone only.
static void sampler_live() {
#if defined(_WIN32)
    check(gws::sampler::set_target_this_thread(), "sampler: this thread is its target");
    check(gws::sampler::start("hot_zone", 0.6), "sampler: a run starts");
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(700);
    while (std::chrono::steady_clock::now() < until) {
        { GWS_PROFILE_ZONE("hot_zone"); sampler_hot_loop(200000); }
        { GWS_PROFILE_ZONE("cold_zone"); sampler_hot_loop(20000); }
    }
    gws::sampler::Result r;
    bool got = false;
    for (int i = 0; i < 3000 && !(got = gws::sampler::take_result(r)); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(got, "sampler: the run finishes and is named");
    if (!got) return;
    std::printf("%s", gws::sampler::format(r, 6).c_str());
    double in_loop = 0;
    for (const auto& f : r.funcs) if (f.func.find("sampler_hot_loop") != std::string::npos) in_loop = f.total_pct;
    check(r.kept > 100 && r.kept < r.taken, "sampler: samples kept only with the zone open (" + std::to_string(r.kept) +
                                                " of " + std::to_string(r.taken) + ")");
    check(in_loop > 80.0, "sampler: over 80% of them in the hot function (" + std::to_string(in_loop) + "%)");
    bool line_ok = false;
    for (const auto& l : r.lines)
        if (l.pct > 50.0 && l.where.find("trace_check/main.cpp:") != std::string::npos) {
            // The line named must be the loop's (the one marked SAMPLER_HOT_LINE, or the loop header just above).
            std::ifstream src(l.where.substr(0, l.where.rfind(':')));
            const int want = std::atoi(l.where.c_str() + l.where.rfind(':') + 1);
            std::string text;
            for (int k = 1; std::getline(src, text) && k < want; ++k) {}
            line_ok = text.find("SAMPLER_HOT_LINE") != std::string::npos;
        }
    check(line_ok, "sampler: the hottest line is the loop's (" + (r.lines.empty() ? std::string("none") : r.lines[0].where) + ")");
#endif
}

// D5: what rises steadily for minutes is a leak; noise, a jump, a cache that
// fills and stops, memory given back now and then are not.
static void memwatch_detector() {
    namespace mw = gws::memwatch;
    auto series = [](size_t n, auto f) { std::vector<float> v(n); for (size_t i = 0; i < n; ++i) v[i] = float(f(double(i))); return v; };
    const double noise_amp = 0.4;
    auto noise = [&](double i) { return noise_amp * std::sin(i * 1.7) * std::cos(i * 0.31); };
    mw::Growth g;
    const bool leak = mw::steady_rise(series(600, [&](double i) { return 100.0 + 0.05 * i + noise(i); }), 1.0, 600.0, 0.5, 2.0, g);
    check(leak && std::fabs(g.rate_per_min - 3.0) < 0.3 && g.minutes > 9.0,
          "memwatch: a steady leak (3 MB/min) is found, at its rate (" + std::to_string(g.rate_per_min) + ")");
    check(!mw::steady_rise(series(600, [&](double i) { return 100.0 + noise(i); }), 1.0, 600.0, 0.5, 2.0, g),
          "memwatch: a flat heap with noise is not");
    check(!mw::steady_rise(series(600, [&](double i) { return 100.0 + (i > 300 ? 40.0 : 0.0) + noise(i); }), 1.0, 600.0, 0.5, 2.0, g),
          "memwatch: one jump (a scene loaded) is not");
    check(!mw::steady_rise(series(600, [&](double i) { return 100.0 + 50.0 * std::min(1.0, i / 180.0) + noise(i); }), 1.0, 600.0, 0.5, 2.0, g),
          "memwatch: a cache that fills and stops is not");
    check(!mw::steady_rise(series(600, [&](double i) { return 100.0 + 0.15 * std::fmod(i, 90.0) + 0.002 * i; }), 1.0, 600.0, 0.5, 2.0, g),
          "memwatch: memory given back now and then (a sawtooth) is not");
    check(mw::steady_rise(series(600, [&](double i) { return 1000.0 + std::floor(i / 10.0); }), 1.0, 600.0, 2.0, 10.0, g) &&
              std::fabs(g.rate_per_min - 6.0) < 0.5,
          "memwatch: a count that keeps rising (an entity every 10 s) is found (" + std::to_string(g.rate_per_min) + "/min)");
    check(!mw::steady_rise(series(15, [&](double i) { return 100.0 + 5.0 * i; }), 1.0, 600.0, 0.5, 2.0, g),
          "memwatch: too few samples are not judged");
    std::vector<float> gaps = series(600, [&](double i) { return 100.0 + 0.05 * i + noise(i); });
    for (size_t i = 0; i < 200; ++i) gaps[i] = NAN;   // the series began later (it was small)
    check(mw::steady_rise(gaps, 1.0, 600.0, 0.5, 2.0, g), "memwatch: a series that began inside the window is judged on what it has");
}

// D5: where a zone's memory is made: each allocation's call stack, and
// whether it was freed, named down to the line.
__attribute__((noinline)) static char* memwatch_leak_once() {
    char* volatile p = new char[4096];   // MEMWATCH_LEAK_LINE (volatile: not a tail call, so this frame is on the stack)
    return p;
}
__attribute__((noinline)) static void memwatch_temp_once() {
    char* volatile p = new char[1024];
    delete[] p;
}

static void memwatch_sites_live() {
#if defined(_WIN32)
    namespace mw = gws::memwatch;
    static char* leaked[4096];
    size_t nleak = 0;
    check(mw::find_alloc_sites("leaky_zone", 0.5, 1), "memwatch sites: a watch starts");
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(600);
    while (std::chrono::steady_clock::now() < until) {
        GWS_PROFILE_ZONE("leaky_zone");
        if (nleak < 4096) leaked[nleak++] = memwatch_leak_once();
        for (int i = 0; i < 4; ++i) memwatch_temp_once();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    mw::Sites r;
    bool got = false;
    for (int i = 0; i < 3000 && !(got = mw::take_alloc_sites(r)); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    check(got, "memwatch sites: the watch finishes and is named");
    if (!got) return;
    std::printf("%s\n", mw::format_sites(r, 6).c_str());
    check(r.recorded > 20, "memwatch sites: allocations recorded (" + std::to_string(r.recorded) + ")");
    bool line_ok = false, temp_ok = false;
    if (!r.sites.empty() && r.sites[0].held > 0 && r.sites[0].where.find("trace_check/main.cpp:") != std::string::npos) {
        const std::string& w = r.sites[0].where;
        std::ifstream src(w.substr(0, w.rfind(':')));
        const int want = std::atoi(w.c_str() + w.rfind(':') + 1);
        std::string text;
        for (int k = 1; std::getline(src, text) && k < want; ++k) {}
        line_ok = text.find("MEMWATCH_LEAK_LINE") != std::string::npos;
    }
    for (const auto& s : r.sites)
        if (s.func.find("memwatch_temp_once") != std::string::npos) temp_ok = s.held == 0 && s.allocs > 0;
    check(line_ok, "memwatch sites: the most held is the leaking line (" + (r.sites.empty() ? std::string("none") : r.sites[0].where) + ")");
    check(temp_ok, "memwatch sites: allocations freed again are seen as given back");
    for (size_t i = 0; i < nleak; ++i) delete[] leaked[i];
#endif
}

// D3: the zones open on a thread, read from another while they run.
static void open_zones_live() {
    std::atomic<int> stage{0};
    std::thread t([&stage] {
        gws::trace::name_thread("stuck worker");
        GWS_PROFILE_ZONE("outer_step");
        GWS_PROFILE_ZONE("inner_step");
        stage.store(1);
        while (stage.load() < 2) std::this_thread::yield();
    });
    while (stage.load() < 1) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const std::string rep = gws::profile::Profiler::instance().open_zones_report();
    stage.store(2);
    t.join();
    const size_t at = rep.find("stuck worker: outer_step ");
    check(at != std::string::npos && rep.find(" > inner_step ", at) != std::string::npos,
          "open zones: a thread's open steps by name, outermost first (" + rep.substr(0, 200) + ")");
    double ms = 0;
    if (at != std::string::npos) std::sscanf(rep.c_str() + at + std::strlen("stuck worker: outer_step "), "%lf", &ms);
    check(ms >= 25.0 && ms < 5000.0, "open zones: with how long each has been open (" + std::to_string(ms) + " ms)");
    check(gws::profile::Profiler::instance().open_zones_report().find("stuck worker") == std::string::npos,
          "open zones: a thread with nothing open is left out");
}

// What the Performance window shows: what a zone costs itself, and numbers that stand still.
static void costs_to_read() {
    using namespace gws::profile;
    auto& prof = Profiler::instance();
    const auto wait = [](uint64_t ns) { for (const uint64_t to = now_ns() + ns; now_ns() < to;) {} };
    prof.end_frame();
    prof.begin_frame();
    {
        GWS_PROFILE_ZONE("read.whole");
        wait(400000);
        { GWS_PROFILE_ZONE("read.part"); wait(1000000); { GWS_PROFILE_ZONE("read.piece"); wait(300000); } }
        { GWS_PROFILE_ZONE("read.part"); wait(200000); }
        std::thread([&] { GWS_PROFILE_ZONE("read.part"); wait(500000); }).join();
    }
    prof.end_frame();
    const auto& all = prof.last_frame();
    const auto of = [&](const char* tag) { const auto it = all.find(tag); return it != all.end() ? it->second : Profiler::TagStat{}; };
    const auto whole = of("read.whole"), part = of("read.part"), piece = of("read.piece");
    check(whole.own_ns == whole.main_ns - part.main_ns && part.own_ns == part.main_ns - piece.main_ns && piece.own_ns == piece.main_ns,
          "a zone's own time is without the zones inside it");
    check(part.calls == 3 && part.total_ns >= part.main_ns + 500000, "what another thread did is not the main thread's");
    check(!whole.under && part.under == std::string("read.whole") && piece.under == std::string("read.part"), "and each knows what it is a part of");

    CalmTimes calm;
    const auto names = [&] { std::string s; for (const auto& r : calm.rows()) s += std::string(static_cast<size_t>(r.depth), '>') + r.name + " "; return s; };
    int new_numbers = 0;
    double now = 0.0;
    // Sixty frames a second: b takes a little longer than a in every second half second, and both change all the time.
    const auto second = [&](double a, double b, int frames) {
        for (int i = 0; i < frames; ++i, now += 1.0 / 60.0) {
            const double shake = i % 2 ? 0.5 : -0.5;
            calm.add("a", "all", a + shake, a + shake, 1);
            calm.add("b", "all", b - shake, b - shake, 1);
            calm.add("all", nullptr, a + b, 0.0, 1);
            if (i % 30 == 0) calm.add("seldom", nullptr, 3.0, 3.0, 1);
            new_numbers += calm.end_frame(i == 7 ? 40.0 : 16.0, now);
        }
    };
    second(2.0, 1.9, 61);
    const std::string first = names();
    const double a_was = calm.rows().size() > 1 ? calm.rows()[1].ms : 0.0;
    check(new_numbers == 3 && first == "all >a >b seldom " && std::abs(a_was - 2.0) < 0.05,
          "numbers for the eye: averages, twice a second (" + std::to_string(new_numbers) + ": " + first + std::to_string(a_was) + ")");
    second(2.0, 2.1, 60);
    check(names() == first, "two that cost about the same do not change places");
    second(2.0, 4.0, 60);
    check(names() == "all >b >a seldom ", "one that costs clearly more goes up");
    calm.hold = true;
    second(9.0, 1.0, 60);
    check(names() == "all >b >a seldom " && calm.rows()[1].ms < 5.0, "held, nothing changes");
    {
        gws::profile::CalmTimes c;
        double t = 0.0;
        const auto half_second = [&](double frame, double one) {
            for (int i = 0; i < 50; ++i) { t += 0.011; c.add("draw", nullptr, 1.0, 1.0, 1.0); c.end_frame(i == 20 ? one : frame, t); }
        };
        half_second(10.0, 10.0);
        half_second(10.0, 400.0);
        half_second(11.0, 11.0);
        check(c.usual_ms() == 10.0, "a long frame, and one a little longer, leave the bars as they are");
        half_second(20.0, 20.0);
        half_second(20.0, 20.0);
        check(c.usual_ms() == 20.0, "twice as long is another scale");
    }
}

int main(int argc, char** argv) {
    if (argc > 3 && std::string(argv[1]) == "--compare") return compare_files(argv[2], argv[3]);
    if (argc > 1) return summarise(argv[1]);

    std::printf("trace_check (synthetic)\n");
    gws::trace::init_from_env();          // the log sink, the zone cost
    gws::trace::set_enabled(true);
    auto& prof = gws::profile::Profiler::instance();
    constexpr int kFrames = 12;
    std::map<std::string, uint64_t> last_frame_ns;   // the profiler's totals for the last frame
    // GPU memory (gpumem.h, as the renderer feeds it): a device-local heap and
    // a host one; the driver's usage known from frame 9.
    constexpr uint64_t kMiB = 1024ull * 1024ull;
    gws::gpumem::Heap heaps[2];
    heaps[0].size = 8192 * kMiB; heaps[0].device_local = true;
    heaps[1].size = 16384 * kMiB;
    gws::gpumem::set_heaps(heaps, 2);
    gws::gpumem::set_vma(10 * kMiB, 32 * kMiB);
    // Jobs (T4): three workers besides this thread, named; each job runs in a
    // zone named after the one it was made in.
    auto& js = gws::jobs::JobSystem::instance();
    js.init(4);
    // A task-like worker: one zone held open from frame 1 to frame 8, closing
    // while the main thread ends frames (its buffer is taken under its lock).
    std::atomic<int> long_stage{0};
    std::thread long_worker([&long_stage] {
        gws::trace::name_thread("long worker");
        while (long_stage.load() < 1) std::this_thread::yield();
        GWS_PROFILE_ZONE("long_task");
        while (long_stage.load() < 2) std::this_thread::yield();
    });
    for (int f = 0; f < kFrames; ++f) {
        prof.begin_frame();
        if (f == 1) long_stage.store(1);
        if (f == 8) long_stage.store(2);
        {
            GWS_PROFILE_ZONE("jobs_test");
            js.parallel_for(0, 256, [](size_t b, size_t e) {
                volatile double x = 0;
                for (size_t i = b * 200; i < e * 200; ++i) x = x + std::sqrt(double(i));
            });
        }
        // Commands: 5+f draws, 2 dispatches, a 4 KiB copy, 3 barriers of 7 items.
        for (int i = 0; i < 5 + f; ++i) gws::gpumem::bump(gws::gpumem::g_cmd.draws);
        gws::gpumem::bump(gws::gpumem::g_cmd.dispatches, 2);
        gws::gpumem::bump(gws::gpumem::g_cmd.copies);
        gws::gpumem::bump(gws::gpumem::g_cmd.copy_bytes, 4096);
        gws::gpumem::bump(gws::gpumem::g_cmd.barriers, 3);
        gws::gpumem::bump(gws::gpumem::g_cmd.barrier_items, 7);
        // Device memory: 64 MiB kept from frame 2 (site_a), 4 MiB on the host
        // heap made in frame 2 and freed in 5 (site_b), 1 MiB made in 7 and
        // freed in 8 (site_a again).
        // The 64 MiB are a block of VMA: 20 of them hold corners, 6 the ground's; 2 more were
        // taken and given back.
        if (f == 2) {
            using gws::gpumem::Kind;
            gws::gpumem::on_alloc(0x1000, 64 * kMiB, 0, "gpu/site_a.cpp:10", Kind::Count);
            {
                const gws::gpumem::SiteScope place("gpu/site_c.cpp:30");
                gws::gpumem::on_part(Kind::Vertices, 20 * kMiB, true, true, gws::gpumem::scoped_site());
            }
            const gws::gpumem::KindScope ground(Kind::Terrain);
            { const gws::gpumem::KindScope inner(Kind::Textures);
              gws::gpumem::on_part(gws::gpumem::scoped_kind(), 2 * kMiB, true, true);
              gws::gpumem::on_part(gws::gpumem::scoped_kind(), 2 * kMiB, true, false); }
            gws::gpumem::on_part(gws::gpumem::scoped_kind(), 6 * kMiB, true, true);
            gws::gpumem::on_alloc(0x2000, 4 * kMiB, 1, "gpu/site_b.cpp:20");
        }
        if (f == 5) gws::gpumem::on_free(0x2000);
        if (f == 7) gws::gpumem::on_alloc(0x3000, 1 * kMiB, 0, "gpu/site_a.cpp:10");
        if (f == 8) gws::gpumem::on_free(0x3000);
        if (f == 9) {
            heaps[0].usage = 100 * kMiB; heaps[0].budget = 6000 * kMiB;
            gws::gpumem::set_heaps(heaps, 2);
        }
        const uint64_t fb = gws::profile::now_ns();
        {
            GWS_PROFILE_ZONE("outer");
            for (int k = 0; k < 2; ++k) {
                GWS_PROFILE_ZONE("inner");
                volatile double x = 0; for (int i = 0; i < 20000; ++i) x = x + std::sqrt(double(i));
            }
            std::thread worker([] {
                gws::trace::name_thread("test worker");
                GWS_PROFILE_ZONE("work");
                volatile double x = 0; for (int i = 0; i < 30000; ++i) x = x + std::sqrt(double(i));
            });
            worker.join();
        }
        // Memory: 1000 small blocks made and freed each frame; a 1 MiB block
        // kept (a leak) in frame 3; a block made on a worker and freed here
        // in frame 4; an over-aligned one in frame 6.
        {
            GWS_PROFILE_ZONE("churn");
            for (int i = 0; i < 1000; ++i) { int* q = new int[16]; q[0] = i; delete[] q; }
        }
        if (f == 3) { GWS_PROFILE_ZONE("leak_test"); g_leak = new char[1 << 20]; g_leak[0] = 1; }
        if (f == 4) {
            char* made = nullptr;
            std::thread t([&made] { GWS_PROFILE_ZONE("xthread"); made = new char[4096]; });
            t.join();
            delete[] made;
        }
        if (f == 6) {
            struct alignas(128) Wide { char c[200]; };
            GWS_PROFILE_ZONE("aligned");
            Wide* w = new Wide;
            g_aligned_ok = (reinterpret_cast<uintptr_t>(w) % 128) == 0;
            delete w;
        }
        gws::trace::counter("test.draws", double(f * 10));
        gws::trace::add_counter("test.bytes", 100.0);
        gws::trace::add_counter("test.bytes", 28.0);
        if (f == 5) spdlog::warn("test warning frame {}", f);
        // A GPU frame inside this one.
        const uint64_t now = gws::profile::now_ns();
        // Its pipeline statistics (GWS_GPU_STATS): statistic k is (k + 1) * 100 + f.
        gws::trace::GpuEvent gp{"GpuPass", fb + (now - fb) / 4, fb + (now - fb) / 2};
        gp.has_stats = true;
        for (int k = 0; k < gws::trace::kGpuStatCount; ++k) gp.stats[k] = uint64_t((k + 1) * 100 + f);
        gws::trace::gpu_frame({gp}, true);
        prof.end_frame();
        if (f == kFrames - 1)
            for (const auto& [tag, s] : prof.last_frame()) last_frame_ns[tag] = s.total_ns;
    }
    // ---- memory for one frame (frame_allocator.h) ----
    {
        gws::memory::FrameAllocator frames(64u * 1024u, 12);
        check(frames.total_reserved() == 0, "twelve workers' room for a frame takes nothing until it is used");
        const auto fill = [&](size_t bytes, int value) {
            auto* p = frames.alloc_array<unsigned char>(bytes);
            if (p) std::fill(p, p + bytes, static_cast<unsigned char>(value));
            return p;
        };
        const auto whole = [](const unsigned char* p, size_t bytes, int value) {
            return p && std::all_of(p, p + bytes, [&](unsigned char c) { return c == value; });
        };
        frames.begin_frame();
        unsigned char* small = fill(1000, 1);
        unsigned char* large = fill(5u << 20, 2);      // far more than there is: the first must stay where it is
        unsigned char* more  = fill(40000, 3);
        check(whole(small, 1000, 1) && whole(large, 5u << 20, 2) && whole(more, 40000, 3), "a frame that needs more than there is gets it");
        frames.begin_frame();
        fill(1000, 4);
        check(whole(large, 5u << 20, 2) && whole(small, 1000, 1), "and it is still there in the frame after");
        for (int f = 0; f < 6; ++f) {
            frames.begin_frame();
            fill(1000, 5); fill(5u << 20, 6); fill(40000, 7);
        }
        const size_t settled = frames.total_reserved();
        for (int f = 0; f < 20; ++f) {
            frames.begin_frame();
            fill(1000, 5); fill(5u << 20, 6); fill(40000, 7);
        }
        check(frames.total_reserved() == settled && settled < 40u << 20, "the same frame again and again takes no more: " + std::to_string(settled >> 20) + " MB");
        auto* aligned = static_cast<char*>(frames.allocate(100, 256));
        check(aligned && reinterpret_cast<uintptr_t>(aligned) % 256 == 0, "and room asked for at an even address is at one");
    }
    // ---- memory (memtrack.h) ----
    {
        check(gws::mem::active(), "the memory hook is linked in and counting");
        const auto zs = gws::mem::zones();
        const auto* leak = find_zone(zs, "leak_test");
        check(leak && leak->live_bytes == (1 << 20) && leak->live_count == 1,
              "a kept 1 MiB block is charged to its zone: " +
              (leak ? std::to_string(leak->live_bytes) + " B x" + std::to_string(leak->live_count) : std::string("none")));
        const auto* churn = find_zone(zs, "churn");
        check(churn && churn->frame_allocs == 1000 && churn->frame_frees == 1000 && churn->live_bytes == 0,
              "1000 blocks made and freed in a frame: " +
              (churn ? std::to_string(churn->frame_allocs) + " / " + std::to_string(churn->frame_frees) +
                       ", live " + std::to_string(churn->live_bytes) : std::string("none")));
        const auto* xt = find_zone(zs, "xthread");
        check(xt && xt->total_allocs == 1 && xt->live_bytes == 0, "a block freed on another thread goes back to its zone");
        const auto* al = find_zone(zs, "aligned");
        check(g_aligned_ok && al && al->total_allocs == 1 && al->live_bytes == 0, "an over-aligned type: aligned, counted, freed");
        uint64_t priv = 0, ws = 0;
        gws::mem::process_memory(priv, ws);
        const gws::mem::FrameMem m = gws::mem::last_frame();
        check(priv > 0 && int64_t(priv) >= m.live_bytes,
              "the process's private bytes (" + std::to_string(priv / 1024) + " KB) hold the tracked heap (" +
              std::to_string(m.live_bytes / 1024) + " KB)");
        // What the hook costs: 64-byte blocks through new/delete against malloc/free.
        constexpr int kN = 200000;
        volatile char sink = 0;
        uint64_t t0 = gws::profile::now_ns();
        for (int i = 0; i < kN; ++i) { char* q = new char[64]; q[0] = char(i); sink = sink + q[0]; delete[] q; }
        uint64_t t1 = gws::profile::now_ns();
        for (int i = 0; i < kN; ++i) { char* q = static_cast<char*>(std::malloc(64)); q[0] = char(i); sink = sink + q[0]; std::free(q); }
        uint64_t t2 = gws::profile::now_ns();
        const double hook = double(t1 - t0) / kN, plain = double(t2 - t1) / kN;
        char b[160];
        std::snprintf(b, sizeof b, "new+delete through the hook %.1f ns, malloc+free %.1f ns: +%.1f ns a pair", hook, plain,
                      hook - plain);
        check(hook - plain < 300.0, b);
    }
    const std::string path = (std::filesystem::temp_directory_path() / "gws_trace_check.json").string();
    check(gws::trace::write(path), "the ring is written to " + path);
    {   // A GPU pass's pipeline statistics: in the file, read back, in the live capture, averaged in the summary.
        auto stats_ok = [&](const gws::trace::Capture& cap) {
            size_t n = 0; bool values = true;
            for (const auto& t : cap.tracks)
                for (const auto& z : t.zones)
                    if (t.gpu && std::string(z.name) == "GpuPass") {
                        if (z.stats < 0 || size_t(z.stats) >= cap.gpu_stats.size()) { values = false; continue; }
                        const auto& st = cap.gpu_stats[size_t(z.stats)];
                        const uint64_t f = st[0] - 100;
                        for (int k = 0; k < gws::trace::kGpuStatCount; ++k) values = values && st[size_t(k)] == uint64_t((k + 1) * 100) + f;
                        ++n;
                    }
            const gws::trace::Summary sm = gws::trace::summarize(cap);
            bool mean = false;
            for (const auto& z : sm.zones)
                if (z.gpu && z.name == "GpuPass")   // frames 0..kFrames-1: the mean of f is (kFrames - 1) / 2
                    mean = z.has_stats && std::abs(z.stats_per_frame[5] - (600.0 + (kFrames - 1) / 2.0)) < 1e-6;
            return n == size_t(kFrames) && values && mean;
        };
        gws::trace::Capture from_file;
        check(gws::trace::load(path, from_file) && stats_ok(from_file),
              "a GPU pass's statistics are written, read back and averaged per frame");
        check(stats_ok(gws::trace::snapshot()), "and the live capture carries them the same");
    }
    check(gws::trace::zone_cost_ns() > 0.0 && gws::trace::zone_cost_ns() < 1000.0,
          "one empty zone costs " + std::to_string(gws::trace::zone_cost_ns()) + " ns");

    const Parsed p = parse(path);
    check(p.ok, "the file parses as a Chrome trace");
    check(p.frames.size() == size_t(kFrames), "every frame is there (" + std::to_string(p.frames.size()) + ")");
    size_t main_zones = 0, worker_zones = 0, gpu_zones = 0;
    bool nest_ok = true;
    for (const auto& [key, v] : p.tracks) {
        std::string why;
        if (key.first == 1 && !nests(v, why)) { nest_ok = false; std::printf("    %s\n", why.c_str()); }
        for (const Span& s : v) {
            if (s.name == "outer" || s.name == "inner") ++main_zones;
            if (s.name == "work") ++worker_zones;
            if (key.first == 2) ++gpu_zones;
        }
    }
    check(nest_ok, "zones nest on every thread");
    check(main_zones == size_t(kFrames * 3), "the main thread's zones, all " + std::to_string(main_zones));
    check(worker_zones == size_t(kFrames), "the worker threads' zones, all " + std::to_string(worker_zones));
    bool named = false;
    for (const auto& [tid, n] : p.thread_names) named = named || n == "test worker";
    check(named, "a thread's name reaches the trace");
    check(gpu_zones == size_t(kFrames), "the GPU zones, all " + std::to_string(gpu_zones));
    // GPU zones inside their frames.
    bool gpu_inside = true;
    for (const auto& [key, v] : p.tracks)
        if (key.first == 2)
            for (const Span& s : v) {
                bool in = false;
                for (const Span& f : p.frames) in = in || (s.ts >= f.ts - 0.002 && s.ts + s.dur <= f.ts + f.dur + 0.002);
                gpu_inside = gpu_inside && in;
            }
    check(gpu_inside, "each GPU zone sits inside its frame");
    check(p.counters.count("test.draws") && p.counters.at("test.draws").size() == size_t(kFrames) &&
              p.counters.at("test.draws").back() == double((kFrames - 1) * 10),
          "a counter, once per frame, last value kept");
    check(p.counters.count("test.bytes") && p.counters.at("test.bytes").back() == 128.0, "add_counter sums within a frame");
    check(p.counters.count("frame_ms") && p.counters.at("frame_ms").size() == size_t(kFrames), "frame_ms each frame");
    check(p.counters.count("mem.heap_live_MB") && p.counters.count("mem.allocs") && p.counters.count("proc.private_MB") &&
              p.counters.count("mem.alloc_KB_by_zone"),
          "memory counters in the trace (heap, allocations, the process, by zone)");
    {
        bool churn_seen = false;
        for (double a : p.counters.count("mem.allocs") ? p.counters.at("mem.allocs") : std::vector<double>{})
            churn_seen = churn_seen || a >= 1000.0;   // the 1000 churn blocks, and the frame's own
        check(churn_seen, "the per-frame allocation count sees the churn");
    }
    // ---- GPU memory and commands (gpumem.h) ----
    {
        const gws::gpumem::FrameGpu g = gws::gpumem::last_frame();
        check(gws::gpumem::active() && g.live_bytes == int64_t(64 * kMiB) && g.live_count == 1 &&
                  g.live_device_local == int64_t(64 * kMiB),
              "GPU memory: 64 MiB in 1 allocation live, on the device-local heap (" +
                  std::to_string(g.live_bytes / int64_t(kMiB)) + " MiB x" + std::to_string(g.live_count) + ")");
        {
            using gws::gpumem::Kind;
            int64_t sum = g.unused.bytes();
            for (const auto& k : g.kinds) sum += k.bytes();
            const auto of = [&g](Kind k) { return g.kinds[size_t(k)].card / int64_t(kMiB); };
            check(sum == g.live_bytes && of(Kind::Vertices) == 20 && of(Kind::Terrain) == 6 && of(Kind::Textures) == 0 &&
                      g.unused.card == int64_t(38 * kMiB) && gws::gpumem::scoped_kind() == Kind::Count,
                  "GPU memory by what it is for, and all of it together is what is live");
            const std::string kinds = gws::gpumem::kinds_report();
            check(kinds.starts_with("vertices 20.0 MB | terrain 6.0 MB | unused in VMA's blocks 38.0 MB") &&
                      kinds.find("driver: 100 of a budget of 6000 MB") != std::string::npos,
                  "the line at close says it, the largest first, and the driver's own count: " + kinds);
            const auto in = [&p](const char* name) { return p.counters.count(name) ? p.counters.at(name).back() : -1.0; };
            check(in("gpu.kind.vertices_MB") == 20.0 && in("gpu.kind.terrain_MB") == 6.0 && in("gpu.kind.unused_MB") == 38.0,
                  "and the trace has a counter for each");
        }
        const auto ss = gws::gpumem::sites();
        const gws::gpumem::SiteMem* a = nullptr;
        const gws::gpumem::SiteMem* b = nullptr;
        const gws::gpumem::SiteMem* c = nullptr;
        for (const auto& m : ss) {
            if (std::string(m.site) == "gpu/site_a.cpp:10") a = &m;
            if (std::string(m.site) == "gpu/site_b.cpp:20") b = &m;
            if (std::string(m.site) == "gpu/site_c.cpp:30") c = &m;
        }
        check(a && a->live_bytes == int64_t(64 * kMiB) && a->live_count == 1 && a->allocs == 2 && b &&
                  b->live_bytes == 0 && b->live_count == 0 && b->allocs == 1,
              "GPU memory by the file:line that allocated it (kept, freed, made again)");
        check(c && c->part && c->live_bytes == int64_t(20 * kMiB) && c->live_count == 1 && !a->part && !gws::gpumem::scoped_site(),
              "a part of a shared block is listed under who asked for it");
        check(g.budget_known && g.untracked == int64_t(36 * kMiB),
              "not seen here = the driver's usage less what is tracked on its heaps (" +
                  std::to_string(g.untracked / int64_t(kMiB)) + " MiB)");
        check(g.cmd.draws == uint64_t(5 + kFrames - 1) && g.cmd.dispatches == 2 && g.cmd.copy_bytes == 4096 &&
                  g.cmd.barriers == 3 && g.cmd.barrier_items == 7,
              "the last frame's commands, counted and rolled each frame");
        const std::string rep = gws::gpumem::live_report();
        check(rep.find("site_a.cpp:10 64.00 MB x1") != std::string::npos && rep.find("site_b") == std::string::npos,
              "the GPU leak list names what is still live: " + rep);
        check(rep.starts_with("64.00 MB in 1 allocations") && rep.find("site_c.cpp:30 20.00 MB x1") != std::string::npos,
              "and what lies in a shared block, which is not added twice");
        bool draws_ok = p.counters.count("cmd.draws") && p.counters.at("cmd.draws").size() == size_t(kFrames);
        if (draws_ok)
            for (int f = 0; f < kFrames; ++f) draws_ok = draws_ok && p.counters.at("cmd.draws")[f] == double(5 + f);
        check(draws_ok, "cmd.draws in the trace, frame by frame");
        check(p.counters.count("gpu.mem_live_MB") && p.counters.at("gpu.mem_live_MB").back() == 64.0 &&
                  p.counters.count("gpu.untracked_MB") && p.counters.at("gpu.untracked_MB").back() == 36.0 &&
                  p.counters.count("gpu.vma_used_MB") && p.counters.count("cmd.copy_KB") &&
                  p.counters.at("cmd.copy_KB").back() == 4.0,
              "GPU memory counters in the trace (live, not seen, VMA, copies)");
    }
    // ---- coverage at the choke points (T4) ----
    {
        size_t on_workers = 0;
        bool worker_named = false;
        for (const auto& [key, v] : p.tracks) {
            if (key.first != 1 || !p.thread_names.count(key.second)) continue;
            const std::string& tn = p.thread_names.at(key.second);
            if (tn.rfind("job worker ", 0) != 0) continue;
            worker_named = true;
            for (const Span& s : v) on_workers += s.name == "jobs_test";
        }
        check(worker_named && on_workers > 0,
              "job workers are named, and their jobs carry the zone they were made in (" +
                  std::to_string(on_workers) + " on workers)");
        const char* a = gws::profile::intern("task: x");
        const char* b = gws::profile::intern(std::string("task: ") + "x");
        check(a == b && std::string(a) == "task: x", "an interned zone name is one stored copy");
    }
    js.shutdown();
    long_worker.join();
    {
        size_t n = 0;
        double dur = 0, longest_frame = 0;
        for (const auto& [key, v] : p.tracks)
            for (const Span& s : v)
                if (s.name == "long_task") { ++n; dur = s.dur; }
        for (const Span& f : p.frames) longest_frame = std::max(longest_frame, f.dur);
        check(n == 1 && dur > longest_frame,
              "a zone held open across frames on another thread: recorded once, frames not stretched (" +
                  std::to_string(dur / 1000.0) + " ms against a longest frame of " +
                  std::to_string(longest_frame / 1000.0) + " ms)");
    }
    bool warned = false;
    for (const auto& [n, m] : p.instants) warned = warned || (n == "warning" && m.find("test warning frame 5") != std::string::npos);
    check(warned, "a logged warning is an instant in the trace");
    // The last frame's totals: the trace against the profiler.
    const Span& lf = p.frames.back();
    std::map<std::string, double> traced;
    for (const auto& [key, v] : p.tracks)
        if (key.first == 1)
            for (const Span& s : v)
                if (s.ts >= lf.ts - 0.002 && s.ts + s.dur <= lf.ts + lf.dur + 0.002) traced[s.name] += s.dur;
    bool totals = !last_frame_ns.empty();
    for (const auto& [tag, ns] : last_frame_ns) {
        const double us = double(ns) / 1000.0;
        const double diff = std::abs(traced[tag] - us);
        if (diff > 0.01) { totals = false; std::printf("    %s: trace %.3f us, profiler %.3f us\n", tag.c_str(), traced[tag], us); }
    }
    check(totals, "per-zone totals of the last frame match the profiler's (within 10 ns)");
    // ---- captures (T5): the ring copied out, and the file read back, agree ----
    {
        const gws::trace::Capture live = gws::trace::snapshot();
        gws::trace::Capture back;
        std::string err;
        const bool loaded = gws::trace::load(path, back, &err);
        check(loaded, "the written trace reads back as a capture" + (err.empty() ? "" : ": " + err));
        size_t zl = 0, zb = 0;
        for (const auto& t : live.tracks) zl += t.zones.size();
        for (const auto& t : back.tracks) zb += t.zones.size();
        check(live.frames.size() == size_t(kFrames) && back.frames.size() == live.frames.size() && zl == zb &&
                  live.tracks.size() == back.tracks.size() && !live.tracks.empty() && live.tracks[0].name == "main",
              "snapshot and file: the same frames, tracks and zones (" + std::to_string(zl) + " / " + std::to_string(zb) + ")");
        bool depth_ok = true;
        for (size_t i = 0; i < live.tracks.size() && i < back.tracks.size(); ++i)
            if (!live.tracks[i].gpu) depth_ok = depth_ok && live.tracks[i].max_depth == back.tracks[i].max_depth;
        check(depth_ok, "nesting read back from the times matches the profiler's depth");
        const gws::trace::Comparison same = gws::trace::compare(live, back);
        double worst = 0;
        for (const auto& z : same.zones) worst = std::max(worst, std::abs(z.delta()));
        check(!same.zones.empty() && worst < 1e-5, "snapshot against its own file: no zone differs (worst " + std::to_string(worst) + " ms)");
        check(back.counters.count("test.draws") && back.counters.at("test.draws").back() == double((kFrames - 1) * 10) &&
                  live.counters.at("test.draws") == back.counters.at("test.draws"),
              "counters read back frame by frame");
        bool warn_issue = false;
        for (const auto& i : gws::trace::summarize(back).issues) warn_issue = warn_issue || i.text.find("test warning frame 5") != std::string::npos;
        check(warn_issue, "a logged warning is an issue in the summary");
    }
    synthetic_captures();
    spike_catcher_live();
    alternation_live();
    open_zones_live();
    sampler_live();
    memwatch_detector();
    memwatch_sites_live();
    costs_to_read();
    gws::trace::set_enabled(false);
    std::printf("\ntrace_check: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
