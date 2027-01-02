#pragma once
/**
 * @file group_drag.h
 * @brief Several objects are selected, and the gizmo moves the main one: the others go with it.
 *
 * Moved, they keep their distances; turned, they go round the main one as if all were one piece;
 * scaled, each becomes larger where it stands.
 */

#include "selection.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace schizo::scene { class Entity; class Scene; }

namespace schizo::editor {

/// Where an object is, below what it belongs to.
struct LocalPlace {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};

    static LocalPlace of(const schizo::scene::Entity& object);
    void put(schizo::scene::Entity& object, const glm::vec3& moved = glm::vec3(0.0f)) const;
    /// False for a click that has moved nothing.
    bool other_than(const LocalPlace& p) const;
};

class GroupDrag {
public:
    /// The drag begins. An object that the main one belongs to stays where it is: moved, it would
    /// take the main one along a second time.
    void begin(const schizo::scene::Scene& scene, const Selection& selected);
    /// The main one has been moved: the others follow.
    void follow(schizo::scene::Scene& scene) const;

    struct One {
        uint32_t   id = 0;
        LocalPlace was;
        glm::vec3  position{0.0f}, scale{1.0f};      // in the world
        glm::quat  rotation{1.0f, 0.0f, 0.0f, 0.0f};
    };
    /// The drag is over: who came along, and where each was.
    std::vector<One> end();

private:
    One              main_;
    std::vector<One> others_;
};

/// The objects whose middle lies in a frame on the picture (pixels of it). Not the ground or
/// water, and of an object with children only itself.
std::vector<uint32_t> objects_in_frame(const schizo::scene::Scene& scene, const glm::mat4& view_proj, const glm::vec2& picture, glm::vec2 a, glm::vec2 b,
                                       float farthest);

}  // namespace schizo::editor
