#pragma once

// ====================
// Stream feeder
// ====================
//
// Keeps the voices of long sounds supplied. A thread of its own decodes for each of
// them, one second ahead, into a ring that the mixer reads from.
//
// The mixer never waits for this thread: all they share are a few counters. A frame
// that is not there yet is silence, the voice moves on as if it had been there, and so
// it is at the right place again as soon as the thread has caught up.
//
// Frames are counted from the start of the VOICE and go on over the loop point: frame
// `length` is the sound's first one again. The thread always reads on from the start,
// whether the voice loops or not. If it does not, the mixer stops at the end and the
// rest is thrown away; if looping is switched on or off meanwhile, nothing has to be
// decoded again.

#include "audio/long_sound.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace gws::audio {

/// One voice of a long sound, shared by the mixer and the feeder.
struct LongVoice {
    static constexpr uint64_t kUnknown = ~0ull;

    explicit LongVoice(std::shared_ptr<const LongSound> s)
        : sound(std::move(s)), ring_frames(sound->sample_rate), written(sound->head_frames()),
          file_pos(sound->head_frames()) {}

    const std::shared_ptr<const LongSound> sound;
    const uint64_t                         ring_frames;   // one second
    std::vector<float>                     ring;          // frame n is at n % ring_frames

    // Written by the feeder.
    std::atomic<uint64_t> written;               // all frames before this one are there
    std::atomic<uint64_t> length{kUnknown};      // known before the first frame after the end is there
    std::atomic<bool>     failed{false};         // nothing more will come

    // Written by the mixer.
    std::atomic<uint64_t> wanted{0};             // no frame before this one is read again
    std::atomic<uint64_t> late{0};               // frames that were silence because they were not there
    std::atomic<bool>     released{false};       // the mixer does not touch this voice any more

    /// Mixer: frame n, or null if it is not there. `ready` is `written`, read once per block.
    const float* frame(uint64_t n, uint64_t ready) const {
        if (n < sound->head_frames()) return &sound->head[n * sound->channels];
        if (n >= ready) return nullptr;
        return &ring[(n % ring_frames) * sound->channels];
    }

    // The feeder's own.
    std::unique_ptr<SampleReader> reader;
    uint64_t                      file_pos;       // where the reader is in the sound
    bool                          filling = false;   // until the ring is full
    int                           tries = 0;      // failed openings in a row
    uint64_t                      late_logged = 0;
    std::chrono::steady_clock::time_point log_after{};
};

class StreamFeeder {
public:
    StreamFeeder() = default;
    ~StreamFeeder() { stop(); }
    StreamFeeder(const StreamFeeder&)            = delete;
    StreamFeeder& operator=(const StreamFeeder&) = delete;

    /// Game thread: a new voice. It belongs to the feeder, which frees it once it is
    /// `released`. Starts the thread if there is none yet; does not wait for decoding.
    LongVoice* add(std::shared_ptr<const LongSound> sound);

    /// Fills every ring here and now. For mixing without a device, which asks for the
    /// next block faster than any thread could follow.
    void fill_now();

    /// Ends the thread and frees all voices. Only while nobody mixes.
    void stop();

    /// Voices that are not freed yet.
    size_t voices() const { return count_.load(std::memory_order_acquire); }

private:
    void run();
    void fill_all();                  // with work_ held
    void sort_out();                  // takes in the new voices, frees the released ones
    bool fill_piece(LongVoice& v);    // true = there may be more to do
    bool open(LongVoice& v);
    bool give_up_later(LongVoice& v);  // the file is not there; always false
    void log_late(LongVoice& v, bool last);

    std::mutex                              work_;    // held while decoding
    std::vector<std::unique_ptr<LongVoice>> voices_;

    std::mutex                              door_;    // held for a moment only; the game thread takes it
    std::vector<std::unique_ptr<LongVoice>> new_;
    std::condition_variable                 wake_;

    std::thread         thread_;
    std::atomic<bool>   quit_{false};
    std::atomic<size_t> count_{0};
};

}  // namespace gws::audio
