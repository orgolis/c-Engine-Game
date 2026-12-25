#include "audio/audio_engine.h"
#include "audio/sound_file.h"

#include <miniaudio.h>      // declarations only — impl lives in the miniaudio lib
#include <spdlog/spdlog.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace gws::audio {

struct AudioEngine::Impl {
    ma_device device{};
    bool      device_inited = false;

    struct LongFile { std::string path; FileStamp stamp; };
    std::unordered_map<ClipId, LongFile> long_files;   // the clips that are not in memory
};

static std::shared_ptr<LongSound> long_sound_of(const std::string& path, SampleReader& reader, uint64_t frames) {
    // Every voice opens the file for itself, in this format even if a later file has another.
    return make_long_sound(path, reader, frames, [path, ch = reader.channels(), rate = reader.sample_rate()] {
        return open_sound_file(path, ch, rate);
    });
}

AudioEngine::AudioEngine() : impl_(std::make_unique<Impl>()) {}
AudioEngine::~AudioEngine() { shutdown(); }

// Real-time audio callback (miniaudio's audio thread). pUserData is the Mixer.
static void data_callback(ma_device* dev, void* out, const void* /*in*/, ma_uint32 frames) {
    auto* mixer = static_cast<Mixer*>(dev->pUserData);
    if (mixer) mixer->mix(static_cast<float*>(out), frames);
}

void AudioEngine::init_offline(AudioFormat fmt) {
    impl_->long_files.clear();
    mixer_.init(fmt);
    running_ = false;
}

bool AudioEngine::init(AudioFormat fmt) {
    impl_->long_files.clear();      // the mixer forgets its clips
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format   = ma_format_f32;
    cfg.playback.channels = fmt.channels;
    cfg.sampleRate        = fmt.sample_rate;
    cfg.dataCallback      = data_callback;
    cfg.pUserData         = &mixer_;

    if (ma_device_init(nullptr, &cfg, &impl_->device) != MA_SUCCESS) {
        spdlog::warn("[audio] no playback device (headless?); offline mixer still available");
        mixer_.init(fmt);
        return false;
    }
    impl_->device_inited = true;

    // The device may negotiate a different rate/channel count — match the mixer
    // to what we will actually be asked to fill. (Done before ma_device_start,
    // so the callback never fires against an unconfigured mixer.)
    const AudioFormat actual{ impl_->device.sampleRate,
                              static_cast<uint32_t>(impl_->device.playback.channels) };
    mixer_.init(actual);

    if (ma_device_start(&impl_->device) != MA_SUCCESS) {
        spdlog::error("[audio] ma_device_start failed");
        ma_device_uninit(&impl_->device);
        impl_->device_inited = false;
        return false;
    }
    running_ = true;
    spdlog::info("[audio] device started: {} Hz, {} ch, {} voices",
                 actual.sample_rate, actual.channels, Mixer::kMaxVoices);
    return true;
}

void AudioEngine::shutdown() {
    if (impl_ && impl_->device_inited) {
        ma_device_uninit(&impl_->device);   // stops + joins the audio thread
        impl_->device_inited = false;
    }
    mixer_.stop_long_voices();              // nobody mixes any more
    running_ = false;
}

ClipId AudioEngine::load_file(const std::string& path, bool whole) {
    // Keep the file's own channel count + sample rate (the mixer resamples per voice).
    FileStamp  stamp;
    const auto reader = open_sound_file(path, 0, 0, &stamp);
    if (!reader) {
        spdlog::error("[audio] failed to decode '{}'", path);
        return kInvalidClip;
    }

    Clip clip;
    clip.channels    = reader->channels();
    clip.sample_rate = reader->sample_rate();

    const uint64_t frames = whole ? 0 : reader->length();
    if (frames > static_cast<uint64_t>(kLongSoundSeconds) * clip.sample_rate) {
        const std::string full  = whole_path(path);      // it is opened again while it plays
        const auto        sound = long_sound_of(full, *reader, frames);
        if (!sound) return kInvalidClip;
        clip.long_sound  = sound;
        clip.long_frames = sound->frames;
        spdlog::info("[audio] opened '{}': {} frames, {} ch, {} Hz, decoded while it plays",
                     path, clip.frames(), clip.channels, clip.sample_rate);
        const ClipId id = mixer_.add_clip(std::move(clip));
        impl_->long_files[id] = {full, stamp};
        return id;
    }

    // In chunks: the length may be unknown.
    constexpr uint64_t kChunkFrames = 4096;
    std::vector<float> buf(static_cast<size_t>(kChunkFrames) * clip.channels);
    for (;;) {
        const uint64_t read = reader->read(buf.data(), kChunkFrames);
        if (read > 0)
            clip.samples.insert(clip.samples.end(), buf.begin(),
                                buf.begin() + static_cast<std::ptrdiff_t>(read * clip.channels));
        if (read < kChunkFrames) break;
    }

    if (clip.samples.empty()) {
        spdlog::warn("[audio] '{}' decoded to 0 frames", path);
        return kInvalidClip;
    }
    spdlog::info("[audio] loaded '{}': {} frames, {} ch, {} Hz",
                 path, clip.frames(), clip.channels, clip.sample_rate);
    return mixer_.add_clip(std::move(clip));
}

VoiceId AudioEngine::play(ClipId clip, const VoiceParams& p) {
    // The first moment of a long sound is in memory and the rest comes from the file: if
    // the file was replaced, both have to be of the new one.
    const auto it = impl_->long_files.find(clip);
    if (it != impl_->long_files.end()) {
        const FileStamp now = stamp_of(it->second.path);
        if (now != FileStamp{} && now != it->second.stamp) {
            FileStamp stamp;
            if (const auto reader = open_sound_file(it->second.path, 0, 0, &stamp))
                if (auto sound = long_sound_of(it->second.path, *reader, reader->length())) {
                    mixer_.replace_long(clip, std::move(sound));
                    it->second.stamp = stamp;
                    spdlog::info("[audio] '{}' has changed: opened again", it->second.path);
                }
        }
    }
    return mixer_.play(clip, p);
}

void AudioEngine::render_offline(float* out, uint32_t frames) {
    // Nobody waits for a sound card here, so the rings are filled between the blocks.
    while (mixer_.long_voices() > 0 && frames > Mixer::kMaxBlockFrames) {
        mixer_.fill_long_voices();
        mixer_.mix(out, Mixer::kMaxBlockFrames);
        out    += static_cast<size_t>(Mixer::kMaxBlockFrames) * mixer_.format().channels;
        frames -= Mixer::kMaxBlockFrames;
    }
    if (mixer_.long_voices() > 0) mixer_.fill_long_voices();
    mixer_.mix(out, frames);
}

}  // namespace gws::audio
