#include "profiler/capture.h"
#include "profiler/profiler.h"
#include "profiler/trace.h"

#include <algorithm>
#include <charconv>
#include <cstdarg>
#include <filesystem>
#include <iterator>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <cstdint>

namespace gws::trace {

bool natural_less(const std::string& a, const std::string& b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        const bool da = a[i] >= '0' && a[i] <= '9', db = b[j] >= '0' && b[j] <= '9';
        if (da && db) {
            size_t ie = i, je = j;
            while (ie < a.size() && a[ie] >= '0' && a[ie] <= '9') ++ie;
            while (je < b.size() && b[je] >= '0' && b[je] <= '9') ++je;
            const unsigned long long x = std::strtoull(a.c_str() + i, nullptr, 10), y = std::strtoull(b.c_str() + j, nullptr, 10);
            if (x != y) return x < y;
            i = ie; j = je;
        } else {
            if (a[i] != b[j]) return a[i] < b[j];
            ++i; ++j;
        }
    }
    return a.size() - i < b.size() - j;
}

int Capture::frame_at(double us) const {
    if (frames.empty() || us < frames.front().begin_us) return -1;
    auto it = std::upper_bound(frames.begin(), frames.end(), us,
                               [](double t, const CapFrame& f) { return t < f.begin_us; });
    const int i = static_cast<int>(it - frames.begin()) - 1;
    if (i < 0) return -1;
    if (i == static_cast<int>(frames.size()) - 1 && us > frames[i].begin_us + frames[i].dur_us + 1.0) return -1;
    return i;
}

// ---------------------------------------------------------------------------
// Reading a trace back. A small JSON reader that walks the file once: the
// events are read one at a time and dropped (a DOM of a 300-frame trace is
// ten times the file).
// ---------------------------------------------------------------------------
namespace {

struct JVal {
    enum Type { Null, Bool, Num, Str, Arr, Obj } t = Null;
    double n = 0.0;
    std::string s;
    std::vector<JVal> a;
    std::vector<std::pair<std::string, JVal>> o;
    const JVal* get(std::string_view k) const {
        for (const auto& kv : o) if (kv.first == k) return &kv.second;
        return nullptr;
    }
    double num(std::string_view k, double d = 0.0) const { const JVal* v = get(k); return v && v->t == Num ? v->n : d; }
    std::string str(std::string_view k) const { const JVal* v = get(k); return v && v->t == Str ? v->s : std::string(); }
};

class Reader {
public:
    Reader(const char* p, const char* e) : p_(p), e_(e) {}
    bool failed() const { return fail_; }
    void ws() { while (p_ < e_ && (*p_ == ' ' || *p_ == '\n' || *p_ == '\r' || *p_ == '\t')) ++p_; }
    bool eat(char c) { ws(); if (p_ < e_ && *p_ == c) { ++p_; return true; } return false; }
    bool peek(char c) { ws(); return p_ < e_ && *p_ == c; }
    bool string(std::string& out) {
        out.clear();
        if (!eat('"')) return bad();
        while (p_ < e_ && *p_ != '"') {
            char c = *p_++;
            if (c != '\\') { out += c; continue; }
            if (p_ >= e_) return bad();
            c = *p_++;
            switch (c) {
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    if (e_ - p_ < 4) return bad();
                    unsigned cp = 0;
                    std::from_chars(p_, p_ + 4, cp, 16);
                    p_ += 4;
                    if (cp >= 0xD800 && cp < 0xDC00 && e_ - p_ >= 6 && p_[0] == '\\' && p_[1] == 'u') {
                        unsigned lo = 0;
                        std::from_chars(p_ + 2, p_ + 6, lo, 16);
                        p_ += 6;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    if (cp < 0x80) out += char(cp);
                    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 63)); }
                    else if (cp < 0x10000) { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
                    else { out += char(0xF0 | (cp >> 18)); out += char(0x80 | ((cp >> 12) & 63)); out += char(0x80 | ((cp >> 6) & 63)); out += char(0x80 | (cp & 63)); }
                    break;
                }
                default: out += c;   // \" \\ \/
            }
        }
        if (p_ >= e_) return bad();
        ++p_;
        return true;
    }
    bool value(JVal& v) {
        ws();
        if (p_ >= e_) return bad();
        v.a.clear(); v.o.clear(); v.s.clear();
        const char c = *p_;
        if (c == '{') {
            v.t = JVal::Obj; ++p_;
            if (eat('}')) return true;
            do {
                v.o.emplace_back();
                if (!string(v.o.back().first) || !eat(':') || !value(v.o.back().second)) return bad();
            } while (eat(','));
            return eat('}') || bad();
        }
        if (c == '[') {
            v.t = JVal::Arr; ++p_;
            if (eat(']')) return true;
            do { v.a.emplace_back(); if (!value(v.a.back())) return bad(); } while (eat(','));
            return eat(']') || bad();
        }
        if (c == '"') { v.t = JVal::Str; return string(v.s); }
        if (c == 't' && e_ - p_ >= 4) { v.t = JVal::Bool; v.n = 1; p_ += 4; return true; }
        if (c == 'f' && e_ - p_ >= 5) { v.t = JVal::Bool; v.n = 0; p_ += 5; return true; }
        if (c == 'n' && e_ - p_ >= 4) { v.t = JVal::Null; p_ += 4; return true; }
        v.t = JVal::Num;
        const char* q = p_;
        if (q < e_ && *q == '+') ++q;
        auto r = std::from_chars(q, e_, v.n);
        if (r.ec != std::errc()) return bad();
        p_ = r.ptr;
        return true;
    }
private:
    bool bad() { fail_ = true; return false; }
    const char* p_;
    const char* e_;
    bool fail_ = false;
};

void finish_track(CapTrack& t) {
    std::sort(t.zones.begin(), t.zones.end(), [](const CapZone& a, const CapZone& b) {
        return a.start_us != b.start_us ? a.start_us < b.start_us : a.dur_us > b.dur_us;
    });
    // Depth from containment: a zone sits inside the zones still open at its start.
    std::vector<double> open;   // end times
    t.max_depth = 0;
    for (CapZone& z : t.zones) {
        while (!open.empty() && open.back() <= z.start_us + 1e-3) open.pop_back();
        z.depth = static_cast<uint32_t>(open.size());
        t.max_depth = std::max(t.max_depth, z.depth);
        open.push_back(z.start_us + z.dur_us);
    }
}

}  // namespace

bool load(const std::string& path, Capture& out, std::string* error) {
    out = Capture{};
    out.source = path;
    auto fail = [&](const std::string& why) { if (error) *error = why; return false; };
    std::ifstream f(std::filesystem::path(reinterpret_cast<const char8_t*>(path.c_str())), std::ios::binary);
    if (!f) return fail("cannot open " + path);
    std::string buf((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    Reader r(buf.data(), buf.data() + buf.size());

    std::map<uint32_t, std::string> cpu_names, gpu_names;
    std::map<uint32_t, CapTrack> cpu, gpu;
    std::vector<std::pair<std::string, std::pair<double, double>>> counters;   // name, (ts, value)
    JVal ev;
    std::string key;
    if (!r.eat('{')) return fail("not a JSON object");
    if (!r.peek('}')) do {
        if (!r.string(key) || !r.eat(':')) return fail("bad JSON");
        if (key == "traceEvents") {
            if (!r.eat('[')) return fail("traceEvents is not an array");
            if (r.eat(']')) continue;
            do {
                if (!r.value(ev)) return fail("bad event");
                if (ev.t != JVal::Obj) continue;
                const std::string ph = ev.str("ph");
                const int pid = static_cast<int>(ev.num("pid"));
                const uint32_t tid = static_cast<uint32_t>(ev.num("tid"));
                const JVal* args = ev.get("args");
                if (ph == "X") {
                    const double ts = ev.num("ts"), dur = ev.num("dur");
                    if (pid == 1 && tid == 0) {
                        CapFrame fr;
                        fr.begin_us = ts; fr.dur_us = dur;
                        if (args && args->get("frame")) fr.index = static_cast<uint64_t>(args->num("frame"));
                        else { const std::string n = ev.str("name"); if (n.rfind("frame ", 0) == 0) fr.index = std::strtoull(n.c_str() + 6, nullptr, 10); }
                        out.frames.push_back(fr);
                    } else {
                        CapTrack& t = (pid == 2 ? gpu : cpu)[tid];
                        t.gpu = pid == 2; t.id = tid;
                        CapZone cz{profile::intern(ev.str("name")), ts, dur, 0};
                        if (pid == 2 && args && args->get(kGpuStatNames[0])) {
                            std::array<uint64_t, 7> st{};
                            for (int k = 0; k < kGpuStatCount; ++k)
                                st[static_cast<size_t>(k)] = static_cast<uint64_t>(args->num(kGpuStatNames[k]));
                            cz.stats = static_cast<int32_t>(out.gpu_stats.size());
                            out.gpu_stats.push_back(st);
                        }
                        t.zones.push_back(cz);
                    }
                } else if (ph == "C") {
                    if (args && args->get("value")) counters.push_back({ev.str("name"), {ev.num("ts"), args->num("value")}});
                } else if (ph == "i") {
                    CapInstant in;
                    in.ts_us = ev.num("ts");
                    in.level = args && args->get("level") ? static_cast<int>(args->num("level"))
                                                          : (ev.str("name") == "error" ? 2 : ev.str("name") == "warning" ? 1 : 0);
                    in.message = args ? args->str("message") : std::string();
                    out.instants.push_back(std::move(in));
                } else if (ph == "M" && ev.str("name") == "thread_name" && args) {
                    (pid == 2 ? gpu_names : cpu_names)[tid] = args->str("name");
                }
            } while (r.eat(','));
            if (!r.eat(']')) return fail("traceEvents not closed");
        } else if (key == "otherData") {
            if (!r.value(ev)) return fail("bad otherData");
            out.zone_cost_ns = ev.num("zone_cost_ns");
        } else {
            if (!r.value(ev)) return fail("bad JSON");
        }
    } while (r.eat(','));
    if (out.frames.empty()) return fail("no frames in " + path);

    std::sort(out.frames.begin(), out.frames.end(), [](const CapFrame& a, const CapFrame& b) { return a.begin_us < b.begin_us; });
    const double base = out.frames.front().begin_us;
    for (CapFrame& fr : out.frames) fr.begin_us -= base;
    // CPU tracks, "main" first; then the GPU's.
    std::vector<CapTrack> cpus;
    for (auto& [tid, t] : cpu) {
        t.name = cpu_names.count(tid) ? cpu_names[tid] : "thread " + std::to_string(tid);
        for (CapZone& z : t.zones) z.start_us -= base;
        finish_track(t);
        cpus.push_back(std::move(t));
    }
    std::stable_sort(cpus.begin(), cpus.end(), [](const CapTrack& a, const CapTrack& b) {
        if ((a.name == "main") != (b.name == "main")) return a.name == "main";
        return natural_less(a.name, b.name);
    });
    for (auto& t : cpus) out.tracks.push_back(std::move(t));
    for (auto& [tid, t] : gpu) {
        t.name = gpu_names.count(tid) ? gpu_names[tid] : "GPU " + std::to_string(tid);
        for (CapZone& z : t.zones) z.start_us -= base;
        finish_track(t);
        out.tracks.push_back(std::move(t));
    }
    for (const auto& [name, tv] : counters) {
        const int fi = out.frame_at(tv.first - base + 1e-3);
        if (fi < 0) continue;
        auto& v = out.counters[name];
        if (v.empty()) v.assign(out.frames.size(), std::numeric_limits<double>::quiet_NaN());
        v[static_cast<size_t>(fi)] = tv.second;
    }
    for (CapInstant& in : out.instants) in.ts_us -= base;
    return true;
}

// ---------------------------------------------------------------------------
// Summing up
// ---------------------------------------------------------------------------
namespace {

double pct(const std::vector<double>& sorted, double q) {
    if (sorted.empty()) return 0.0;
    return sorted[std::min(sorted.size() - 1, static_cast<size_t>(q * double(sorted.size() - 1) + 0.5))];
}

const CapTrack* main_track(const Capture& c) {
    for (const CapTrack& t : c.tracks) if (!t.gpu && t.name == "main") return &t;
    for (const CapTrack& t : c.tracks) if (!t.gpu) return &t;
    return nullptr;
}

// Merged length of intervals (start, end).
double merged(std::vector<std::pair<double, double>> v) {
    std::sort(v.begin(), v.end());
    double total = 0.0, s = -1e300, e = -1e300;
    for (const auto& iv : v) {
        if (iv.first > e) { if (e > s) total += e - s; s = iv.first; e = iv.second; }
        else e = std::max(e, iv.second);
    }
    if (e > s) total += e - s;
    return total;
}

std::string fmt(const char* f, ...) __attribute__((format(gnu_printf, 1, 2)));
std::string fmt(const char* f, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

// Least-squares growth over the capture of a counter (its unit), and its first/last.
bool trend(const std::vector<double>& v, double& growth, double& first, double& last) {
    double sx = 0, sy = 0, sxx = 0, sxy = 0; int n = 0;
    first = std::numeric_limits<double>::quiet_NaN();
    for (size_t i = 0; i < v.size(); ++i) {
        if (std::isnan(v[i])) continue;
        if (std::isnan(first)) first = v[i];
        last = v[i];
        const double x = double(i);
        sx += x; sy += v[i]; sxx += x * x; sxy += x * v[i]; ++n;
    }
    if (n < 10) return false;
    const double d = n * sxx - sx * sx;
    if (d <= 0) return false;
    growth = (n * sxy - sx * sy) / d * double(v.size());
    return true;
}

}  // namespace

std::string hot_path(const Capture& c, double t0, double t1, size_t depth) {
    const CapTrack* mt = main_track(c);
    if (!mt) return {};
    std::string out;
    double lo = t0, hi = t1;
    for (uint32_t d = 0; d < depth; ++d) {
        const CapZone* best = nullptr;
        for (const CapZone& z : mt->zones) {
            if (z.start_us >= hi) break;
            if (z.depth != d || z.start_us + z.dur_us <= lo) continue;
            if (d > 0 && (z.start_us < lo - 1e-3 || z.start_us + z.dur_us > hi + 1e-3)) continue;
            if (!best || z.dur_us > best->dur_us) best = &z;
        }
        if (!best) break;
        if (!out.empty()) out += " > ";
        out += fmt("%s %.2f ms", best->name, best->dur_us / 1000.0);
        lo = best->start_us; hi = best->start_us + best->dur_us;
    }
    return out;
}

Summary summarize(const Capture& c) {
    Summary s;
    s.frames = c.frames.size();
    if (c.frames.empty()) return s;
    const double nf = double(s.frames);
    std::vector<double> ms;
    for (const CapFrame& f : c.frames) ms.push_back(f.dur_us / 1000.0);
    double sum = 0; for (double x : ms) sum += x;
    s.frame_avg = sum / nf;
    std::vector<double> sorted = ms;
    std::sort(sorted.begin(), sorted.end());
    s.frame_p50 = pct(sorted, 0.5); s.frame_p95 = pct(sorted, 0.95); s.frame_p99 = pct(sorted, 0.99);
    s.frame_max = sorted.back();

    // Zones, per frame.
    struct Acc { double total = 0, max = 0; size_t calls = 0; std::vector<double> per_frame; bool gpu = false;
                 double stats[7] = {}; size_t stat_frames = 0; int last_stat_frame = -2; };
    std::unordered_map<std::string, Acc> acc;
    size_t zones_total = 0;
    for (const CapTrack& t : c.tracks) {
        for (const CapZone& z : t.zones) {
            Acc& a = acc[(t.gpu ? "G" : "C") + std::string(z.name)];
            a.gpu = t.gpu;
            a.total += z.dur_us; a.max = std::max(a.max, z.dur_us); ++a.calls;
            if (!t.gpu) ++zones_total;
            const int fi = c.frame_at(z.start_us);
            if (z.stats >= 0 && static_cast<size_t>(z.stats) < c.gpu_stats.size()) {
                for (size_t k = 0; k < 7; ++k) a.stats[k] += double(c.gpu_stats[static_cast<size_t>(z.stats)][k]);
                if (fi != a.last_stat_frame) { ++a.stat_frames; a.last_stat_frame = fi; }
            }
            if (fi >= 0) {
                if (a.per_frame.empty()) a.per_frame.assign(s.frames, 0.0);
                a.per_frame[static_cast<size_t>(fi)] += z.dur_us;
            }
        }
    }
    for (auto& [key, a] : acc) {
        ZoneStat z;
        z.name = key.substr(1);
        z.gpu = a.gpu;
        z.ms_per_frame = a.total / 1000.0 / nf;
        z.calls_per_frame = double(a.calls) / nf;
        z.max_call_ms = a.max / 1000.0;
        std::sort(a.per_frame.begin(), a.per_frame.end());
        z.p95_frame_ms = pct(a.per_frame, 0.95) / 1000.0;
        if (a.stat_frames > 0) {
            z.has_stats = true;
            for (size_t k = 0; k < 7; ++k) z.stats_per_frame[k] = a.stats[k] / double(a.stat_frames);
        }
        s.zones.push_back(std::move(z));
    }
    std::sort(s.zones.begin(), s.zones.end(), [](const ZoneStat& a, const ZoneStat& b) { return a.ms_per_frame > b.ms_per_frame; });

    // Coverage of the main thread; the GPU's busy time.
    const double span = c.frames.back().begin_us + c.frames.back().dur_us - c.frames.front().begin_us;
    if (const CapTrack* mt = main_track(c); mt && span > 0) {
        std::vector<std::pair<double, double>> iv;
        for (const CapZone& z : mt->zones) if (z.depth == 0) iv.push_back({z.start_us, z.start_us + z.dur_us});
        s.main_coverage = merged(iv) / span;
    }
    {
        std::vector<std::pair<double, double>> iv;
        for (const CapTrack& t : c.tracks) if (t.gpu) for (const CapZone& z : t.zones) iv.push_back({z.start_us, z.start_us + z.dur_us});
        s.gpu_busy_ms = merged(iv) / 1000.0 / nf;
    }
    for (const auto& [name, v] : c.counters) {
        double sm = 0; int n = 0;
        for (double x : v) if (!std::isnan(x)) { sm += x; ++n; }
        if (n) s.counter_mean[name] = sm / n;
    }
    auto mean = [&](const char* n, double d = -1.0) { auto it = s.counter_mean.find(n); return it == s.counter_mean.end() ? d : it->second; };

    // ---- Issues ----
    auto& is = s.issues;
    {
        const double thr = std::max(2.0 * s.frame_p50, s.frame_p50 + 5.0);
        std::vector<size_t> spikes;
        for (size_t i = 0; i < ms.size(); ++i) if (ms[i] > thr) spikes.push_back(i);
        if (!spikes.empty()) {
            std::sort(spikes.begin(), spikes.end(), [&](size_t a, size_t b) { return ms[a] > ms[b]; });
            is.push_back({s.frame_max > 100.0 ? 2 : 1,
                          fmt("%zu spike%s over %.1f ms (twice the median %.2f ms); the worst %.1f ms", spikes.size(),
                              spikes.size() == 1 ? "" : "s", thr, s.frame_p50, s.frame_max),
                          c.frames[spikes[0]].begin_us});
            for (size_t k = 0; k < spikes.size() && k < 3; ++k) {
                const CapFrame& f = c.frames[spikes[k]];
                is.push_back({s.frame_max > 100.0 ? 2 : 1,
                              fmt("frame %llu: %.1f ms -- %s", static_cast<unsigned long long>(f.index), ms[spikes[k]],
                                  hot_path(c, f.begin_us, f.begin_us + f.dur_us).c_str()),
                              f.begin_us});
            }
        }
        if (s.frame_p99 > 1.5 * s.frame_p50 && s.frame_p99 - s.frame_p50 > 2.0)
            is.push_back({1, fmt("uneven frames: p99 %.2f ms against a median of %.2f ms (stutter)", s.frame_p99, s.frame_p50), -1});
    }
    {
        // Warnings and errors, the same message counted once.
        // "The same" with its numbers left out: "[slow-frame] frame 497.4ms"
        // and "... 498.1ms" are one message seen twice.
        std::map<std::string, std::pair<int, std::pair<int, double>>> msgs;   // shape -> (count, (level, first ts))
        std::map<std::string, std::string> first_text;
        for (const CapInstant& in : c.instants) {
            if (in.level < 1) continue;
            std::string shape;
            for (size_t k = 0; k < in.message.size() && shape.size() < 140; ++k) {
                const char ch = in.message[k];
                if ((ch >= '0' && ch <= '9') || (ch == '.' && !shape.empty() && shape.back() == '#')) {
                    if (shape.empty() || shape.back() != '#') shape += '#';
                } else shape += ch;
            }
            auto& m = msgs[shape];
            if (m.first++ == 0) { m.second = {in.level, in.ts_us}; first_text[shape] = in.message.substr(0, 140); }
        }
        std::vector<std::pair<std::string, std::pair<int, std::pair<int, double>>>> v;
        for (const auto& [shape, m] : msgs) v.push_back({first_text[shape], m});
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
            return a.second.second.first != b.second.second.first ? a.second.second.first > b.second.second.first : a.second.first > b.second.first;
        });
        for (size_t i = 0; i < v.size() && i < 5; ++i)
            is.push_back({v[i].second.second.first >= 2 ? 2 : 1,
                          fmt("%s x%d: %s", v[i].second.second.first >= 2 ? "error" : "warning", v[i].second.first, v[i].first.c_str()),
                          v[i].second.second.second});
        if (v.size() > 5) is.push_back({1, fmt("... %zu other warnings or errors", v.size() - 5), -1});
    }
    {
        struct Grow { const char* counter; const char* what; double limit; };
        const Grow grows[] = {{"mem.heap_live_MB", "the heap", 4.0}, {"gpu.mem_live_MB", "GPU memory", 16.0},
                              {"proc.private_MB", "the process's memory", 16.0}};
        for (const Grow& g : grows) {
            auto it = c.counters.find(g.counter);
            double growth = 0, first = 0, last = 0;
            if (it != c.counters.end() && trend(it->second, growth, first, last) && growth > g.limit && last - first > g.limit)
                is.push_back({1, fmt("%s grows: %.1f -> %.1f MB over %zu frames (%.1f KB a frame) -- a leak, or a cache filling",
                                     g.what, first, last, s.frames, growth * 1024.0 / nf), -1});
        }
    }
    if (const double use = mean("gpu.driver_usage_MB"), bud = mean("gpu.budget_MB"); use > 0 && bud > 0 && use > 0.8 * bud)
        is.push_back({use > 0.95 * bud ? 2 : 1, fmt("GPU memory at %.0f%% of its budget (%.0f of %.0f MB)", 100.0 * use / bud, use, bud), -1});
    if (const double u = mean("gpu.untracked_MB"); u > 256)
        is.push_back({0, fmt("%.0f MB of GPU memory not seen by the tracker (driver, swapchain, ImGui's backend)", u), -1});
    if (const double a = mean("mem.allocs"); a > 500)
        is.push_back({a > 2000 ? 1 : 0, fmt("%.0f heap allocations a frame (%.0f KB)", a, mean("mem.alloc_KB", 0)), -1});
    if (s.main_coverage > 0 && s.main_coverage < 0.9)
        is.push_back({0, fmt("%.0f%% of the main thread's time is in no zone (trace_check lists the gaps)", 100.0 * (1.0 - s.main_coverage)), -1});
    if (c.zone_cost_ns > 0) {
        const double cost_ms = double(zones_total) / nf * c.zone_cost_ns / 1.0e6;
        if (cost_ms > 0.25) is.push_back({0, fmt("the zones themselves cost ~%.2f ms a frame (%.0f zones, %.0f ns each)", cost_ms,
                                                 double(zones_total) / nf, c.zone_cost_ns), -1});
    }
    {
        // Where the frame goes: waiting (vsync, the previous frame's fence, the
        // swapchain), the GPU, or the CPU's own work.
        double wait_ms = 0.0;
        const ZoneStat* top_wait = nullptr;
        for (const ZoneStat& z : s.zones) {
            if (z.gpu) continue;
            const bool waits = z.name.find("wait") != std::string::npos || z.name.find("acquire") != std::string::npos ||
                               z.name == "present";
            if (!waits) continue;
            wait_ms += z.ms_per_frame;
            if (!top_wait || z.ms_per_frame > top_wait->ms_per_frame) top_wait = &z;
        }
        if (s.gpu_busy_ms > 0 && s.gpu_busy_ms > 0.85 * s.frame_avg)
            is.push_back({0, fmt("GPU-bound: the GPU is busy %.2f ms of a %.2f ms frame", s.gpu_busy_ms, s.frame_avg), -1});
        else if (top_wait && wait_ms > 0.3 * s.frame_avg)
            is.push_back({0, fmt("the frame waits %.2f of its %.2f ms (most in %s: vsync or frame pacing); "
                                 "the CPU works %.2f ms, the GPU %.2f ms", wait_ms, s.frame_avg, top_wait->name.c_str(),
                                 s.frame_avg - wait_ms, s.gpu_busy_ms), -1});
        else if (s.gpu_busy_ms > 0)
            is.push_back({0, fmt("CPU-bound: the GPU is busy %.2f ms of a %.2f ms frame", s.gpu_busy_ms, s.frame_avg), -1});
    }
    std::stable_sort(is.begin(), is.end(), [](const Issue& a, const Issue& b) { return a.level > b.level; });
    return s;
}

Comparison compare(const Capture& a, const Capture& b) {
    Comparison c;
    c.a = summarize(a);
    c.b = summarize(b);
    std::map<std::pair<bool, std::string>, ZoneDelta> m;
    for (const ZoneStat& z : c.a.zones) { auto& d = m[{z.gpu, z.name}]; d.name = z.name; d.gpu = z.gpu; d.a_ms = z.ms_per_frame; d.a_calls = z.calls_per_frame; }
    for (const ZoneStat& z : c.b.zones) { auto& d = m[{z.gpu, z.name}]; d.name = z.name; d.gpu = z.gpu; d.b_ms = z.ms_per_frame; d.b_calls = z.calls_per_frame; }
    for (auto& [k, d] : m) c.zones.push_back(d);
    std::sort(c.zones.begin(), c.zones.end(), [](const ZoneDelta& x, const ZoneDelta& y) { return std::fabs(x.delta()) > std::fabs(y.delta()); });
    std::map<std::string, CounterDelta> cm;
    for (const auto& [n, v] : c.a.counter_mean) { cm[n].name = n; cm[n].a = v; }
    for (const auto& [n, v] : c.b.counter_mean) { cm[n].name = n; cm[n].b = v; }
    for (auto& [n, d] : cm) c.counters.push_back(d);
    return c;
}

std::string format_comparison(const Comparison& c, size_t top) {
    std::string o;
    auto frames = [&](const char* tag, const Summary& s) {
        o += fmt("%s %5zu frames: median %8.3f  p95 %8.3f  p99 %8.3f  max %8.3f ms; GPU busy %.3f ms\n", tag, s.frames,
                 s.frame_p50, s.frame_p95, s.frame_p99, s.frame_max, s.gpu_busy_ms);
    };
    frames("A", c.a);
    frames("B", c.b);
    if (c.a.frame_p50 > 0)
        o += fmt("median %+.3f ms (%+.1f%%), p95 %+.3f ms\n\n", c.b.frame_p50 - c.a.frame_p50,
                 100.0 * (c.b.frame_p50 - c.a.frame_p50) / c.a.frame_p50, c.b.frame_p95 - c.a.frame_p95);
    o += fmt("%-36s %10s %10s %10s %8s   %s\n", "zone (ms a frame)", "A", "B", "B-A", "%", "calls A -> B");
    for (size_t i = 0; i < c.zones.size() && i < top; ++i) {
        const ZoneDelta& z = c.zones[i];
        const std::string name = (z.gpu ? "[GPU] " : "") + z.name;
        const std::string p = z.a_ms > 1e-6 ? fmt("%+7.1f%%", 100.0 * z.delta() / z.a_ms) : std::string(z.b_ms > 0 ? "    new" : "");
        o += fmt("%-36.36s %10.3f %10.3f %+10.3f %8s   %.1f -> %.1f\n", name.c_str(), z.a_ms, z.b_ms, z.delta(), p.c_str(),
                 z.a_calls, z.b_calls);
    }
    o += "\ncounters (mean)                         A          B\n";
    for (const CounterDelta& d : c.counters)
        if (d.a != d.b) o += fmt("%-32.32s %10.4g %10.4g\n", d.name.c_str(), d.a, d.b);
    return o;
}

std::string format_issues(const Summary& s) {
    std::string o;
    for (const Issue& i : s.issues)
        o += fmt("  %s %s\n", i.level >= 2 ? "[!!]" : i.level == 1 ? "[! ]" : "[  ]", i.text.c_str());
    return o;
}

}  // namespace gws::trace
