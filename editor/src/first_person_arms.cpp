#include "first_person_arms.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <spdlog/spdlog.h>

#include "ecs/gameplay_weapons.h"

namespace schizo::editor {
namespace {

// The same bone on the other side: hand.R -> hand.L, RightHand -> LeftHand.
std::string mirrored(std::string name) {
    for (auto [a, b] : {std::pair<const char*, const char*>{".R", ".L"}, {"_R", "_L"}, {"Right", "Left"}, {"right", "left"}, {"_r", "_l"}})
        if (const size_t at = name.rfind(a); at != std::string::npos) return name.replace(at, std::strlen(a), b);
    return name;
}

// The clip that a list such as "idle=00_Idle,aim=05_Aim_Rifle" has for a state.
std::string clip_named(const std::string& clips, const std::string& state) {
    size_t at = 0;
    while (at < clips.size()) {
        const size_t end = clips.find(',', at);
        const std::string item = clips.substr(at, end == std::string::npos ? std::string::npos : end - at);
        const size_t eq = item.find('=');
        if (eq != std::string::npos && item.substr(0, eq) == state) return item.substr(eq + 1);
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return {};
}

}  // namespace

bool FirstPersonArms::use(const std::string& path, gws::renderer::gpu::VulkanDevice* device, gws::renderer::gpu::MaterialPool* pool, gws::renderer::gpu::TextureManager* textures) {
    if (path_ != path) {
        clear();
        path_ = path;
    }
    if (!tried_) {
        std::string error;
        actor_ = ImportedSkinnedActor::create_when_read(device, pool, textures, path, 0.0f, waiting_, error);
        if (waiting_) return false;
        tried_ = true;
        if (!actor_) {
            spdlog::error("[fp-arms] '{}' failed to load: {}", path, error);
            return false;
        }
        const auto arm_of = [&](int hand) {
            const int fore = hand >= 0 ? actor_->bone_parent(hand) : -1;
            return Arm{fore >= 0 ? actor_->bone_parent(fore) : -1, fore, hand};
        };
        int hand = actor_->find_bone("hand.R");
        if (hand < 0) hand = actor_->find_bone("RightHand");
        right_ = arm_of(hand);
        if (hand >= 0) left_ = arm_of(actor_->find_bone(mirrored(actor_->bone_name(hand))));
        head_ = actor_->find_bone("head");
        if (head_ < 0) head_ = actor_->find_bone("Head");
        // The eye is where the head is. The neck and the collar would stand in front of it.
        actor_->show_only_arms({right_.upper, left_.upper}, head_);
        spdlog::info("[fp-arms] '{}': right arm {}/{}/{}, left {}/{}/{}, head {}", path, right_.upper, right_.fore, right_.hand,
                     left_.upper, left_.fore, left_.hand, head_);
    }
    return actor_ && right_.hand >= 0 && right_.upper >= 0;
}

void FirstPersonArms::animate(const ecs::WeaponDef& gun, const std::string& clips, bool fired, bool reload_started, float dt) {
    // <state>_<weapon id>, then <state>_<hold>, then <state>.
    const std::string hold = gun.hold.empty() ? std::string("rifle") : gun.hold;
    const auto pick = [&](const std::string& state, const char* last) {
        for (const std::string& key : {state + "_" + gun.id, state + "_" + hold, std::string(last)})
            if (const std::string name = clip_named(clips, key); !name.empty())
                if (const int c = actor_->find_clip(name); c >= 0) return c;
        return -1;
    };
    if (const std::string now = gun.id + "|" + hold; held_ != now) {
        held_ = now;
        aim_ = pick("aim", hold == "melee" ? "idle" : "aim");
        fire_ = pick("fire", hold == "melee" ? "" : "fire");
        reload_ = pick("reload", "reload");
        if (aim_ >= 0) actor_->play(aim_, true, 0.0f);
    }
    if (fired && fire_ >= 0) actor_->play(fire_, false, 0.02f, 1.0f, true);
    else if (reload_started && reload_ >= 0) actor_->play(reload_, false, 0.1f, 1.0f, true);
    else if (actor_->finished() && aim_ >= 0) actor_->play(aim_, true, 0.15f);
    actor_->advance(dt);
}

void FirstPersonArms::hold(const ecs::WeaponDef& gun, const ImportedSkinnedActor& drawn, const glm::mat4& eye, bool say_where) {
    // The body turns with the eye. Its right hand goes to where it holds the gun (the gun's
    // `grip`), the left to where its clip has it, seen from the gun (on a rifle: the front grip).
    actor_->set_model(glm::mat4(1.0f));
    const glm::vec3 head = head_ >= 0 ? glm::vec3(actor_->bone_world(head_)[3]) : glm::vec3(0.0f, 1.6f, 0.0f);
    // The eye is a little behind the head: so the shoulders come forward, and the hands reach a
    // rifle's front grip as they do when it is shouldered. The model faces +Z.
    static const glm::vec3 eye_off = [] {
        glm::vec3 v(0.0f, 0.06f, -0.08f);
        if (const char* e = std::getenv("GWS_TEST_FP_EYE")) std::sscanf(e, "%f,%f,%f", &v.x, &v.y, &v.z);
        return v;
    }();
    const glm::vec3 at_eye = head + eye_off;
    // A long gun is held bladed: the body turned so that the left shoulder comes forward (a
    // pistol: nearly square).
    static const float blade_rifle = [] {
        const char* e = std::getenv("GWS_TEST_FP_BLADE");
        return e ? static_cast<float>(std::atof(e)) : 30.0f;
    }();
    const bool  rifle = gun.hold.empty() || gun.hold == "rifle";
    const float blade = rifle ? blade_rifle : gun.hold == "pistol" ? 8.0f : 0.0f;
    actor_->set_model(eye * glm::rotate(glm::mat4(1.0f), glm::radians(-blade), glm::vec3(0, 1, 0)) *
                      glm::rotate(glm::mat4(1.0f), glm::radians(180.0f), glm::vec3(0, 1, 0)) *
                      glm::translate(glm::mat4(1.0f), -at_eye));
    // The gun as drawn: how its `weapon` bone moves (a kick, a reload's tilt, a sword's swing)
    // takes the hands along.
    const int       weapon_bone = drawn.find_bone("weapon");
    const glm::mat4 held = weapon_bone >= 0 ? drawn.bone_skin(weapon_bone) : drawn.model();
    // The gun's root, seen from the bone that holds it, and where that bone sits on the hand.
    const int       socket = actor_->find_bone(gun.grip_bone.empty() ? std::string("weapon_socket") : gun.grip_bone);
    const glm::mat4 grip = glm::translate(glm::mat4(1.0f), gun.grip_pos) * glm::mat4_cast(glm::quat(glm::radians(gun.grip_rot)));
    const glm::mat4 socket_in_hand =
        socket >= 0 ? glm::inverse(actor_->bone_world(right_.hand)) * actor_->bone_world(socket) : glm::mat4(1.0f);
    const glm::mat4 hand_r = held * glm::inverse(grip) * glm::inverse(socket_in_hand);
    // The left hand: where the clip has it, seen from a gun in the right hand.
    const glm::mat4 gun_in_clip = actor_->bone_world(right_.hand) * socket_in_hand * grip;
    glm::mat4       hand_l = held * glm::inverse(gun_in_clip) * (left_.hand >= 0 ? actor_->bone_world(left_.hand) : glm::mat4(1.0f));
    // GWS_TEST_FP_SUPPORT=1: the wrist at the gun's support grip, not where the clip holds it.
    static const bool to_support = std::getenv("GWS_TEST_FP_SUPPORT") != nullptr;
    if (rifle && to_support)
        if (const int grip_l = drawn.find_bone("support_grip"); grip_l >= 0)
            hand_l[3] = glm::vec4(glm::vec3(drawn.bone_world(grip_l)[3]), 1.0f);

    const glm::mat3 turned(eye);
    ImportedSkinnedActor::ArmTarget arms[2];
    arms[0] = {right_.upper, right_.fore, right_.hand, hand_r, turned * glm::normalize(glm::vec3(0.5f, -1.0f, 0.25f))};
    int count = 1;
    if (gun.hold != "melee" && left_.hand >= 0 && left_.upper >= 0)
        arms[count++] = {left_.upper, left_.fore, left_.hand, hand_l, turned * glm::normalize(glm::vec3(-0.5f, -1.0f, 0.25f))};
    actor_->bend_arms(arms, count);
    // Behind the eye and below it: seen from the shoulders that is away from the picture.
    actor_->put_rest_at(glm::vec3(eye * glm::vec4(0.0f, -0.3f, 0.3f, 1.0f)));

    if (!say_where) return;
    const glm::mat4 to_eye = glm::inverse(eye);   // x right, y up, -z ahead
    const auto at = [&](const glm::mat4& m) { return glm::vec3(to_eye * m[3]); };
    const glm::vec3 g = at(held), shoulder = at(actor_->bone_world(right_.upper));
    const glm::vec3 want_r = at(hand_r), is_r = at(actor_->bone_world(right_.hand)), want_l = at(hand_l);
    const glm::vec3 is_l = left_.hand >= 0 ? at(actor_->bone_world(left_.hand)) : glm::vec3(0.0f);
    spdlog::info("[test] arms: gun ({:.2f},{:.2f},{:.2f}) shoulder R ({:.2f},{:.2f},{:.2f}) hand R target ({:.2f},{:.2f},{:.2f}) "
                 "at ({:.2f},{:.2f},{:.2f}) | hand L target ({:.2f},{:.2f},{:.2f}) at ({:.2f},{:.2f},{:.2f}) | eye model ({:.2f},{:.2f},{:.2f})",
                 g.x, g.y, g.z, shoulder.x, shoulder.y, shoulder.z, want_r.x, want_r.y, want_r.z, is_r.x, is_r.y, is_r.z,
                 want_l.x, want_l.y, want_l.z, is_l.x, is_l.y, is_l.z, at_eye.x, at_eye.y, at_eye.z);
}

}  // namespace schizo::editor
