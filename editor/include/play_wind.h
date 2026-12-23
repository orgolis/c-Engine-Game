#pragma once
// Play's wind and the things pushing foliage aside (0.9.13).
//
// The scene's atmosphere gives the wind; a script may take it over for a while
// (a storm rolling in, a helicopter's downwash) with set_wind, and hand it back
// with a negative strength. Pushers bend grass away from a point: every
// character does this on its own; a script adds more (an explosion, a landing
// ship) with foliage_push, each for a few seconds.
#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace schizo::editor {

struct PlayWind {
    bool      overridden = false;
    glm::vec2 dir{0.944f, 0.330f};
    float     strength = 1.0f, gust = 1.0f;

    struct Push { glm::vec3 pos; float radius, left, total; };
    std::vector<Push> pushes;

    void set(float x, float z, float s, float g) {
        if (s < 0.0f) { overridden = false; return; }
        const float len = std::sqrt(x * x + z * z);
        dir = len > 1e-4f ? glm::vec2(x, z) / len : glm::vec2(0.944f, 0.330f);
        strength = s;
        gust = std::max(0.0f, g);
        overridden = true;
    }
    void push(const glm::vec3& p, float radius, float seconds) {
        if (radius <= 0.0f || seconds <= 0.0f) return;
        if (pushes.size() >= 32) pushes.erase(pushes.begin());
        pushes.push_back({p, radius, seconds, seconds});
    }
    void update(float dt) {
        for (auto& p : pushes) p.left -= dt;
        pushes.erase(std::remove_if(pushes.begin(), pushes.end(), [](const Push& p) { return p.left <= 0.0f; }),
                     pushes.end());
    }
    void reset() { overridden = false; pushes.clear(); }
    /// The world was moved (floating origin).
    void apply_shift(const glm::vec3& d) { for (auto& p : pushes) p.pos += d; }
};

inline PlayWind& play_wind() { static PlayWind w; return w; }

}  // namespace schizo::editor
