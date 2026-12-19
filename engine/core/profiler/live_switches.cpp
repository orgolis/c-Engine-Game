#include "profiler/live_switches.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace gws::live {

Slot g_slots[kCount];

namespace {

constexpr Info kInfo[kCount] = {
#define GWS_LIVE_INFO(id, env, group, kind, when, mn, mx, label, help, choices) \
    Info{id, env, group, Kind::kind, When::when, static_cast<float>(mn), static_cast<float>(mx), label, help, choices},
    GWS_LIVE_SWITCHES(GWS_LIVE_INFO)
#undef GWS_LIVE_INFO
};

struct Start {
    bool  set = false;
    float value = 0.0f;
};

// What each variable said when the process started, the same way the code
// read it before the switches were live: a flag is on when its variable is
// there at all, whatever its value (GWS_NO_SSR=0 is on too).
Start parse(const Info& in) {
    Start s;
    const char* e = std::getenv(in.env);
    if (!e) return s;
    switch (in.kind) {
    case Kind::Flag:     s.set = true; s.value = 1.0f; break;
    case Kind::FlagZero: s.set = e[0] == '0'; s.value = 1.0f; break;
    case Kind::Int:
    case Kind::Float: {
        char* end = nullptr;
        const float v = std::strtof(e, &end);
        if (end != e) { s.set = true; s.value = v; }
        break;
    }
    }
    return s;
}

Start g_start[kCount];
std::atomic<uint32_t> g_generation{0};

// Read at static initialisation, before main: a switch is right from the
// first read, wherever that is.
const bool g_loaded = [] {
    for (int i = 0; i < kCount; ++i) {
        g_start[i] = parse(kInfo[i]);
        g_slots[i].set.store(g_start[i].set, std::memory_order_relaxed);
        g_slots[i].value.store(g_start[i].set ? g_start[i].value : kInfo[i].min, std::memory_order_relaxed);
    }
    return true;
}();

}  // namespace

const Info& info(Id id) { return kInfo[id]; }

bool find(const char* env, Id& out) {
    for (int i = 0; i < kCount; ++i)
        if (std::strcmp(kInfo[i].env, env) == 0) { out = static_cast<Id>(i); return true; }
    return false;
}

void set(Id id, bool on, float v) {
    if (kInfo[id].when == When::Start) return;   // read once at start: changing it here would lie
    g_slots[id].value.store(v, std::memory_order_relaxed);
    g_slots[id].set.store(on, std::memory_order_relaxed);
    g_generation.fetch_add(1, std::memory_order_relaxed);
}

void reset_to_start() {
    for (int i = 0; i < kCount; ++i) {
        if (kInfo[i].when == When::Start) continue;
        g_slots[i].set.store(g_start[i].set, std::memory_order_relaxed);
        g_slots[i].value.store(g_start[i].set ? g_start[i].value : kInfo[i].min, std::memory_order_relaxed);
    }
    g_generation.fetch_add(1, std::memory_order_relaxed);
}

bool changed(Id id) {
    const bool s = on(id);
    if (s != g_start[id].set) return true;
    if (!s) return false;
    const Kind k = kInfo[id].kind;
    return (k == Kind::Int || k == Kind::Float) && value(id) != g_start[id].value;
}

uint32_t generation() { return g_generation.load(std::memory_order_relaxed); }

std::string scenario_lines(bool include_start) {
    std::string out;
    for (int i = 0; i < kCount; ++i) {
        const Info& in = kInfo[i];
        if (!include_start && in.when == When::Start) continue;
        if (!on(static_cast<Id>(i))) continue;
        char line[160];
        switch (in.kind) {
        case Kind::Flag:     std::snprintf(line, sizeof line, "env = %s=1\n", in.env); break;
        case Kind::FlagZero: std::snprintf(line, sizeof line, "env = %s=0\n", in.env); break;
        case Kind::Int:      std::snprintf(line, sizeof line, "env = %s=%d\n", in.env, int_or(static_cast<Id>(i), 0)); break;
        case Kind::Float:    std::snprintf(line, sizeof line, "env = %s=%g\n", in.env, value(static_cast<Id>(i))); break;
        }
        out += line;
    }
    return out;
}

}  // namespace gws::live
