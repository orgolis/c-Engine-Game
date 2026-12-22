#include "profiler/memwatch.h"
#include "profiler/gpumem.h"
#include "profiler/memtrack.h"
#include "profiler/profiler.h"
#include "profiler/sampler.h"
#include "profiler/trace.h"
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace gws::memwatch {

namespace {

constexpr size_t kCap = 3600;                     // samples kept (an hour at 1 s)
constexpr double MB = 1024.0 * 1024.0;

struct Ser {
    std::string name, kind, unit;
    std::vector<float> v;                         // circular, kCap
    bool touched = false;
};

using Clock = std::chrono::steady_clock;

std::mutex                          g_m;
std::map<std::string, Ser>          g_series;     // by kind + name
std::map<std::string, double>       g_counts;
size_t                              g_n = 0;      // samples taken
double                              g_period = 1.0, g_window = 600.0;
bool                                g_inited = false;
Clock::time_point                   g_next;
std::vector<Growth>                 g_growth;
std::set<std::string>               g_reported;

std::atomic<bool> g_finding{false};
std::mutex        g_sites_m;
bool              g_have_sites = false;
Sites             g_sites;

double env_num(const char* name, double fallback) {
    const char* v = std::getenv(name);
    if (!v || !*v) return fallback;
    const double d = std::atof(v);
    return d > 0 ? d : fallback;
}

void put(const std::string& kind, const std::string& name, const char* unit, double value, double create_at) {
    const std::string key = kind + "|" + name;
    auto it = g_series.find(key);
    if (it == g_series.end()) {
        if (value < create_at) return;            // small ones get a series once they are worth one
        Ser s;
        s.name = name;
        s.kind = kind;
        s.unit = unit;
        s.v.assign(kCap, NAN);
        it = g_series.emplace(key, std::move(s)).first;
    }
    it->second.v[g_n % kCap] = static_cast<float>(value);
    it->second.touched = true;
}

// The last `n` values of a series, oldest first.
std::vector<float> last(const Ser& s, size_t n) {
    n = std::min({n, g_n, kCap});
    std::vector<float> out(n);
    for (size_t i = 0; i < n; ++i) out[i] = s.v[(g_n - n + i) % kCap];
    return out;
}

bool is_mb(const Ser& s) { return s.unit == "MB"; }

int kind_rank(const std::string& k) { return k == "zone" ? 0 : k == "GPU site" ? 1 : k == "count" ? 2 : 3; }

std::string line_of(const Growth& g) {
    char b[384];
    std::snprintf(b, sizeof b, "%s %s: %+.2f %s/min for %.1f min (%.1f -> %.1f%s%s)%s", g.kind.c_str(), g.name.c_str(),
                  g.rate_per_min, g.unit.empty() ? "" : g.unit.c_str(), g.minutes, g.from, g.to,
                  g.unit.empty() ? "" : " ", g.unit.c_str(),
                  g.kind == "zone" || g.kind == "GPU site" ? ", held, not given back" : "");
    return b;
}

void evaluate() {
    const size_t win = std::max<size_t>(1, static_cast<size_t>(std::lround(g_window / g_period)));
    const size_t have = std::min({g_n, kCap, win});
    // Judge once there is the window, or 3 minutes of it: the first minutes
    // are loading, filling caches.
    const size_t need = std::max<size_t>(20, std::min(win, static_cast<size_t>(180.0 / g_period)));
    std::vector<Growth> out;
    if (have >= need) {
        for (const auto& [key, s] : g_series) {
            const std::vector<float> v = last(s, have);
            Growth g;
            const bool mb = is_mb(s);
            if (!steady_rise(v, g_period, double(have) * g_period, mb ? 0.5 : 2.0, mb ? 2.0 : 10.0, g)) continue;
            g.name = s.name;
            g.kind = s.kind;
            g.unit = s.unit;
            out.push_back(g);
        }
    }
    std::sort(out.begin(), out.end(), [](const Growth& a, const Growth& b) {
        const int ra = kind_rank(a.kind), rb = kind_rank(b.kind);
        if (ra != rb) return ra < rb;
        return a.rate_per_min > b.rate_per_min;
    });
    for (const Growth& g : out) {
        const std::string key = g.kind + "|" + g.name;
        if (!g_reported.insert(key).second) continue;
        const std::string l = line_of(g);
        spdlog::warn("[memwatch] growing: {}", l);
        gws::trace::instant("memory", "growing: " + l, 1);
    }
    g_growth = std::move(out);
}

void sample() {
    for (auto& [k, s] : g_series) s.touched = false;
    if (gws::mem::active()) {
        const gws::mem::FrameMem f = gws::mem::last_frame();
        put("total", "heap (tracked)", "MB", double(f.live_bytes) / MB, 0.0);
        if (f.process_private) put("total", "untracked (C allocations, driver, OS)", "MB", double(f.untracked) / MB, -1e30);
        for (const gws::mem::ZoneMem& z : gws::mem::zones())
            put("zone", z.zone && *z.zone ? z.zone : "(no zone)", "MB", double(z.live_bytes) / MB, 0.25);
    }
    uint64_t priv = 0, ws = 0;
    gws::mem::process_memory(priv, ws);
    if (priv) put("total", "process private", "MB", double(priv) / MB, 0.0);
    if (gws::gpumem::active()) {
        put("total", "GPU (tracked)", "MB", double(gws::gpumem::last_frame().live_bytes) / MB, 0.0);
        for (const gws::gpumem::SiteMem& s : gws::gpumem::sites())
            put("GPU site", s.site && *s.site ? s.site : "?", "MB", double(s.live_bytes) / MB, 1.0);
    }
    for (const auto& [name, v] : g_counts) put("count", name, "", v, -1e30);
    for (auto& [k, s] : g_series)
        if (!s.touched) s.v[g_n % kCap] = NAN;
    ++g_n;
    evaluate();
}

double ls_slope(const std::vector<double>& x, const std::vector<double>& y, size_t a, size_t b) {
    const double n = double(b - a);
    if (n < 2) return 0.0;
    double sx = 0, sy = 0;
    for (size_t i = a; i < b; ++i) { sx += x[i]; sy += y[i]; }
    const double mx = sx / n, my = sy / n;
    double num = 0, den = 0;
    for (size_t i = a; i < b; ++i) { num += (x[i] - mx) * (y[i] - my); den += (x[i] - mx) * (x[i] - mx); }
    return den > 0 ? num / den : 0.0;
}

bool kept_frame(const sampler::Name& n) {
    if (!n.ours) return false;
    static const char* skip[] = {"memhook.cpp", "memtrack.cpp", "/c++/", "\\c++\\", "/bits/", "\\bits\\"};
    for (const char* s : skip)
        if (n.where.find(s) != std::string::npos) return false;
    return n.func.rfind("operator new", 0) != 0;
}

void find_sites(std::string zone, double seconds, uint32_t every) {
    std::this_thread::sleep_for(std::chrono::duration<double>(seconds));
    gws::mem::site_watch_stop();
    // A moment for the frame's own short-lived blocks to be freed: what is
    // still held after it is what the zone keeps.
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    const std::vector<gws::mem::SiteRecord> recs = gws::mem::site_records();
    spdlog::info("[memwatch] {} allocations recorded in {}; naming them", recs.size(), zone);
    std::vector<unsigned long long> addrs;
    {
        std::set<unsigned long long> uniq;
        for (const auto& r : recs)
            for (int k = 0; k < r.n; ++k) uniq.insert(reinterpret_cast<unsigned long long>(r.pc[k]) - 1);   // return address: the call is one back
        addrs.assign(uniq.begin(), uniq.end());
    }
    Sites out;
    out.zone = zone;
    out.seconds = seconds;
    out.every = every;
    out.recorded = recs.size();
    const std::vector<sampler::Name> names = sampler::name_addresses(addrs, out.note);
    std::unordered_map<unsigned long long, size_t> idx;
    for (size_t i = 0; i < addrs.size(); ++i) idx[addrs[i]] = i;
    std::map<std::string, Site> by;
    uint64_t held = 0, bytes = 0;
    for (const auto& r : recs) {
        int pick = -1, first_ours = -1;
        std::vector<const sampler::Name*> chain;
        for (int k = 0; k < r.n; ++k) {
            const sampler::Name& nm = names[idx[reinterpret_cast<unsigned long long>(r.pc[k]) - 1]];
            if (nm.ours && first_ours < 0 && nm.where.find("memhook.cpp") == std::string::npos &&
                nm.where.find("memtrack.cpp") == std::string::npos) first_ours = k;
            if (!kept_frame(nm)) continue;
            if (pick < 0) pick = k;
            else if (chain.size() < 3 && (nm.where.size() < 2 || nm.where.compare(nm.where.size() - 2, 2, ":?") != 0))
                chain.push_back(&nm);   // a caller with a line (not the C runtime's start)
        }
        if (pick < 0) pick = first_ours >= 0 ? first_ours : 0;
        if (r.n == 0) continue;
        const sampler::Name& nm = names[idx[reinterpret_cast<unsigned long long>(r.pc[pick]) - 1]];
        Site& s = by[nm.where];
        if (s.where.empty()) {
            s.where = nm.where;
            s.func = nm.func;
            for (const sampler::Name* c : chain) s.callers += (s.callers.empty() ? "" : " < ") + c->where;
        }
        s.bytes += r.bytes;
        s.held += r.freed ? 0 : r.bytes;
        ++s.allocs;
        bytes += r.bytes;
        held += r.freed ? 0 : r.bytes;
    }
    for (auto& [w, s] : by) {
        s.pct = held ? 100.0 * double(s.held) / double(held) : bytes ? 100.0 * double(s.bytes) / double(bytes) : 0.0;
        out.sites.push_back(std::move(s));
    }
    std::sort(out.sites.begin(), out.sites.end(), [](const Site& a, const Site& b) {
        return a.held != b.held ? a.held > b.held : a.bytes > b.bytes;
    });
    {
        std::lock_guard<std::mutex> lk(g_sites_m);
        g_sites = std::move(out);
        g_have_sites = true;
    }
    g_finding.store(false);
}

}  // namespace

void tick() {
    const Clock::time_point now = Clock::now();
    if (!g_inited) {
        g_period = env_num("GWS_MEMWATCH_MS", 1000.0) / 1000.0;
        g_window = env_num("GWS_LEAK_WINDOW_S", 600.0);
        g_next = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(g_period));
        g_inited = true;
        return;
    }
    if (now < g_next) return;
    g_next += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(g_period));
    if (g_next < now) g_next = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(g_period));   // after a stall: no catching up
    GWS_PROFILE_ZONE("memwatch");
    std::lock_guard<std::mutex> lk(g_m);
    sample();
}

void set_count(const char* name, double value) {
    std::lock_guard<std::mutex> lk(g_m);
    g_counts[name] = value;
}

bool steady_rise(const std::vector<float>& v, double period_s, double window_s, double min_rate_per_min,
                 double min_rise, Growth& out) {
    if (period_s <= 0) return false;
    size_t w = static_cast<size_t>(std::lround(window_s / period_s));
    w = std::min(w, v.size());
    std::vector<double> x, y;
    for (size_t i = v.size() - w; i < v.size(); ++i)
        if (std::isfinite(v[i])) { x.push_back(double(i)); y.push_back(double(v[i])); }
    const size_t n = y.size();
    if (n < 20 || double(n) < 0.6 * double(w)) return false;           // too little of the window seen
    const double slope = ls_slope(x, y, 0, n);                          // a sample
    const double rate = slope * 60.0 / period_s;
    if (rate < min_rate_per_min) return false;
    const size_t k = std::max<size_t>(1, n / 10);
    double from = 0, to = 0;
    for (size_t i = 0; i < k; ++i) { from += y[i]; to += y[n - k + i]; }
    from /= double(k);
    to /= double(k);
    const double rise = to - from;
    if (rise < std::max(min_rise, 0.02 * std::fabs(from))) return false;
    // Steady: of nine parts, each not below the one before (a little noise
    // allowed), all but one -- memory given back now and then is no leak.
    constexpr int kParts = 9;
    double m[kParts];
    for (int p = 0; p < kParts; ++p) {
        const size_t a = n * size_t(p) / kParts, b = n * size_t(p + 1) / kParts;
        double s = 0;
        for (size_t i = a; i < b; ++i) s += y[i];
        m[p] = b > a ? s / double(b - a) : 0.0;
    }
    int falls = 0;
    for (int p = 0; p + 1 < kParts; ++p)
        if (m[p + 1] < m[p] - 0.02 * rise) ++falls;
    if (falls > 1) return false;
    // Still rising in every third: a cache that fills and stops, or one jump
    // (a scene loaded), is flat in some third.
    for (int t = 0; t < 3; ++t) {
        const size_t a = n * size_t(t) / 3, b = n * size_t(t + 1) / 3;
        if (ls_slope(x, y, a, b) < 0.25 * slope) return false;
    }
    out.rate_per_min = rate;
    out.minutes = (x.back() - x.front()) * period_s / 60.0;
    out.from = from;
    out.to = to;
    return true;
}

std::vector<Growth> growth() {
    std::lock_guard<std::mutex> lk(g_m);
    return g_growth;
}

std::string growth_report() {
    std::string s;
    for (const Growth& g : growth()) s += (s.empty() ? "" : "\n") + line_of(g);
    return s;
}

std::vector<Series> snapshot(size_t top) {
    std::lock_guard<std::mutex> lk(g_m);
    std::vector<Series> totals, rest;
    const size_t n = std::min(g_n, kCap);
    for (const auto& [key, s] : g_series) {
        Series o;
        o.name = s.name;
        o.kind = s.kind;
        o.unit = s.unit;
        o.values = last(s, n);
        (s.kind == "total" || s.kind == "count" ? totals : rest).push_back(std::move(o));
    }
    auto end_val = [](const Series& s) {
        for (auto it = s.values.rbegin(); it != s.values.rend(); ++it)
            if (std::isfinite(*it)) return double(*it);
        return 0.0;
    };
    std::sort(rest.begin(), rest.end(), [&](const Series& a, const Series& b) { return end_val(a) > end_val(b); });
    if (rest.size() > top) rest.resize(top);
    totals.insert(totals.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
    return totals;
}

double period_s() {
    std::lock_guard<std::mutex> lk(g_m);
    return g_period;
}

size_t samples() {
    std::lock_guard<std::mutex> lk(g_m);
    return g_n;
}

bool find_alloc_sites(const std::string& zone, double seconds, uint32_t every) {
#if defined(_WIN32)
    if (zone.empty() || !gws::mem::active()) return false;
    bool idle = false;
    if (!g_finding.compare_exchange_strong(idle, true)) return false;
    if (!gws::mem::site_watch_begin(zone.c_str(), every)) { g_finding.store(false); return false; }
    spdlog::info("[memwatch] recording 1 in {} allocations in {} for {:.0f} s", every, zone, seconds);
    std::thread(find_sites, zone, seconds, every).detach();
    return true;
#else
    (void)zone; (void)seconds; (void)every;
    return false;
#endif
}

bool finding_sites() { return g_finding.load(); }

bool take_alloc_sites(Sites& out) {
    std::lock_guard<std::mutex> lk(g_sites_m);
    if (!g_have_sites) return false;
    out = std::move(g_sites);
    g_have_sites = false;
    return true;
}

std::string format_sites(const Sites& s, size_t top) {
    char b[512];
    std::snprintf(b, sizeof b, "%s, %.0f s, 1 in %u allocations: %zu recorded -- %s", s.zone.c_str(), s.seconds, s.every,
                  s.recorded, s.note.c_str());
    std::string out = b;
    for (size_t i = 0; i < s.sites.size() && i < top; ++i) {
        const Site& x = s.sites[i];
        std::snprintf(b, sizeof b, "\n  %5.1f%%  held %8.1f KB of %8.1f KB in %zu  %s  (%s)", x.pct, double(x.held) / 1024.0,
                      double(x.bytes) / 1024.0, x.allocs, x.where.c_str(), x.func.c_str());
        out += b;
        if (!x.callers.empty()) out += "\n           from " + x.callers;
    }
    return out;
}

}  // namespace gws::memwatch
