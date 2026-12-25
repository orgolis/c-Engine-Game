// audio_check, long sounds: a file that is decoded while it plays has to sound exactly
// like the same file in memory, in a hundredth of the memory. The files are made here:
// a WAV of noise, and an MP3 whose frames have a right header and noise as contents (a
// decoder turns that into noise too, always the same).
//
// Noise, because a sound that is a few frames off is nowhere equal to the right one.

#include "audio/audio_engine.h"
#include "audio/long_sound.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>

using namespace gws::audio;
namespace fs = std::filesystem;

// ---- every allocation of the program is counted ----
static std::atomic<long long> g_bytes{0};
static thread_local int       t_allocations = 0;

void* operator new(std::size_t n) {
    auto* p = static_cast<std::size_t*>(std::malloc(n + 16));
    if (!p) throw std::bad_alloc();
    *p = n;
    g_bytes += static_cast<long long>(n);
    ++t_allocations;
    return reinterpret_cast<char*>(p) + 16;
}
void operator delete(void* p) noexcept {
    if (!p) return;
    auto* start = reinterpret_cast<std::size_t*>(static_cast<char*>(p) - 16);
    g_bytes -= static_cast<long long>(*start);
    std::free(start);
}
void operator delete(void* p, std::size_t) noexcept { operator delete(p); }

namespace {

int failures = 0;
void check(const char* name, bool ok) {
    std::printf("  [%s] %s\n", ok ? "OK  " : "FAIL", name);
    if (!ok) ++failures;
}

uint32_t noise(uint32_t& s) {
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return s;
}

void write_wav(const fs::path& to, uint32_t frames, uint32_t seed) {
    const uint32_t rate = 44100, bytes = frames * 4;
    std::string    f = "RIFF....WAVEfmt ....................data....";
    const auto put = [&](size_t at, uint32_t v, size_t n) { std::memcpy(&f[at], &v, n); };
    put(4, 36 + bytes, 4); put(16, 16, 4);       put(20, 1, 2);  put(22, 2, 2);
    put(24, rate, 4);      put(28, rate * 4, 4); put(32, 4, 2);  put(34, 16, 2);
    put(40, bytes, 4);
    f.resize(44 + bytes);
    for (uint32_t i = 0; i < bytes; i += 4) { const uint32_t v = noise(seed); std::memcpy(&f[44 + i], &v, 4); }
    std::ofstream(to, std::ios::binary | std::ios::trunc).write(f.data(), static_cast<std::streamsize>(f.size()));
}

// 44100 Hz, stereo, 128 kbit/s: 417 bytes for 1152 frames.
void write_mp3(const fs::path& to, uint32_t mp3_frames, uint32_t seed) {
    std::string all;
    all.reserve(mp3_frames * 417ull);
    for (uint32_t n = 0; n < mp3_frames; ++n) {
        unsigned char b[417] = {0xFF, 0xFB, 0x90, 0x00};
        for (int i = 36; i < 417; ++i) b[i] = static_cast<unsigned char>(noise(seed) >> 24);
        size_t at = 4 * 8 + 9 + 3 + 8;           // nothing from the frame before, no shared factors
        const auto put = [&](uint32_t v, int bits) {
            while (bits--) { if ((v >> bits) & 1) b[at / 8] |= static_cast<unsigned char>(0x80 >> (at % 8)); ++at; }
        };
        for (int part = 0; part < 4; ++part) {   // two halves, two channels
            put(700, 12); put(60, 9); put(190, 8); put(0, 4); put(0, 1);   // bits, pairs, loudness
            put(5, 5); put(5, 5); put(5, 5); put(7, 4); put(7, 3); put(0, 3);
        }
        all.append(reinterpret_cast<const char*>(b), sizeof b);
    }
    std::ofstream(to, std::ios::binary | std::ios::trunc).write(all.data(), static_cast<std::streamsize>(all.size()));
}

bool wait_for(const std::function<bool()>& done, int ms = 5000) {
    for (int i = 0; i < ms; ++i) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return done();
}

// The same orders to both engines, one with the file in memory and one without. Two
// voices at different places, over the loop point more than twice, with everything about
// them changing on the way.
void same_as_in_memory(const char* what, const std::string& path) {
    AudioEngine memory, file;
    memory.init_offline(); file.init_offline();
    const ClipId a = memory.load_file(path, true), b = file.load_file(path);
    const Clip*  ca = memory.mixer().clip(a);
    const Clip*  cb = file.mixer().clip(b);
    std::printf("  -- %s --\n", what);
    if (!ca || !cb) { check("the file opens", false); return; }
    check("only the long one stays in its file", !ca->samples.empty() && cb->samples.empty() && cb->long_sound);
    check("its length is right", ca->frames() == cb->frames());

    VoiceParams one, two, last;
    one.looping = true; one.gain = 0.5f;
    two.looping = true; two.pitch = 1.37f; two.gain = 0.4f;
    two.spatial = true; two.position = {3, 0, -2}; two.velocity = {0, 0, 4};
    VoiceId ia = 0, ib = 0, ja = 0, jb = 0;
    const auto both = [&](const std::function<void(AudioEngine&, bool)>& f) { f(memory, true); f(file, false); };

    std::vector<float> x(5000 * 2), y(5000 * 2);
    const uint32_t blocks[] = {480, 1, 777, 2048, 5000};
    double   loud = 0.0;
    uint64_t differ = 0, done = 0;
    const uint64_t enough = ca->frames() * 48000 / ca->sample_rate * 5 / 2;      // two and a half rounds
    for (int step = 0; done < enough; ++step) {
        if (step == 0)   { ia = memory.play(a, one); ib = file.play(b, one); }
        if (step == 7)   { ja = memory.play(a, two); jb = file.play(b, two); }
        if (step == 100) { two.occlusion = 0.7f; both([&](AudioEngine& e, bool m) { e.set_voice(m ? ja : jb, two); }); }
        if (step == 150) { two.pitch = 0.0f; both([&](AudioEngine& e, bool m) { e.set_voice(m ? ja : jb, two); }); }   // paused
        if (step == 170) { two.pitch = 3.1f; both([&](AudioEngine& e, bool m) { e.set_voice(m ? ja : jb, two); }); }
        const uint32_t n = blocks[step % 5];
        memory.render_offline(x.data(), n);
        file.render_offline(y.data(), n);
        if (std::memcmp(x.data(), y.data(), n * 2 * sizeof(float)) != 0) ++differ;
        for (uint32_t i = 0; i < n * 2; ++i) loud += x[i] * x[i];
        done += n;
    }
    check("every sample is the same: loops, pitch, position, pause", differ == 0);
    check("and it is a sound", loud / static_cast<double>(done) > 1e-5);

    // Looping switched off: both end at the same frame, and the file is let go.
    one.looping = two.looping = false;
    both([&](AudioEngine& e, bool m) { e.set_voice(m ? ia : ib, one); e.set_voice(m ? ja : jb, two); });
    bool together = true;
    for (int i = 0; i < 2000 && (memory.mixer().active_voices() || file.mixer().active_voices()); ++i) {
        memory.render_offline(x.data(), 480);
        file.render_offline(y.data(), 480);
        together &= std::memcmp(x.data(), y.data(), 480 * 2 * sizeof(float)) == 0 &&
                    memory.mixer().active_voices() == file.mixer().active_voices();
    }
    check("without looping both end at the same frame", together && !file.mixer().active_voices());
    check("nothing was late", file.mixer().late_frames() == 0);
    check("the ended voices are freed", wait_for([&] { return file.mixer().long_voices() == 0; }));
}

// The file is opened again while it plays; by then the program may be in another folder.
void other_folder(const fs::path& dir) {
    const fs::path here = fs::current_path();
    AudioEngine memory, file;
    memory.init_offline(); file.init_offline();
    fs::current_path(dir);
    const ClipId a = memory.load_file("noise.wav", true), b = file.load_file("noise.wav");
    fs::current_path(here);
    memory.play(a); file.play(b);
    std::vector<float> x(2048 * 2), y(2048 * 2);
    bool same = true;
    for (int i = 0; i < 200; ++i) {
        memory.render_offline(x.data(), 2048);
        file.render_offline(y.data(), 2048);
        same &= x == y;
    }
    check("the program may change its current folder", same && file.mixer().active_voices() == 1);
}

// ---- a reader that waits until it is allowed to go on ----
struct Gate {
    std::mutex              m;
    std::condition_variable cv;
    bool                    open = true;
    std::atomic<int>        readers{0}, waiting{0};
    void set(bool o) { { std::lock_guard<std::mutex> l(m); open = o; } cv.notify_all(); }
    void pass() { std::unique_lock<std::mutex> l(m); ++waiting; cv.wait(l, [&] { return open; }); --waiting; }
};
constexpr uint64_t kGateLength = 700001;
float gate_sample(uint64_t frame) { return static_cast<float>(frame % kGateLength); }   // the frame's own number

class GateReader final : public SampleReader {
public:
    explicit GateReader(Gate& g) : g_(g) { ++g_.readers; }
    ~GateReader() override { --g_.readers; }
    uint32_t channels() const override { return 1; }
    uint32_t sample_rate() const override { return 48000; }
    uint64_t length() override { return kGateLength; }
    bool     seek(uint64_t f) override { at_ = f; return true; }
    uint64_t read(float* out, uint64_t n) override {
        g_.pass();
        uint64_t i = 0;
        for (; i < n && at_ < kGateLength; ++i) out[i] = gate_sample(at_++);
        return i;
    }
private:
    Gate&    g_;
    uint64_t at_ = 0;
};

Clip gate_clip(Gate& g) {
    GateReader first(g);
    Clip c;
    c.long_sound  = make_long_sound("gate", first, kGateLength, [&g] { return std::make_unique<GateReader>(g); });
    c.long_frames = kGateLength;
    return c;
}

void slow_reader() {
    std::printf("  -- a reader that is too slow --\n");
    Gate g;
    {
        Mixer m;
        m.init({48000, 2});
        const ClipId clip = m.add_clip(gate_clip(g));
        g.set(false);                                       // from here on it gets nothing
        VoiceParams p; p.looping = true;
        const VoiceId v = m.play(clip, p);
        std::vector<float> b(480 * 2);
        uint64_t at = 0, wrong = 0, silent = 0;
        int      allocations = 0;
        const auto mix = [&] {
            const int before = t_allocations;
            m.mix(b.data(), 480);
            allocations += t_allocations - before;
            silent = 0;
            for (uint32_t i = 0; i < 480; ++i, ++at) {
                if (b[i * 2] == gate_sample(at) && b[i * 2 + 1] == b[i * 2]) continue;
                if (b[i * 2] == 0.0f) ++silent; else ++wrong;
            }
        };
        // One second and a half: longer than the ring.
        for (int i = 0; i < 150; ++i) mix();
        check("the first moment is there at once, then it is silent", wrong == 0 && silent == 480);
        check("the silence is counted", m.late_frames() == 150 * 480 - kHeadFrames);
        g.set(true);
        const bool back = wait_for([&] { mix(); return silent == 0; });
        for (int i = 0; i < 2000; ++i) { m.fill_long_voices(); mix(); wrong += silent; }     // over the loop point
        check("then it goes on where it would have been", back && wrong == 0);
        check("mixing never allocates", allocations == 0);

        // Stopped, and the mixer started anew, while the thread is inside a read.
        g.set(false);
        for (int i = 0; i < 30; ++i) mix();
        wait_for([&] { return g.waiting > 0; });
        m.stop(v);
        const auto t0 = std::chrono::steady_clock::now();
        const VoiceId w = m.play(clip, p);
        const auto took = std::chrono::steady_clock::now() - t0;
        m.mix(b.data(), 480);
        check("stop and play do not wait for it", w != kInvalidVoice && m.active_voices() == 1 && b[200] == gate_sample(100) &&
                                                  took < std::chrono::seconds(1));
        g.set(true);
        check("a stopped voice is freed", wait_for([&] { return m.long_voices() == 1; }));
        for (int i = 0; i < 20; ++i) m.play(clip, p);        // not even started
        m.init({48000, 2});
        check("starting the mixer anew frees them all", m.long_voices() == 0 && g.readers == 0);

        for (int i = 0; i < 300; ++i) m.play(m.add_clip(gate_clip(g)), p);   // more than there are voices
        m.mix(b.data(), 480);
        check("voices that found no place are freed", wait_for([&] { return m.long_voices() == Mixer::kMaxVoices; }));

        Clip broken = gate_clip(g);
        broken.long_sound = make_long_sound("broken", *std::make_unique<GateReader>(g), kGateLength, [] { return nullptr; });
        m.init({48000, 2});
        m.play(m.add_clip(broken));
        for (int i = 0; i < 600; ++i) { m.fill_long_voices(); m.mix(b.data(), 480); }
        check("a voice whose file cannot be opened ends", m.active_voices() == 0);
        m.play(m.add_clip(gate_clip(g)), p);
        m.mix(b.data(), 480);
    }                                                       // gone while it plays
    check("nothing is left of any of them", g.readers == 0);
}

void replaced_file(const fs::path& dir) {
    std::printf("  -- a file that is replaced while it plays --\n");
    const fs::path file = dir / "music.wav", next = dir / "next.wav";
    write_wav(file, 600007, 11);
    AudioEngine e, old_file, new_file;
    e.init_offline(); old_file.init_offline(); new_file.init_offline();
    const ClipId clip = e.load_file(file.string());
    const ClipId was  = old_file.load_file(file.string(), true);
    write_wav(next, 530003, 22);
    const ClipId is = new_file.load_file(next.string(), true);

    std::vector<float> x(2048 * 2), y(2048 * 2), z(2048 * 2);
    VoiceParams p; p.looping = true;
    int  as_old = 0, as_new = 0;                            // blocks that are the one or the other
    const auto run = [&](int blocks) {
        as_old = as_new = 0;
        for (int i = 0; i < blocks; ++i) {
            e.render_offline(x.data(), 2048);
            old_file.render_offline(y.data(), 2048);
            new_file.render_offline(z.data(), 2048);
            as_old += x == y;
            as_new += x == z;
        }
    };
    const VoiceId v = e.play(clip, p);
    old_file.play(was, p);
    const VoiceId r = new_file.play(is, p);
    run(50);
    check("at first it is the old one", as_old == 50);
    std::error_code ec;
    // The thread may have the file open at this very moment, so it gets a few tries.
    check("it can be replaced", wait_for([&] { fs::rename(next, file, ec); return !ec; }, 200));
    run(50);
    check("the voice goes on without a gap", e.mixer().late_frames() == 0);
    run(400);
    check("with the new one, at the same place", as_new == 400);
    e.stop(v);
    new_file.stop(r);
    const VoiceId n = e.play(clip, p);
    new_file.play(is, p);
    run(400);
    check("the next voice plays the new one from its start", as_new == 400);
    check("and the length is the new one's", e.mixer().clip(clip)->frames() == 530003);

    write_wav(file, 9000, 33);                              // written into, and much shorter
    run(200);
    wait_for([&] { e.render_offline(x.data(), 2048); return x[0] != 0.0f; });
    check("written into while it plays: the voice goes on", x[0] != 0.0f);
    e.stop(n);
    e.render_offline(x.data(), 480);
    fs::remove(file, ec);
    check("it can be deleted", !ec && !fs::exists(file));
}

void four_minutes(const fs::path& dir) {
    std::printf("  -- four minutes of music --\n");
    const std::string file = (dir / "four_minutes.mp3").string();
    write_mp3(file, 4 * 60 * 44100 / 1152 + 1, 5);
    AudioEngine e;
    e.init_offline();
    std::vector<float> b(480 * 2);
    const long long before = g_bytes;
    const auto t0   = std::chrono::steady_clock::now();
    const ClipId c  = e.load_file(file);
    const auto t1   = std::chrono::steady_clock::now();
    VoiceParams p; p.looping = true;
    e.play(c, p);
    const auto t2   = std::chrono::steady_clock::now();
    const auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };

    // Every core busy, as when a scene loads, and the sound card asks every 10 ms.
    std::atomic<bool>        busy{true};
    std::vector<std::thread> load;
    for (unsigned i = 0; i < std::thread::hardware_concurrency(); ++i)
        load.emplace_back([&busy] { volatile double d = 1.0; while (busy) d = d * 1.0000001; });
    long long most = 0;
    auto next = std::chrono::steady_clock::now();
    for (int i = 0; i < 300; ++i) {
        e.mixer().mix(b.data(), 480);
        most = std::max<long long>(most, g_bytes - before);
        std::this_thread::sleep_until(next += std::chrono::milliseconds(10));
    }
    busy = false;
    for (auto& t : load) t.join();

    std::printf("       (%llu frames; %.0f KB instead of %.0f; opened in %.1f ms, started in %.2f ms)\n",
                static_cast<unsigned long long>(e.mixer().clip(c)->frames()), static_cast<double>(most) / 1024.0,
                static_cast<double>(e.mixer().clip(c)->frames() * 8) / 1024.0, ms(t1 - t0), ms(t2 - t1));
    // (The decoder's own state comes on top: miniaudio takes it with malloc, which is not
    // counted here. For an MP3 that is about 80 KB.)
    check("take less than 1 MB", most > 0 && most < 1024 * 1024);
    check("and have no gap while all cores are busy", e.mixer().late_frames() == 0 && e.mixer().active_voices() == 1);
}

}  // namespace

int long_sound_checks() {
    const fs::path dir = fs::temp_directory_path() /
        ("gws_audio_check_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    write_wav(dir / "noise.wav", 541237, 1);
    write_mp3(dir / "noise.mp3", 431, 2);
    same_as_in_memory("long WAV", (dir / "noise.wav").string());
    other_folder(dir);
    same_as_in_memory("long MP3", (dir / "noise.mp3").string());
    slow_reader();
    replaced_file(dir);
    four_minutes(dir);
    std::error_code ec;
    fs::remove_all(dir, ec);
    return failures;
}
