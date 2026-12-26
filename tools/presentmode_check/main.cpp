// ============================================================================
// presentmode_check — "vsync off" has to actually mean off.
//
// The swapchain preferred MAILBOX when vsync was off, and logged it as
// "uncapped". MAILBOX does not block the CPU and does not tear, and neither
// of those makes it uncapped: the presentation engine still releases one
// image per vertical blank, so the steady-state frame rate equals the
// display's refresh rate.
//
// The cost of that was not cosmetic. On a 75 Hz display the engine measured
// 75.1 fps with vsync on and 75.3 fps with it off — 13.33 ms either way,
// which is 1/75 s exactly — while doing 2.6 ms of GPU work. In that regime
// no optimization that brings a frame under the refresh interval can show up
// in the frame rate at all, which is what happened to a real 0.75 ms saving
// in the AO denoise: correct, measurable in the GPU breakdown, and invisible
// in fps.
//
// So the rule asserted here is about CAPPING, not about naming a mode: with
// vsync off, pick a mode that does not cap, whenever one is available.
//
// And with vsync on, how the frames are started (frame_pacing.h): a loop, a
// card and a screen that shows one image per refresh, run against the rule the
// editor uses. Work that does not quite fit into two refreshes once made every
// second frame twice as long.
// ============================================================================
#include "frame_pacing.h"
#include "input_delay.h"
#include "present_mode_choice.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

using namespace gws::renderer::gpu;

namespace {

int g_pass = 0, g_fail = 0;

void check(bool ok, const char* what) {
    if (ok) { ++g_pass; std::printf("  OK   %s\n", what); }
    else    { ++g_fail; std::printf("  FAIL %s\n", what); }
}

const char* name_of(PresentModeChoice m) {
    switch (m) {
        case PresentModeChoice::Fifo:      return "FIFO";
        case PresentModeChoice::Mailbox:   return "MAILBOX";
        case PresentModeChoice::Immediate: return "IMMEDIATE";
    }
    return "?";
}

// ---- Frames on their way to a screen ---------------------------------------

constexpr double kRefresh = 1000.0 / 75.0;

struct Run {
    double   mean = 0.0;        // ms from the start of a frame to the start of the next
    double   step = 0.0;        // by how much that differs from one frame to the next, on average
    double   every_other = 0.0; // the part of the frames that take 1.6 times as long as the one before, or the one after
    double   late = 0.0;        // the part of the frames that take two refreshes
    int      changes = 0;       // how often the rule changed its mind
    uint32_t behind = 0;        // what it said last
    double   delay = 0.0;       // ms from an input to the picture that shows it, on average
    double   measured = 0.0;    // the same as InputDelay says, which only sees the loop
};

/// Two frames in flight, as in the editor: the waits for the screen and for the card to finish
/// the frame before last, the input, a part of the work, a free image, the rest. `wait_for`: which present a frame
/// waits for at its start (FramePacer::behind). The work varies by `noise` of itself.
/// `card`: from its first pass to the end of its last.
Run run(double cpu, double card, uint32_t images, const std::function<uint32_t(double, double)>& wait_for, double noise = 0.06, int frames = 1000, bool input_first = false) {
    uint32_t seed = 12345;
    const auto vary = [&](double v, double unrest) {
        seed = seed * 1664525u + 1013904223u;
        return v * (1.0 + unrest * (static_cast<double>(seed >> 8) / 8388608.0 - 1.0));
    };
    std::vector<double> start, done, shown, read;
    Run    r;
    gws::renderer::gpu::InputDelay delay;
    int  measured = 0;
    const auto look = [&](double at, bool at_once = false) {
        uint64_t there = 0;                 // (pictures count from 1)
        while (there < shown.size() && shown[there] <= at) ++there;
        const uint64_t before = delay.shown();
        delay.look(there, at / 1000.0, at_once);
        if (there > 200 && delay.shown() != before) { r.measured += delay.ms(); ++measured; }
    };
    double now = 0.0, worked = cpu;
    for (int k = 0; k < frames; ++k) {
        const uint32_t behind = wait_for(worked, std::max(0.0, vary(card, noise * 0.3) - PacingRoom::kPasses));
        if (k && behind != r.behind) ++r.changes;
        r.behind = behind;
        const int first = k - 1 - static_cast<int>(behind);
        const auto read_input = [&] { read.push_back(now); delay.read(now / 1000.0); };
        if (input_first) read_input();
        if (first >= 0 && shown[static_cast<size_t>(first)] > now) { now = shown[static_cast<size_t>(first)]; look(now, true); }
        if (k >= 2) now = std::max(now, done[static_cast<size_t>(k - 2)]);
        if (!input_first) read_input();
        start.push_back(now);
        worked = vary(cpu, noise);
        now += worked * 0.4;
        const int replaced = k - static_cast<int>(images) + 1;   // its image is free once this one is on screen
        if (replaced >= 0) now = std::max(now, shown[static_cast<size_t>(replaced)]);
        look(now);
        now += worked * 0.6;
        look(now);
        delay.handed(static_cast<uint64_t>(k) + 1);
        done.push_back(std::max(now + PacingRoom::kStart, k ? done.back() : 0.0) + vary(card, noise * 0.3));
        double at = std::ceil((done.back() + PacingRoom::kScreen) / kRefresh) * kRefresh;
        if (k) at = std::max(at, shown.back() + kRefresh);
        shown.push_back(at);
    }
    for (size_t k = 200; k < shown.size(); ++k) r.delay += (shown[k] - (read[k] + read[k - 1]) * 0.5) / static_cast<double>(shown.size() - 200);
    r.measured /= std::max(1, measured);
    std::vector<double> ms;
    for (size_t k = 200; k + 1 < start.size(); ++k) ms.push_back(start[k + 1] - start[k]);
    for (size_t k = 0; k < ms.size(); ++k) {
        r.mean += ms[k] / static_cast<double>(ms.size());
        if (k) r.step += std::abs(ms[k] - ms[k - 1]) / static_cast<double>(ms.size() - 1);
        if (ms[k] > 1.5 * kRefresh) r.late += 1.0 / static_cast<double>(ms.size());
        if (k) r.every_other += (std::max(ms[k], ms[k - 1]) > 1.6 * std::min(ms[k], ms[k - 1]) ? 1.0 : 0.0) / static_cast<double>(ms.size() - 1);
    }
    return r;
}

Run paced(double cpu, double card, double noise = 0.06, int frames = 1000) {
    FramePacer pacer;
    return run(cpu, card, swapchain_images(2, 0, true), [&](double c, double g) { return pacer.behind(c, g, kRefresh); }, noise, frames);
}

void check_pacing() {
    char b[200];
    std::printf("\nvsync on, a 75 Hz screen (one refresh 13.3 ms):\n");
    {
        // The rule before, always the one before last: neither part is over 16.5 ms.
        const Run was = run(13.1, 16.5, 3, [](double, double) { return 1u; });
        std::snprintf(b, sizeof b, "(two frames at a time, 13 ms + 16.5 ms: %.1f ms a frame, %.0f%% of them long after short or short after long)", was.mean, was.every_other * 100.0);
        check(was.mean > 1.45 * kRefresh && was.every_other > 0.9, b);
        const Run now = paced(13.1, 16.5);
        // (The card needs longer than a refresh: some frames stay on screen for two, whatever is waited for.)
        std::snprintf(b, sizeof b, "the same work now: %.1f ms a frame, as long as the card takes; %.0f%% beside one of another length", now.mean, now.every_other * 100.0);
        check(now.mean < 1.03 * 16.5 && now.every_other < 0.5, b);
        // As recorded: 9.5 ms (8 to 11.2) and 13.05 ms, and 29 % of the frames took two refreshes.
        // Together that is less than two refreshes, but not with what the screen needs before one.
        const Run seen = run(9.5, 13.05, 3, [](double, double) { return 1u; }, 0.2, 4000), better = paced(9.5, 13.05, 0.2, 4000);
        std::snprintf(b, sizeof b, "(two frames at a time, 9.5 ms + 13 ms as recorded: %.0f%% of the frames take two refreshes)", seen.late * 100.0);
        check(seen.late > 0.15 && seen.late < 0.45, b);
        std::snprintf(b, sizeof b, "the same work now: %.1f%% of them, %.1f ms a frame", better.late * 100.0, better.mean);
        check(better.late < 0.02 && better.mean < 1.03 * kRefresh && better.behind == 2, b);
    }
    {
        const Run light = paced(3.5, 3.0), usual = paced(9.5, 8.5);
        check(light.behind == 1 && light.changes == 0 && light.step < 0.01 && usual.behind == 1 && usual.changes == 0 && usual.step < 0.01,
              "work that fits: the one before last is waited for, every frame is one refresh long");
        int most = 0;
        for (double card = 9.0; card < 16.0; card += 0.1) most = std::max(most, paced(12.0, card, 0.1, 4000).changes);
        std::snprintf(b, sizeof b, "work close to the limit does not go to and fro (%d change at most in 4000 frames)", most);
        check(most <= 1, b);
    }
    {
        FramePacer pacer;
        for (int k = 0; k < 100; ++k) pacer.behind(13.1, 16.5, kRefresh);
        const uint32_t heavy = pacer.behind(13.1, 16.5, kRefresh);
        for (int k = 0; k < 100; ++k) pacer.behind(9.0, 7.0, kRefresh);
        check(heavy == 2 && pacer.behind(9.0, 7.0, kRefresh) == 1, "and when the work fits again it is the one before last again");
        const uint32_t load = pacer.behind(4000.0, 7.0, kRefresh);
        check(load == 1, "one long frame changes nothing");
        FramePacer blind;
        uint32_t   says = 1;
        for (int k = 0; k < 100; ++k) says = std::max(says, blind.behind(11.0, 0.0, kRefresh));
        check(says == 1, "the card's time not known: as before");
    }
    {
        const auto one = [](double, double) { return 1u; };
        const Run now = run(3.5, 3.0, 4, one), first = run(3.5, 3.0, 4, one, 0.06, 1000, true), queued = run(3.5, 3.0, 5, [](double, double) { return 3u; });
        std::snprintf(b, sizeof b, "from the hand to the screen: %.1f ms, and %.1f ms with the input read before the wait", now.delay, first.delay);
        check(now.delay < first.delay - 5.0, b);
        std::snprintf(b, sizeof b, "with two pictures more on their way it is %.1f ms", queued.delay);
        check(queued.delay > now.delay + 1.5 * kRefresh, b);
        std::snprintf(b, sizeof b, "what is measured in the loop is right to 2 ms: %.1f, %.1f and %.1f ms", now.measured, first.measured, queued.measured);
        check(std::abs(now.measured - now.delay) < 2.0 && std::abs(first.measured - first.delay) < 2.0 && std::abs(queued.measured - queued.delay) < 2.0, b);
        InputDelay hidden;                  // a window that shows nothing: nothing is known, and nothing grows
        for (uint64_t k = 1; k < 100; ++k) { hidden.read(static_cast<double>(k)); hidden.handed(k); }
        check(hidden.shown() == 0 && hidden.on_their_way() == 8 && hidden.next() == 92, "pictures that are never shown are let go");
    }
    check(swapchain_images(2, 0, true) == 4 && swapchain_images(2, 3, true) == 3 && swapchain_images(2, 0, false) == 3,
          "three frames on their way have four images, as far as the screen allows");
}

}  // namespace

int main() {
    std::printf("=== presentmode_check ===\n\n");

    std::printf("Which modes hold the frame rate to the refresh:\n");
    check(caps_to_refresh_rate(PresentModeChoice::Fifo),     "FIFO caps");
    // The whole bug, as a single assertion.
    check(caps_to_refresh_rate(PresentModeChoice::Mailbox),  "MAILBOX caps too (it is not 'uncapped')");
    check(!caps_to_refresh_rate(PresentModeChoice::Immediate), "IMMEDIATE does not cap");

    std::printf("\nvsync on is always FIFO, whatever else is offered:\n");
    for (int m = 0; m < 2; ++m) {
        for (int i = 0; i < 2; ++i) {
            const PresentModeChoice c = choose_present_mode_for(true, m != 0, i != 0);
            static char buf[128];
            std::snprintf(buf, sizeof buf,
                          "vsync on, mailbox=%d immediate=%d -> %s", m, i, name_of(c));
            check(c == PresentModeChoice::Fifo, buf);
        }
    }

    std::printf("\nvsync off picks an uncapped mode whenever one exists:\n");
    {
        const PresentModeChoice both = choose_present_mode_for(false, true, true);
        check(both == PresentModeChoice::Immediate,
              "both offered -> IMMEDIATE, not MAILBOX (the regression this guards)");
        check(!caps_to_refresh_rate(both), "both offered -> the chosen mode does not cap");

        const PresentModeChoice imm_only = choose_present_mode_for(false, false, true);
        check(!caps_to_refresh_rate(imm_only), "immediate only -> does not cap");
    }

    std::printf("\nWhen nothing uncapped exists, degrade rather than lie:\n");
    {
        // MAILBOX is still the better fallback — no tearing, renders ahead —
        // it just must not be sold as uncapped. The swapchain logs a warning
        // in both of these cases; the assertion is that a mode is still
        // chosen and it is the best one available.
        const PresentModeChoice mb = choose_present_mode_for(false, true, false);
        check(mb == PresentModeChoice::Mailbox, "mailbox only -> MAILBOX");

        const PresentModeChoice none = choose_present_mode_for(false, false, false);
        check(none == PresentModeChoice::Fifo,
              "neither offered -> FIFO, which the spec guarantees is present");
    }

    std::printf("\nThe decision is pure:\n");
    {
        constexpr PresentModeChoice a = choose_present_mode_for(false, true, true);
        static_assert(a == PresentModeChoice::Immediate, "must be constexpr-evaluable");
        check(choose_present_mode_for(false, true, true) ==
              choose_present_mode_for(false, true, true),
              "same inputs always yield the same mode");
    }

    check_pacing();

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    if (g_fail)
        std::printf("FAIL presentmode_check — vsync off no longer picks an uncapped mode, or frames are started unevenly.\n");
    return g_fail ? 1 : 0;
}
