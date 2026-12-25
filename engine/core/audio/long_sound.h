#pragma once

// ====================
// Long sounds
// ====================
//
// Music does not fit in memory the way a footstep does: four minutes of stereo are
// about 90 MB once they are decoded. A long sound therefore stays in its file. Only
// its first moment is in memory, so that a voice can start at once; everything after
// that is decoded while it plays, a second ahead (stream_feeder.h).

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gws::audio {

/// Reads one sound from its start to its end. Every voice has one of its own, so that
/// two voices of the same file can be at different places in it.
class SampleReader {
public:
    virtual ~SampleReader() = default;
    virtual uint32_t channels() const = 0;
    virtual uint32_t sample_rate() const = 0;
    /// All the frames there are. For an MP3 this goes through the whole file.
    virtual uint64_t length() = 0;
    /// Reads `frames` interleaved frames. Fewer than asked for means: that was the end.
    virtual uint64_t read(float* out, uint64_t frames) = 0;
    virtual bool     seek(uint64_t frame) = 0;

    // A file that is open cannot be replaced on Windows. So the feeder lets go of it
    // whenever it has read enough for a while; the reader stays where it is.
    virtual void let_go() {}
    /// Takes the file again before the next read. False = not possible just now.
    virtual bool hold() { return true; }
    /// Is it another file by now, or was it written into? Then this reader is of no use.
    virtual bool changed() const { return false; }
};

/// A sound that is decoded while it plays. Never changed once a voice can use it; a
/// file that was replaced gets a new one.
struct LongSound {
    std::string        name;               // for the log
    uint32_t           channels    = 2;
    uint32_t           sample_rate = 48000;
    uint64_t           frames      = 0;    // the whole length, as the file states it
    std::vector<float> head;               // the first moment, interleaved
    /// Opens the sound once more, at its start, with the channels and the rate above.
    /// Called on the feeder's thread. Null = it cannot be opened just now.
    std::function<std::unique_ptr<SampleReader>()> open;

    uint64_t head_frames() const { return channels ? head.size() / channels : 0; }
};

/// What is longer than this is not decoded into memory.
inline constexpr uint32_t kLongSoundSeconds = 10;
/// The first moment: half a second at 48 kHz.
inline constexpr uint32_t kHeadFrames = 24000;

/// Makes a long sound of what `reader` reads (from its start on). Null if that is nothing.
/// `frames` is its length: asking the reader for it can take a while.
std::shared_ptr<LongSound> make_long_sound(std::string name, SampleReader& reader, uint64_t frames,
                                           std::function<std::unique_ptr<SampleReader>()> open);

}  // namespace gws::audio
