// The tracks of a cutscene put on the objects of a scene: the same in the Timeline and in a game.
#include "play_sequences.h"

#include "entity.h"
#include "scene.h"
#include "transform.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace schizo::editor {

glm::vec3 track_angles(const glm::quat& q) {
    const glm::vec3 ahead = q * glm::vec3(0.0f, 0.0f, -1.0f), right = q * glm::vec3(1.0f, 0.0f, 0.0f), up = q * glm::vec3(0.0f, 1.0f, 0.0f);
    const float pitch = std::asin(std::clamp(ahead.y, -1.0f, 1.0f));
    // Straight up or down, yaw and roll are the same turn: all of it is yaw.
    if (std::fabs(ahead.y) > 0.99999f) return {glm::degrees(std::atan2(-right.z, right.x)), glm::degrees(pitch), 0.0f};
    return {glm::degrees(std::atan2(-ahead.x, -ahead.z)), glm::degrees(pitch), glm::degrees(std::atan2(right.y, up.y))};
}

void apply_tracks(const Sequence& seq, float time, scene::Scene& scene, const glm::vec3& shift, std::vector<std::uint64_t>* moved) {
    // All channels of an object together: a turn has three, and one alone says nothing of the others.
    std::vector<std::uint64_t> done;
    const auto values = seq.evaluate(time);
    for (const TrackValue& first : values) {
        if (std::find(done.begin(), done.end(), first.entity_id) != done.end()) continue;
        done.push_back(first.entity_id);
        const auto object = scene.GetEntityByPermanentId(first.entity_id);
        if (!object) continue;
        auto* t = object->GetTransform();
        const glm::vec3 off = object->GetParent() ? glm::vec3(0.0f) : shift;      // the curves are in the scene's own places
        glm::vec3 p = t->GetLocalPosition(), turn = track_angles(t->GetLocalRotation());
        bool moves = false, turns = false;
        for (const TrackValue& v : values) {
            if (v.entity_id != first.entity_id) continue;
            switch (v.target) {
                case TrackTarget::PositionX: p.x = v.value + off.x; moves = true; break;
                case TrackTarget::PositionY: p.y = v.value + off.y; moves = true; break;
                case TrackTarget::PositionZ: p.z = v.value + off.z; moves = true; break;
                case TrackTarget::RotationYaw:   turn.x = v.value; turns = true; break;
                case TrackTarget::RotationPitch: turn.y = v.value; turns = true; break;
                case TrackTarget::RotationRoll:  turn.z = v.value; turns = true; break;
                case TrackTarget::ScaleUniform:  t->SetLocalScale(glm::vec3(v.value)); break;
                default: break;
            }
        }
        if (moves) t->SetLocalPosition(p);
        if (turns) t->SetLocalRotation(glm::angleAxis(glm::radians(turn.x), glm::vec3(0, 1, 0)) * glm::angleAxis(glm::radians(turn.y), glm::vec3(1, 0, 0)) *
                                       glm::angleAxis(glm::radians(turn.z), glm::vec3(0, 0, 1)));
        if (moved) moved->push_back(first.entity_id);
    }
}

}  // namespace schizo::editor
