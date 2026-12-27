/**
 * @file sun_maps.h
 * @brief Where the sun's shadow maps lie, and when one has to be drawn again. Without the card.
 *
 * Three maps of the same size: a small box around the place the camera looks at, with fine
 * texels, a larger one around the camera, and one as far as shadows go. sun_shadow.glsl takes
 * the first one a place lies in.
 *
 * The two larger ones are kept from frame to frame. Their boxes move in steps, and are drawn
 * again when they moved, when the sun turned, or when something in them changed -- one after
 * the other, never both in a frame. Each map brings its own way from the world into it, so a
 * kept one stays right while the near one is already seen from a sun that has moved on.
 */
#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace gws::renderer::gpu {

inline constexpr uint32_t kSunMaps = 3;

/// What the shaders read (SunMaps in sun_shadow.glsl; std140 and std430).
struct SunMapSet {
    glm::vec4 rows[kSunMaps * 3]{};   // map i: a place to across, down and deep in it, each 0..1
    glm::vec4 about{0.0f};            // maps (0: the sun throws no shadow), metres they are deep, texels across
};
static_assert(sizeof(SunMapSet) == 160, "SunMaps in sun_shadow.glsl");

/// A box the sun shines straight through.
struct SunBox {
    glm::mat4 view{1.0f}, proj{1.0f}, view_proj{1.0f};
    glm::vec3 centre{0.0f}, sun{0.0f, -1.0f, 0.0f};
    float     half = 0.0f, deep = 0.0f, texel = 0.0f;   // metres

    glm::vec3 place(const glm::vec3& p) const {   // as sun_in() in sun_shadow.glsl
        const glm::vec3 q(view_proj * glm::vec4(p, 1.0f));
        return {q.x * 0.5f + 0.5f, q.y * 0.5f + 0.5f, q.z};
    }
    /// How far outside the middle: 1 at the edge.
    float edge(const glm::vec3& p) const {
        const glm::vec3 q = place(p);
        return std::max(std::abs(q.x * 2.0f - 1.0f), std::abs(q.y * 2.0f - 1.0f));
    }
};

/// `half` metres to each side of `centre`, `deep` metres along the light. In whole texels: a
/// box that slides by parts of one makes every shadow's edge crawl.
inline SunBox sun_box(const glm::vec3& centre, const glm::vec3& sun, float half, float deep, uint32_t texels) {
    SunBox b;
    b.centre = centre;
    b.sun    = glm::length(sun) > 0.0f ? glm::normalize(sun) : glm::vec3(0.0f, -1.0f, 0.0f);
    b.half   = half;
    b.deep   = deep;
    b.texel  = 2.0f * half / static_cast<float>(std::max(texels, 1u));
    const glm::vec3 up = std::abs(b.sun.y) > 0.99f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
    b.view = glm::lookAt(centre - b.sun * (deep * 0.5f), centre, up);
    const glm::vec3 o(b.view[3]);
    b.view = glm::translate(glm::mat4(1.0f), glm::vec3(std::floor(o.x / b.texel) * b.texel - o.x,
                                                       std::floor(o.y / b.texel) * b.texel - o.y, 0.0f)) * b.view;
    b.proj = glm::orthoZO(-half, half, -half, half, 0.0f, deep);
    b.view_proj = b.proj * b.view;
    return b;
}

class SunMapPlan {
public:
    struct Want {
        uint64_t  frame = 0;
        glm::vec3 eye{0.0f};
        glm::vec3 ahead{0.0f};        // the way the camera looks
        glm::vec3 sun{0.0f, -1.0f, 0.0f};
        float     reach = 100.0f;     // metres
        uint32_t  texels = 2048;
    };

    static constexpr float kNearest = 32.0f, kFurthest = 500.0f;
    /// A box around the camera moves in steps of this share of its half.
    static constexpr float kStep = 1.0f / 8.0f;
    /// So far the camera may be from the middle of a kept map.
    static constexpr float kAway = 0.3f;
    /// Changes in a map wait for its turn; the near one's comes every frame.
    static constexpr std::array<uint32_t, kSunMaps> kEvery{1, 2, 4};
    /// A map nothing seems to have changed in is still drawn again after so many frames:
    /// a picture with holes may have arrived in a material.
    static constexpr uint32_t kRefresh = 64;
    /// So many frames lie between two times that what stands still is drawn again because it
    /// is not the same any more.
    static constexpr std::array<uint32_t, kSunMaps> kPatience{0, 8, 16};

    static std::array<float, kSunMaps> halves(float reach) {
        const float last = std::clamp(reach, kNearest * 1.25f, kFurthest) / (1.0f - kStep);
        const float first = std::clamp(last / 16.0f, 16.0f, kNearest);
        return {first, std::sqrt(first * last), last};
    }

    static SunBox box_for(uint32_t i, const Want& w) {
        const std::array<float, kSunMaps> h = halves(w.reach);
        // One depth for all of them: a tower far off throws its shadow into the near one too.
        const float deep = std::max(300.0f, h[kSunMaps - 1] * 3.0f);
        glm::vec3 centre = w.eye;
        if (i == 0) centre += glm::vec3(w.ahead.x, 0.0f, w.ahead.z) * (h[0] * 0.55f);
        const float step = h[i] * kStep;
        centre = glm::round(centre / step) * step;
        return sun_box(centre, w.sun, h[i], deep, w.texels);
    }

    enum class Turn { Keep, Look, Draw };   // Look: draw it if what it shows has changed

    Turn turn(uint32_t i, const Want& w) const {
        const Kept& k = kept_[i];
        if (!k.drawn) return Turn::Draw;
        const SunBox b = box_for(i, w);
        if (b.half != k.box.half || b.deep != k.box.deep || b.texel != k.box.texel) return Turn::Draw;
        if (glm::dot(k.box.sun, b.sun) < 0.9995f) return Turn::Draw;      // about two degrees
        if (i > 0) {
            const glm::vec3 off = glm::abs(w.eye - k.box.centre);
            if (std::max({off.x, off.y, off.z}) > k.box.half * kAway) return Turn::Draw;
            if (k.moving != 0 && glm::dot(k.ahead, w.ahead) < 0.98f) return Turn::Look;   // plants come into view with the camera
        }
        // The second and the third on frames of their own.
        if ((w.frame + (i > 1 ? 1u : 0u)) % kEvery[i] != 0) return Turn::Keep;
        if (b.view_proj != k.box.view_proj || w.frame - k.frame >= kRefresh) return Turn::Draw;
        return Turn::Look;
    }

    /// Whether what stands still in map `i` is drawn again. `content`: a number for it.
    /// `moving`: how many things move in the map. Far off a change waits a little: plants
    /// that are now seen and now hidden come and go with every frame. But what came to rest
    /// is missing until it is drawn.
    bool anew(uint32_t i, const Want& w, uint64_t content, uint32_t moving) const {
        const Kept& k = kept_[i];
        if (!k.drawn || turn(i, w) == Turn::Draw) return true;
        return k.content != content && (k.moving != moving || w.frame - k.frame >= kPatience[i]);
    }
    /// Nothing moves in it, and nothing did.
    bool at_rest(uint32_t i, uint32_t moving) const { return moving == 0 && kept_[i].moving == 0; }
    /// Map `i` is drawn in this frame; `anew`: with what stands still.
    void drew(uint32_t i, const Want& w, uint64_t content, uint32_t moving, bool anew) {
        Kept& k = kept_[i];
        if (anew) {
            k.box     = box_for(i, w);
            k.frame   = w.frame;
            k.content = content;
            k.drawn   = true;
        }
        k.ahead  = w.ahead;
        k.moving = moving;
    }
    void forget() { kept_ = {}; }

    const SunBox& box(uint32_t i) const { return kept_[i].box; }

    SunMapSet set(uint32_t texels) const {
        SunMapSet s;
        for (uint32_t i = 0; i < kSunMaps; ++i) {
            const glm::mat4 m = glm::transpose(kept_[i].box.view_proj);
            s.rows[i * 3]     = m[0] * 0.5f + glm::vec4(0.0f, 0.0f, 0.0f, 0.5f);
            s.rows[i * 3 + 1] = m[1] * 0.5f + glm::vec4(0.0f, 0.0f, 0.0f, 0.5f);
            s.rows[i * 3 + 2] = m[2];
        }
        s.about = glm::vec4(static_cast<float>(kSunMaps), kept_[0].box.deep, static_cast<float>(texels), 0.0f);
        return s;
    }

private:
    struct Kept {
        SunBox    box;
        glm::vec3 ahead{0.0f};
        uint64_t  frame = 0, content = 0;   // of what stands still
        uint32_t  moving = 0;
        bool      drawn = false;
    };
    std::array<Kept, kSunMaps> kept_{};
};

}  // namespace gws::renderer::gpu
