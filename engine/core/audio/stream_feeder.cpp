#include "audio/stream_feeder.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>

namespace gws::audio {

namespace {

// Decoded at a time. Small enough that voices take turns quickly and that the thread
// can end soon.
constexpr uint64_t kPieceFrames = 4096;

// How often the thread looks whether a ring has room again. The mixer does not wake it:
// waking a thread can take a lock.
constexpr auto kLookEvery = std::chrono::milliseconds(20);

// A file that is being replaced is not there for a moment. After this many looks (about
// ten seconds) the voice is given up.
constexpr int kOpenTries = 500;

}  // namespace

std::shared_ptr<LongSound> make_long_sound(std::string name, SampleReader& reader, uint64_t frames,
                                           std::function<std::unique_ptr<SampleReader>()> open) {
    auto s = std::make_shared<LongSound>();
    s->name        = std::move(name);
    s->channels    = reader.channels();
    s->sample_rate = reader.sample_rate();
    s->frames      = frames;
    s->open        = std::move(open);
    s->head.resize(static_cast<size_t>(kHeadFrames) * s->channels);
    const uint64_t got = reader.read(s->head.data(), kHeadFrames);
    s->head.resize(static_cast<size_t>(got) * s->channels);
    return got ? s : nullptr;
}

LongVoice* StreamFeeder::add(std::shared_ptr<const LongSound> sound) {
    auto       v    = std::make_unique<LongVoice>(std::move(sound));
    LongVoice* self = v.get();
    {
        std::lock_guard<std::mutex> lock(door_);
        new_.push_back(std::move(v));
        count_.fetch_add(1, std::memory_order_release);
    }
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    wake_.notify_one();
    return self;
}

void StreamFeeder::fill_now() {
    std::lock_guard<std::mutex> work(work_);
    fill_all();
}

void StreamFeeder::stop() {
    {
        std::lock_guard<std::mutex> lock(door_);
        quit_.store(true, std::memory_order_release);
    }
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
    voices_.clear();
    new_.clear();
    count_.store(0, std::memory_order_release);
    quit_.store(false, std::memory_order_release);
}

void StreamFeeder::run() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(door_);
            const auto something = [&] { return quit_.load(std::memory_order_acquire) || !new_.empty(); };
            if (voices() == 0) wake_.wait(lock, something);
            else               wake_.wait_for(lock, kLookEvery, something);
            if (quit_.load(std::memory_order_acquire)) return;
        }
        std::lock_guard<std::mutex> work(work_);
        fill_all();
    }
}

void StreamFeeder::fill_all() {
    // One piece for each voice in turn, so that a voice that has just started does not
    // wait until all the others are full.
    for (bool more = true; more && !quit_.load(std::memory_order_acquire);) {
        sort_out();
        more = false;
        for (auto& v : voices_) more |= fill_piece(*v);
    }
    for (auto& v : voices_) {
        if (v->reader) v->reader->let_go();
        log_late(*v, false);
    }
}

void StreamFeeder::sort_out() {
    {
        std::lock_guard<std::mutex> lock(door_);
        for (auto& v : new_) voices_.push_back(std::move(v));
        new_.clear();
    }
    for (size_t i = 0; i < voices_.size();) {
        if (!voices_[i]->released.load(std::memory_order_acquire)) { ++i; continue; }
        log_late(*voices_[i], true);
        voices_[i] = std::move(voices_.back());
        voices_.pop_back();
        count_.fetch_sub(1, std::memory_order_release);
    }
}

bool StreamFeeder::open(LongVoice& v) {
    const bool again = !v.ring.empty();
    v.ring.resize(static_cast<size_t>(v.ring_frames) * v.sound->channels);
    auto r  = v.sound->open ? v.sound->open() : nullptr;
    bool ok = r != nullptr;
    // The file may be shorter now: go on where a sound of the new length would be.
    if (ok && again && v.file_pos)
        if (const uint64_t length = r->length()) v.file_pos %= length;
    if (ok && v.file_pos) ok = r->seek(v.file_pos);
    if (ok) {
        v.reader = std::move(r);
        return true;
    }
    return give_up_later(v);
}

bool StreamFeeder::give_up_later(LongVoice& v) {
    if (++v.tries >= kOpenTries) {
        spdlog::error("[audio] '{}' cannot be read any more; its voice ends", v.sound->name);
        v.failed.store(true, std::memory_order_release);
    }
    return false;
}

bool StreamFeeder::fill_piece(LongVoice& v) {
    if (v.failed.load(std::memory_order_relaxed)) return false;

    // If the mixer is already further than what is written, this decodes up to it as fast
    // as it can. Nobody reads those frames, so they may go into the ring like any others.
    const uint64_t written = v.written.load(std::memory_order_relaxed);
    const uint64_t end     = v.wanted.load(std::memory_order_acquire) + v.ring_frames;
    if (written >= end) { v.filling = false; return false; }
    // Full it is left alone until a quarter is used up: the file is then needed a few
    // times a second and not all the time.
    if (!v.filling && end - written < v.ring_frames / 4) return false;
    v.filling = true;

    if (!v.reader && !open(v)) return false;
    if (!v.reader->hold()) return give_up_later(v);
    v.tries = 0;

    const uint32_t ch   = v.sound->channels;
    const uint64_t slot = written % v.ring_frames;
    const uint64_t n    = std::min({kPieceFrames, end - written, v.ring_frames - slot});
    const uint64_t got  = v.reader->read(&v.ring[static_cast<size_t>(slot) * ch], n);

    if (v.reader->changed()) {   // what was just read may be half of each: open it anew
        v.reader.reset();
        return false;
    }

    v.file_pos += got;
    if (got < n) {               // the end: from the start again
        if (v.file_pos == 0) {
            v.failed.store(true, std::memory_order_release);
            return false;
        }
        v.length.store(v.file_pos, std::memory_order_release);   // before the frames that come after it
        v.file_pos = 0;
        if (!v.reader->seek(0)) v.reader.reset();
    }
    v.written.store(written + got, std::memory_order_release);
    return true;
}

void StreamFeeder::log_late(LongVoice& v, bool last) {
    const uint64_t late = v.late.load(std::memory_order_relaxed);
    if (late == v.late_logged) return;
    const auto now = std::chrono::steady_clock::now();
    if (!last && now < v.log_after) return;
    v.late_logged = late;
    v.log_after   = now + std::chrono::seconds(1);
    spdlog::warn("[audio] '{}' was not decoded in time: {} frames of silence so far", v.sound->name, late);
}

}  // namespace gws::audio
