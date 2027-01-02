#pragma once

// ====================
// Audio mixer (Stage 6 — Pillar G1)
// ====================
//
// The device-agnostic heart of the audio system: a fixed pool of voices summed
// into an interleaved output block. The game thread enqueues play/stop/param
// commands (lock-free); the audio thread calls mix() once per block, which
// drains the queue then sums every active voice. No locks, no allocation in
// mix() — so it is safe on a real-time audio callback AND testable offline with
// no device at all (just call mix() and inspect the buffer).
//
// A long sound is not in memory: its voice reads from a ring that a thread keeps
// filled (stream_feeder.h). Everything else about such a voice is the same.
//
// Step 1 mixes gain + pitch (resample) + looping. Spatialisation (distance/pan/
// Doppler) lands in Step 3 — voices already carry the position/velocity params.

#include "audio/audio_types.h"
#include "audio/bus.h"
#include "audio/command_queue.h"
#include "audio/stream_feeder.h"

#include <atomic>
#include <vector>
#include <cstdint>

namespace gws::audio {

class Mixer {
public:
    static constexpr uint32_t kMaxVoices = 256;   // acceptance target: 128 concurrent
    // Longest block mix() will process in one pass. Bus scratch is preallocated
    // for this at init(); a larger request is chunked rather than reallocated,
    // because growing a buffer inside a real-time callback is exactly the thing
    // this class promises never to do.
    static constexpr uint32_t kMaxBlockFrames = 2048;

    void init(AudioFormat fmt);
    AudioFormat format() const { return format_; }

    // ---- Setup (NOT real-time-safe; call before/around playback) ----
    // clips_ is reserved so appends don't reallocate while the audio thread
    // reads it; a voice only references a clip after add_clip has returned.
    ClipId      add_clip(Clip clip);
    const Clip* clip(ClipId id) const;
    size_t      clip_count() const { return clips_.size(); }
    // The file of a long sound was replaced: the next voice plays the new one. Those
    // that play now keep what they have. Game thread; the audio thread never looks at
    // the clip of a long voice.
    void        replace_long(ClipId id, std::shared_ptr<const LongSound> sound);

    // ---- Game thread (real-time-safe: lock-free enqueue) ----
    // A voice of a long sound is also handed to the feeder; nothing is read here.
    VoiceId play(ClipId clip, const VoiceParams& p = {});
    void    stop(VoiceId v);
    void    set_voice(VoiceId v, const VoiceParams& p);
    void    set_occlusion(VoiceId v, float occlusion);   // 0 clear … 1 blocked
    void    set_listener(const Listener& l);

    // ---- mix buses (Phase 4.9) ----
    // Reading the table from the game thread mirrors listener(): the audio
    // thread owns the authoritative copy and edits cross via the queue, so a UI
    // fader never races mix(). Bus NAMES and topology (add) are setup-time only.
    const BusGraph& buses() const { return buses_; }
    BusGraph&       buses_setup() { return buses_; }        // add()/rename, not during playback
    void            set_player_volume(BusId b, float v) { buses_.set_player_volume(b, v); }   // 0 .. 1, any thread
    void            set_bus(BusId b, const Bus& value);     // gain/mute/solo, real-time-safe

    /// Post-fader peak of bus b over the last mix() call, for the meter.
    float bus_peak(BusId b) const { return b < kMaxBuses ? bus_peak_[b] : 0.0f; }

    // ---- Audio thread: fill `frames` of interleaved output ----
    void mix(float* out, uint32_t frames);

    // ---- Long sounds ----
    // Fills what the feeder's thread would fill, here and now: call it before mix()
    // where nobody waits for a sound card. At most kMaxBlockFrames per call then.
    void     fill_long_voices() { feeder_.fill_now(); }
    // Long voices that are not freed yet (one that ended is freed a moment later).
    size_t   long_voices() const { return feeder_.voices(); }
    // Frames that were silence because the feeder was late, all voices together.
    uint64_t late_frames() const { return late_frames_.load(std::memory_order_relaxed); }
    // Ends all long voices and the feeder's thread. Only while nobody mixes.
    void     stop_long_voices();

    size_t   active_voices() const { return active_count_; }
    Listener listener()      const { return listener_; }

private:
    struct Voice {
        ClipId      clip   = kInvalidClip;
        VoiceId     id     = kInvalidVoice;
        double      cursor = 0.0;     // fractional frame position (pitch/resample)
        LongVoice*  stream = nullptr; // a long sound: where its frames come from
        uint64_t    looped = 0;       // ... and those of the rounds already played
        VoiceParams params;
        bool        active = false;
        // Occlusion: one-pole lowpass state (per channel) + smoothed amount, so
        // a source moving behind geometry muffles instead of clicking.
        float       occ    = 0.0f;    // smoothed occlusion (tracks params.occlusion)
        float       lp_l   = 0.0f;
        float       lp_r   = 0.0f;
    };

    void drain_commands();
    void start_voice(const Command& c);
    void end_voice(Voice& v);         // the one way a voice ends
    void mix_voice(Voice& v, const Clip& c, float* out, uint32_t frames);
    void mix_block(float* out, uint32_t frames, size_t nbus);

    AudioFormat           format_{};
    std::vector<Clip>     clips_;        // index i ↔ ClipId (i + 1)
    std::vector<Voice>    voices_;       // fixed pool of kMaxVoices
    CommandQueue          queue_;
    Listener              listener_{};
    std::atomic<uint32_t> next_voice_{1};
    size_t                active_count_ = 0;
    BusGraph              buses_{};      // audio-thread-owned bus table
    std::vector<float>    scratch_;      // kMaxBuses * kMaxBlockFrames * channels
    float                 bus_peak_[kMaxBuses]{};
    std::atomic<uint64_t> late_frames_{0};
    StreamFeeder          feeder_;       // last: its thread ends before the rest goes
};

}  // namespace gws::audio
