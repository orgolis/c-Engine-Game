#include "transform.h"
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/quaternion.hpp>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cmath>

namespace schizo::scene {

// ============================================================================
// Transform Implementation
// ============================================================================

namespace {
// Starts at 1 so a stamp of 0 never occurs.
std::atomic<uint64_t> g_change_stamp{1};
}  // namespace

uint64_t Transform::NextChangeStamp() {
    return g_change_stamp.fetch_add(1, std::memory_order_relaxed);
}
uint64_t Transform::ChangeStampCounter() {
    return g_change_stamp.load(std::memory_order_relaxed);
}

Transform::Transform() = default;

Transform::~Transform() {
    // Detach from parent so the parent's children_ list doesn't keep a
    // dangling pointer.
    if (parent_) {
        auto& siblings = parent_->children_;
        siblings.erase(std::remove(siblings.begin(), siblings.end(), this),
                       siblings.end());
        parent_ = nullptr;
    }
    // Orphan our own children — their parent pointer would otherwise dangle.
    for (Transform* child : children_) {
        if (child) {
            child->parent_ = nullptr;
            child->change_stamp_ = NextChangeStamp();   // its world matrix just changed
        }
    }
    children_.clear();
}

void Transform::SetLocalPosition(const glm::vec3& position) {
    if (local_position_ != position) {
        local_position_ = position;
        change_stamp_ = NextChangeStamp();
        MarkDirty();
    }
}

void Transform::SetLocalRotation(const glm::quat& rotation) {
    if (local_rotation_ != rotation) {
        // One that is a rotation already stays as it is, to the last bit: Stop
        // puts back what it noted, and normalizing twice is not the same as once.
        const bool unit = std::abs(glm::dot(rotation, rotation) - 1.0f) < 1e-6f;
        local_rotation_ = unit ? rotation : glm::normalize(rotation);
        change_stamp_ = NextChangeStamp();
        MarkDirty();
    }
}

void Transform::SetLocalScale(const glm::vec3& scale) {
    if (local_scale_ != scale) {
        local_scale_ = scale;
        change_stamp_ = NextChangeStamp();
        MarkDirty();
    }
}

glm::vec3 Transform::GetWorldPosition() const {
    return glm::vec3(GetWorldMatrix()[3]);
}

glm::quat Transform::GetWorldRotation() const {
    const glm::vec3 scale = GetWorldScale();
    // Flat: its matrix does not say any more how it is turned.
    if (std::min({scale.x, scale.y, scale.z}) < 1e-12f)
        return parent_ ? parent_->GetWorldRotation() * local_rotation_ : local_rotation_;
    glm::mat3 turned(GetWorldMatrix());
    turned[0] /= scale.x;
    turned[1] /= scale.y;
    turned[2] /= scale.z;
    // Mirrored, that is no turn, and a quaternion made of it is worth nothing. The mirroring
    // comes out where its own size has it, or along x when it is a parent's.
    if (glm::determinant(turned) < 0.0f) {
        const glm::bvec3 own = glm::lessThan(local_scale_, glm::vec3(0.0f));
        const int axis = own.y && !own.x ? 1 : own.z && !own.x ? 2 : 0;
        if (glm::all(own)) turned = -turned;
        else turned[axis] = -turned[axis];
    }
    return glm::quat_cast(turned);
}

glm::vec3 Transform::GetWorldScale() const {
    glm::vec3 scale;
    glm::mat4 mat = GetWorldMatrix();
    scale.x = glm::length(glm::vec3(mat[0]));
    scale.y = glm::length(glm::vec3(mat[1]));
    scale.z = glm::length(glm::vec3(mat[2]));
    return scale;
}

void Transform::SetWorldPosition(const glm::vec3& position) {
    if (parent_) {
        // A world point must be transformed through the complete inverse
        // parent matrix. Subtracting position and undoing rotation alone loses
        // the parent's scale (and reverses movement for a negative scale).
        const glm::vec4 local =
            glm::inverse(parent_->GetWorldMatrix()) * glm::vec4(position, 1.0f);
        SetLocalPosition(glm::vec3(local));
    } else {
        SetLocalPosition(position);
    }
}

void Transform::SetWorldRotation(const glm::quat& rotation) {
    if (parent_) {
        glm::quat parent_world_rot = parent_->GetWorldRotation();
        SetLocalRotation(glm::inverse(parent_world_rot) * rotation);
    } else {
        SetLocalRotation(rotation);
    }
}

glm::mat4 Transform::GetLocalMatrix() const {
    glm::mat4 pos_mat = glm::translate(glm::mat4(1.0f), local_position_);
    glm::mat4 rot_mat = glm::mat4_cast(local_rotation_);
    glm::mat4 scale_mat = glm::scale(glm::mat4(1.0f), local_scale_);
    return pos_mat * rot_mat * scale_mat;
}

glm::mat4 Transform::GetWorldMatrix() const {
    if (world_matrix_dirty_) {
        RecalculateWorldMatrix();
    }
    return world_matrix_;
}

void Transform::MarkDirty() {
    if (world_matrix_dirty_) return;  // already dirty — children cascade was done last time
    world_matrix_dirty_ = true;
    // Cascade: a parent's transform change invalidates every descendant's
    // cached world matrix. Without this propagation, child entities (e.g.
    // cameras parented to a player) keep returning stale world positions
    // and visually fail to follow the parent.
    for (Transform* child : children_) {
        if (child) child->MarkDirty();
    }
}

glm::vec3 Transform::GetForward() const {
    // Local forward is -Z
    return glm::normalize(glm::rotate(local_rotation_, glm::vec3(0.0f, 0.0f, -1.0f)));
}

glm::vec3 Transform::GetRight() const {
    // Local right is +X
    return glm::normalize(glm::rotate(local_rotation_, glm::vec3(1.0f, 0.0f, 0.0f)));
}

glm::vec3 Transform::GetUp() const {
    // Local up is +Y
    return glm::normalize(glm::rotate(local_rotation_, glm::vec3(0.0f, 1.0f, 0.0f)));
}

void Transform::SetParent(Transform* parent) {
    if (parent_ == parent) return;

    // Unregister from old parent's children list.
    if (parent_) {
        auto& siblings = parent_->children_;
        siblings.erase(std::remove(siblings.begin(), siblings.end(), this),
                       siblings.end());
    }

    parent_ = parent;

    // Register with new parent's children list.
    if (parent_) {
        parent_->children_.push_back(this);
    }

    change_stamp_ = NextChangeStamp();
    MarkDirty();  // cascades to our descendants
}

void Transform::RemoveParent() {
    SetParent(nullptr);
}

void Transform::Translate(const glm::vec3& translation) {
    SetLocalPosition(local_position_ + translation);
}

void Transform::TranslateWorld(const glm::vec3& translation) {
    SetWorldPosition(GetWorldPosition() + translation);
}

void Transform::Rotate(const glm::vec3& axis, float angle) {
    glm::quat rotation = glm::angleAxis(angle, glm::normalize(axis));
    SetLocalRotation(rotation * local_rotation_);
}

void Transform::LookAt(const glm::vec3& target, const glm::vec3& up) {
    glm::vec3 forward = glm::normalize(target - GetWorldPosition());
    glm::vec3 right = glm::normalize(glm::cross(forward, up));
    glm::vec3 new_up = glm::normalize(glm::cross(right, forward));
    
    glm::mat3 rot_mat;
    rot_mat[0] = right;
    rot_mat[1] = new_up;
    rot_mat[2] = -forward;  // Camera convention
    
    SetWorldRotation(glm::quat_cast(glm::mat4(rot_mat)));
}

void Transform::RecalculateWorldMatrix() const {
    glm::mat4 local_mat = GetLocalMatrix();
    
    if (parent_) {
        world_matrix_ = parent_->GetWorldMatrix() * local_mat;
    } else {
        world_matrix_ = local_mat;
    }
    
    world_matrix_dirty_ = false;
}

} // namespace schizo::scene
