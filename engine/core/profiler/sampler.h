#pragma once

// ============================================================
// Sampler: inside a zone, down to the line (docs/testing/TRACKING.md)
// ============================================================
//
// The zones say which step is slow; they stop where nobody put a zone. This
// says where inside it the time goes, while the program runs at full speed:
// a thread of its own stops the main thread every ~1 ms for a few
// microseconds, reads its call stack and lets it go. Samples taken while the
// chosen zone is open are kept; at the end they are named -- function, file
// and line -- from the executable's debug information (addr2line; the build
// keeps line tables with -g1) and counted:
//
//   lines   where our code was: the innermost frame in the executable
//           (the line that ran, or the call it was in when a DLL ran)
//   top     the innermost frame of all (often the driver or the OS)
//   funcs   each function, the share of samples it was in (total) and on
//           top of (self)
//
// A step that a debugger would take line by line, measured without stopping
// the program long enough to change what it measures. Then the debugger is
// for the one line this found.
//
// Windows only (SuspendThread, the image's own unwind tables, read without
// the loader's locks so a thread stopped while loading a DLL cannot deadlock
// the sampler); elsewhere start() returns false.

#include <cstddef>
#include <string>
#include <vector>

namespace gws::sampler {

struct LineStat {
    std::string where;          // "C:/.../file.cpp:123", or "nvoglv64.dll+0x1a2b3" outside the executable
    std::string func;
    size_t      samples = 0;
    double      pct = 0.0;      // of the samples kept
};

struct FuncStat {
    std::string func;
    size_t      self = 0, total = 0;
    double      self_pct = 0.0, total_pct = 0.0;
};

struct Result {
    std::string zone;           // the zone the samples were kept in ("": every sample)
    double      seconds = 0.0, interval_ms = 0.0;
    size_t      taken = 0;      // samples taken
    size_t      kept = 0;       // with the zone open
    std::vector<LineStat> lines;   // our code, most samples first
    std::vector<LineStat> top;     // the innermost frame, most samples first
    std::vector<FuncStat> funcs;   // by total
    std::string symbols;        // what named them, or why they have no names
};

/// The thread to sample: call once on it (the main thread), after the
/// profiler's thread buffer exists.
bool set_target_this_thread();
/// Sample for `seconds`, every `interval_ms`, keeping samples taken while a
/// zone named `zone` is open at any depth ("" keeps all). False if one is
/// running or there is no target.
bool start(const std::string& zone, double seconds, double interval_ms = 1.0);
bool running();
/// The finished result (once: a second call returns false until the next run).
bool take_result(Result& out);
/// As text: the lines, then the functions.
std::string format(const Result& r, size_t top = 15);
/// Names code addresses (return addresses already one byte back): in the
/// executable function and file:line through addr2line, elsewhere the module
/// and offset. Slow (addr2line reads the whole executable): off the main
/// thread. `note` says what named them.
struct Name { std::string func, where; bool ours = false; };
std::vector<Name> name_addresses(const std::vector<unsigned long long>& addrs, std::string& note);
/// Open a file at a line in VS Code (`code -g file:line`), if it is installed.
bool open_in_editor(const std::string& where);

}  // namespace gws::sampler
