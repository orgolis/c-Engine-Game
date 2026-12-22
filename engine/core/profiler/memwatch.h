#pragma once

// ============================================================
// Memory over minutes: leaks (docs/testing/TRACKING.md)
// ============================================================
//
// The trace's ring holds 5 seconds; a leak builds up over minutes. This keeps
// a second, slow ring: once a period (1 s; GWS_MEMWATCH_MS) the live memory
// of every zone (memtrack.h), of every GPU allocation site (gpumem.h), the
// totals and the counts the app reports (entities, ...), for an hour.
//
// growth() finds the series that rise steadily over the last window (10 min;
// GWS_LEAK_WINDOW_S): a least-squares rise, the window's later parts not
// below its earlier ones, and still rising in its last third -- a cache that
// fills and stops, or one jump (a scene load), is not called a leak.
//
// Then where: find_alloc_sites(zone) records the call stack of one allocation
// in N made in that zone, for some seconds, and names the lines (sampler.h's
// naming) by the bytes they allocated -- the line that makes the memory that
// is not given back.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gws::memwatch {

/// Once a frame (cheap: samples only when a period has passed).
void tick();
/// A count of the app's own (entities, textures, meshes ...), sampled with the
/// rest. `name` a string literal.
void set_count(const char* name, double value);

struct Growth {
    std::string name;
    std::string kind;          // "zone", "GPU site", "total", "count"
    std::string unit;          // "MB", or "" for counts
    double rate_per_min = 0;   // in the unit
    double minutes = 0;        // over this long
    double from = 0, to = 0;
};

/// The series rising steadily over the window, fastest first.
std::vector<Growth> growth();
/// growth() of one series, pure, for tests: `v` one value a `period_s`,
/// judged over its last `window_s`. False when it does not rise steadily.
bool steady_rise(const std::vector<float>& v, double period_s, double window_s, double min_rate_per_min,
                 double min_rise, Growth& out);
/// As lines ("" when nothing grows).
std::string growth_report();

struct Series {
    std::string name, kind, unit;
    std::vector<float> values;     // one a period, oldest first (NaN: not there then)
};
/// The `top` series with the most at the end (zones and GPU sites), and the totals.
std::vector<Series> snapshot(size_t top = 8);
double period_s();
size_t samples();

// ---- where a zone's memory is made -------------------------------------
struct Site {
    std::string where;             // file:line in our code (or module+offset)
    std::string func;
    std::string callers;           // the next lines in our code up the stack
    uint64_t    bytes = 0;         // allocated by the recorded allocations
    uint64_t    held = 0;          // of those, not freed when they were read
    size_t      allocs = 0;        // recorded allocations
    double      pct = 0;           // of the held bytes (of the allocated when none are held)
};
struct Sites {
    std::string zone;
    double      seconds = 0;
    uint32_t    every = 0;         // one allocation in this many recorded
    size_t      recorded = 0;
    std::vector<Site> sites;
    std::string note;              // how they were named
};
/// Record one allocation in `every` made in `zone` for `seconds`, then name
/// them (Windows; false elsewhere or while one runs).
bool find_alloc_sites(const std::string& zone, double seconds, uint32_t every = 16);
bool finding_sites();
bool take_alloc_sites(Sites& out);
/// As text, the sites holding the most first.
std::string format_sites(const Sites& s, size_t top = 10);

}  // namespace gws::memwatch
