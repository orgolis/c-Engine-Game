// ============================================================================
// sequence — see sequence.h.
// ============================================================================
#include "sequence.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace schizo::editor {

Track& Sequence::add_track(uint64_t entity_id, TrackTarget target) {
    for (Track& t : tracks_)
        if (t.entity_id == entity_id && t.target == target) return t;
    Track t;
    t.entity_id = entity_id;
    t.target    = target;
    tracks_.push_back(std::move(t));
    return tracks_.back();
}

void Sequence::remove_track(size_t index) {
    if (index < tracks_.size()) tracks_.erase(tracks_.begin() + static_cast<long>(index));
}

std::vector<TrackValue> Sequence::evaluate(float time) const {
    std::vector<TrackValue> out;
    out.reserve(tracks_.size());

    const float t = std::clamp(time, 0.0f, duration_);
    for (const Track& tr : tracks_) {
        if (!tr.enabled) continue;
        // An empty track is one the user made but has not authored yet.
        // Contributing 0 would snap the object to the origin the moment a track
        // appears, which reads as the timeline breaking the scene.
        if (tr.curve.empty()) continue;
        out.push_back({tr.entity_id, tr.target, tr.curve.evaluate(t)});
    }
    return out;
}

const char* cue_kind_name(SequenceCue::Kind k) {
    switch (k) {
        case SequenceCue::Camera:  return "Camera";
        case SequenceCue::Event:   return "Event";
        case SequenceCue::Sound:   return "Sound";
        case SequenceCue::Caption: return "Caption";
        case SequenceCue::Dark:    return "Dark";
        case SequenceCue::Light:   return "Light";
        default:                   return "?";
    }
}

void Sequence::set_key(Track& track, float time, float value) {
    for (auto& k : track.curve.keys())
        if (std::fabs(k.time - time) < 1e-3f) { k.value = value; return; }
    track.curve.add({time, value, 0.0f, 0.0f});
}

size_t Sequence::add_cue(const SequenceCue& c) {
    const auto at = std::upper_bound(cues_.begin(), cues_.end(), c.time, [](float t, const SequenceCue& o) { return t < o.time; });
    const auto placed = cues_.insert(at, c);      // (begin() only after it: the list may have moved)
    return static_cast<size_t>(placed - cues_.begin());
}

void Sequence::sort_cues() {
    std::stable_sort(cues_.begin(), cues_.end(), [](const SequenceCue& a, const SequenceCue& b) { return a.time < b.time; });
}

int Sequence::camera_at(float time) const {
    int at = -1;
    for (size_t i = 0; i < cues_.size() && cues_[i].time <= time; ++i) if (cues_[i].kind == SequenceCue::Camera) at = static_cast<int>(i);
    return at;
}

const SequenceCue* Sequence::caption_at(float time) const {
    const SequenceCue* now = nullptr;
    for (size_t i = 0; i < cues_.size() && cues_[i].time <= time; ++i) if (cues_[i].kind == SequenceCue::Caption) now = &cues_[i];
    return now && time < now->time + now->seconds ? now : nullptr;
}

float Sequence::dark_at(float time) const {
    float dark = 0.0f;              // as the last one left it
    for (size_t i = 0; i < cues_.size() && cues_[i].time <= time; ++i) {
        const SequenceCue& c = cues_[i];
        if (c.kind != SequenceCue::Dark && c.kind != SequenceCue::Light) continue;
        // Another one may begin before this one is through.
        float end = time;
        for (size_t k = i + 1; k < cues_.size() && cues_[k].time <= time; ++k)
            if (cues_[k].kind == SequenceCue::Dark || cues_[k].kind == SequenceCue::Light) { end = cues_[k].time; break; }
        const float way = c.seconds > 1e-4f ? std::min((end - c.time) / c.seconds, 1.0f) : 1.0f;
        dark += ((c.kind == SequenceCue::Dark ? 1.0f : 0.0f) - dark) * way;
    }
    return dark;
}

float Sequence::advance(float time, float dt, bool loop) const {
    float t = time + dt;
    if (t <= duration_) return t < 0.0f ? 0.0f : t;

    if (!loop) return duration_;
    // fmod rather than subtracting the duration once: a long dt (a stalled
    // frame, or a debugger pause) would otherwise leave the playhead beyond the
    // end and the sequence would appear frozen.
    const float wrapped = std::fmod(t, duration_);
    return wrapped < 0.0f ? wrapped + duration_ : wrapped;
}

}  // namespace schizo::editor
