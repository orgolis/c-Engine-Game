/**
 * @file last_view.h
 * @brief The camera of the frame before, for everything that goes on from the last picture.
 *
 * Motion vectors, and later upscaling, ask where a point was on the screen a frame ago. That
 * needs the last frame's camera, and to know when there is no last frame to go on from: the
 * first one, another scene, another size, a viewport that was not drawn for a while, a cut.
 *
 * The matrices are those without the shift that upscaling gives the projection: the shift is
 * not motion.
 *
 * No Vulkan in here, so that cameradepth_check runs without a device.
 */
#pragma once

#include <glm/glm.hpp>

namespace gws::renderer::gpu {

class LastView {
public:
    /// Farther than that in one frame is a cut, not a flight: 480 m/s at 60 frames a second.
    static constexpr float kCut = 8.0f;

    /// At each frame that draws the scene, once, with its camera.
    void frame(const glm::mat4& view_proj, const glm::vec3& eye) {
        goes_on_ = kept_ && glm::distance(eye, eye_) <= kCut;
        before_  = goes_on_ ? now_ : view_proj;
        now_     = view_proj;
        eye_     = eye;
        kept_    = true;
    }
    /// The next frame begins anew. Also for a frame that does not draw the scene.
    void forget() { kept_ = false; }

    /// False: nothing of the last picture belongs to this one, and before() is now().
    bool goes_on() const { return goes_on_; }
    const glm::mat4& now() const { return now_; }
    const glm::mat4& before() const { return before_; }

private:
    glm::mat4 now_{1.0f}, before_{1.0f};
    glm::vec3 eye_{0.0f};
    bool      kept_ = false, goes_on_ = false;
};

/// How far a point of the picture has come since the last frame, in parts of the screen: its
/// place now less its place then. `way`: DrawItem::moved's matrix, where the point was then.
/// None at all when there is no last picture. What the motion pass does, for the checks.
inline glm::vec2 motion_of(const LastView& v, const glm::vec3& world, const glm::mat4& way = glm::mat4(1.0f)) {
    if (!v.goes_on()) return glm::vec2(0.0f);
    const glm::vec4 now = v.now() * glm::vec4(world, 1.0f), was = v.before() * (way * glm::vec4(world, 1.0f));
    if (now.w <= 0.0f || was.w <= 0.0f) return glm::vec2(0.0f);
    return (glm::vec2(now) / now.w - glm::vec2(was) / was.w) * 0.5f;
}

}  // namespace gws::renderer::gpu
