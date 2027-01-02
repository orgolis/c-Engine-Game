#pragma once

// Drives the AudioEngine directly from the OOP scene's AudioSource /
// AudioListener components — the editor's authoring layer — exactly the way
// lights are synced straight from the OOP scene each frame (main.cpp light
// sync). Keeps a per-entity voice map + a decoded-clip cache; no ECS / bridge
// dependency. (The game runtime drives audio from the ECS via
// gws::audio::AudioScene instead.)

#include "audio/audio_engine.h"
#include "entity.h"
#include "scene.h"
#include "transform.h"
#include "audio_components.h"

#include <spdlog/spdlog.h>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "play_settings.h"
#include "play_subtitles.h"

#include <cstdint>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace schizo::editor {

class EditorAudioDriver {
public:
    explicit EditorAudioDriver(gws::audio::AudioEngine& engine) : engine_(engine) {}

    using OcclusionFn = std::function<float(const glm::vec3& listener, const glm::vec3& source)>;

    // Drive one frame. `listener_fallback` (usually the editor camera) is used
    // when the scene has no active AudioListener entity. `play_mode` lets
    // "Play on Start" sources sound during play without mutating the component.
    void update(scene::Scene* scene, const gws::audio::Listener& listener_fallback,
                const OcclusionFn& occ, float dt, bool play_mode) {
        if (!play_mode) play_subtitles().clear();
        else play_subtitles().update(dt, listener_fallback.position);
        // What the player has set is for the game; while editing everything is as loud as the mixer says.
        // Squared: half of the way sounds about half as loud.
        for (std::size_t i = 0; i < engine_.mixer().buses().count(); ++i) {
            const auto  bus = static_cast<gws::audio::BusId>(i);
            const float v = play_mode ? play_settings().volume(i == 0 ? "volume" : PlaySettings::volume_name(engine_.mixer().buses().bus(bus)->name)) : 1.0f;
            engine_.mixer().set_player_volume(bus, v * v);
        }
        if (!scene || !engine_.running()) return;

        // ---- Listener: first active AudioListener entity, else the fallback ----
        gws::audio::Listener lst = listener_fallback;
        glm::vec3 listener_pos = lst.position;
        // Both loops visit only entities with the component they look for,
        // in scene order (so "first active listener" still means the same
        // one). They walked the whole scene, twice, every frame.
        for (const auto& e : scene->EntitiesWithAny<scene::AudioListenerComponent>()) {
            if (!e || !e->IsActiveInHierarchy()) continue;
            auto al = e->GetComponent<scene::AudioListenerComponent>();
            if (al && al->IsActive()) {
                auto t = e->GetTransform();
                const glm::vec3 pos = t->GetWorldPosition();
                const glm::quat rot = t->GetWorldRotation();
                lst.position    = pos;
                lst.forward     = rot * glm::vec3(0.0f, 0.0f, -1.0f);
                lst.up          = rot * glm::vec3(0.0f, 1.0f, 0.0f);
                lst.master_gain = al->GetMasterGain();
                lst.velocity    = track_vel(listener_last_, e->GetId(), pos, dt);
                listener_pos    = pos;
                break;   // first active listener wins
            }
        }
        engine_.set_listener(lst);

        // ---- Sources ----
        seen_.clear();
        for (const auto& e : scene->EntitiesWithAny<scene::AudioSourceComponent>()) {
            if (!e) continue;
            auto src = e->GetComponent<scene::AudioSourceComponent>();
            if (!src) continue;
            const uint32_t key = e->GetId();
            const bool want_play =
                e->IsActiveInHierarchy() && (src->IsPlaying() || (play_mode && src->PlayOnStart()));
            const auto it = voices_.find(key);
            if (!want_play) {
                if (it != voices_.end()) { engine_.stop(it->second); voices_.erase(it); play_subtitles().ended(key); }
                continue;
            }
            seen_.insert(key);
            const glm::vec3 pos = e->GetTransform()->GetWorldPosition();
            gws::audio::VoiceParams p;
            p.gain     = src->GetVolume();
            p.pitch    = src->GetPitch();
            p.radius   = src->GetRadius();
            p.looping  = src->IsLooping();
            p.spatial  = src->IsSpatial();
            // Name -> BusId every frame. Cheap (a handful of buses, a string
            // compare) and it means renaming or adding a bus in the mixer takes
            // effect on already-playing sources without a reload. An unknown
            // name resolves to Master, so a typo is audible on the wrong fader
            // rather than silent.
            {
                const gws::audio::BusId b = engine_.mixer().buses().find(src->GetBus());
                p.bus = (b == gws::audio::kInvalidBus) ? gws::audio::kMasterBus : b;
            }
            p.position = pos;
            p.velocity = track_vel(source_last_, key, pos, dt);
            if (p.spatial && occ) p.occlusion = occ(listener_pos, pos);
            if (it == voices_.end()) {
                // Already known bad, and still pointing at the same file: skip
                // silently. Without this the load is retried and the warning
                // logged EVERY frame.
                const auto fit = failed_clip_.find(key);
                if (fit != failed_clip_.end() && fit->second == src->GetClipPath()) {
                    src->SetPlaying(false);
                    continue;
                }
                const gws::audio::ClipId clip = clip_for(*src);
                if (clip == gws::audio::kInvalidClip) {
                    spdlog::warn("[audio] entity {}: no playable clip '{}' — set a valid audio file",
                                 key, src->GetClipPath());
                    failed_clip_[key] = src->GetClipPath();
                    src->SetPlaying(false);
                    continue;
                }
                failed_clip_.erase(key);   // a path that now loads is no longer bad
                const gws::audio::VoiceId v = engine_.play(clip, p);
                if (v != gws::audio::kInvalidVoice) {
                    voices_[key] = v;
                    if (play_mode) play_subtitles().began(key, src->GetClipPath(), p.spatial ? &pos : nullptr, p.radius, p.pitch, p.looping);
                    spdlog::info("[audio] entity {} playing '{}' (gain {:.2f}, radius {:.1f}, {})",
                                 key, src->GetClipPath(), p.gain, p.radius,
                                 p.spatial ? "spatial" : "2D");
                } else {
                    spdlog::warn("[audio] entity {}: mixer returned no voice (pool full?)", key);
                }
            } else {
                engine_.set_voice(it->second, p);   // live param update
            }
        }
        // Release voices whose source stopped / was removed this frame.
        for (auto it = voices_.begin(); it != voices_.end();) {
            if (!seen_.count(it->first)) { engine_.stop(it->second); play_subtitles().ended(it->first); it = voices_.erase(it); }
            else ++it;
        }
    }

    /// A sound file once, at a place of the world or everywhere.
    void once(const std::string& written, const glm::vec3* at) {
        play_subtitles().began(play_subtitles().next_key(), written, at, 40.0f);
        if (!engine_.running()) return;
        const std::string file = sound_for_language(written);
        const auto [it, fresh] = lines_.try_emplace(file, gws::audio::kInvalidClip);
        if (fresh && (it->second = engine_.load_file(file)) == gws::audio::kInvalidClip) spdlog::warn("[audio] '{}' cannot be played", file);
        if (it->second == gws::audio::kInvalidClip) return;
        gws::audio::VoiceParams p;
        p.spatial = at != nullptr;
        if (at) { p.position = *at; p.radius = 40.0f; }
        engine_.play(it->second, p);
    }

    /// A line of a dialogue: the one before it stops. "": silence.
    void say(const std::string& written) {
        const std::string file = sound_for_language(written);
        if (said_ != gws::audio::kInvalidVoice) engine_.stop(said_);
        said_ = gws::audio::kInvalidVoice;
        if (file.empty() || !engine_.running()) return;
        const auto [it, fresh] = lines_.try_emplace(file, gws::audio::kInvalidClip);
        if (fresh && (it->second = engine_.load_file(file)) == gws::audio::kInvalidClip) spdlog::warn("[audio] dialogue: '{}' cannot be played", file);
        if (it->second == gws::audio::kInvalidClip) return;
        gws::audio::VoiceParams p;
        p.spatial = false;
        said_ = engine_.play(it->second, p);
    }

private:
    glm::vec3 track_vel(std::unordered_map<uint32_t, glm::vec3>& last,
                        uint32_t key, const glm::vec3& pos, float dt) {
        glm::vec3 v(0.0f);
        const auto it = last.find(key);
        if (it != last.end() && dt > 0.0f) v = (pos - it->second) / dt;
        last[key] = pos;
        return v;
    }

    // Resolve a source's clip by GUID, decoding the file once and caching it.
    gws::audio::ClipId clip_for(scene::AudioSourceComponent& src) {
        uint64_t guid = src.GetClipGuid();
        if (!guid || src.GetClipPath().empty()) return gws::audio::kInvalidClip;
        const std::string file = sound_for_language(src.GetClipPath());
        if (file != src.GetClipPath()) guid ^= std::hash<std::string>{}(file);       // the same sound in another language
        const auto it = clips_.find(guid);
        if (it != clips_.end()) return it->second;   // may be a cached failure
        const gws::audio::ClipId clip = engine_.load_file(file);
        if (clip == gws::audio::kInvalidClip)
            spdlog::warn("[audio] failed to load clip: {}", file);
        clips_[guid] = clip;   // cache success OR failure (don't retry every frame)
        return clip;
    }

    gws::audio::AudioEngine&                            engine_;
    std::unordered_map<uint64_t, gws::audio::ClipId>   clips_;
    std::unordered_map<uint32_t, gws::audio::VoiceId>  voices_;
    std::unordered_map<uint32_t, glm::vec3>            source_last_;
    std::unordered_map<uint32_t, glm::vec3>            listener_last_;
    std::unordered_set<uint32_t>                       seen_;
    std::unordered_map<std::string, gws::audio::ClipId> lines_;      // of dialogues, by file
    gws::audio::VoiceId                                said_ = gws::audio::kInvalidVoice;
    /// Entity -> the clip path that already failed to load for it. SetPlaying(false)
    /// was supposed to stop the retry, but want_play is
    /// `IsPlaying() || (play_mode && PlayOnStart())` -- so PlayOnStart re-armed it
    /// every single frame, and the warning logged at frame rate. Remembering the
    /// failed path stops both the retry and the spam, while still re-trying once
    /// if the user points the source at a different file.
    std::unordered_map<uint32_t, std::string>          failed_clip_;
};

}  // namespace schizo::editor
