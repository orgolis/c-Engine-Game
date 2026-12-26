#pragma once

// ============================================================================
// A scene at one moment, to go back to: which objects were in it and in what
// order, which one belonged to which, what was switched on, where each one was.
//
// Play works on the scene itself, so a game may destroy, make, move, hide and
// re-parent what is in it. The snapshot keeps the objects, not copies of them:
// one that was destroyed comes back with everything it had.
//
// What is inside the components stays as it is, with two exceptions that scripts
// change in Play: an object's colour and glow, and the clip its character plays.
// Whoever changes those calls keep() first.
// ============================================================================

#include "skinned_mesh_component.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace schizo::scene {

class Entity;
class Scene;

class SceneSnapshot {
public:
    void take(const std::shared_ptr<Scene>& scene);
    void clear();

    /// Remember an object's colour, glow and clip before they change for the
    /// first time. Cheap after that.
    void keep(const std::shared_ptr<Entity>& entity);
    /// Whether it has: then these go back to what they were.
    bool keeps(const Entity& entity) const { return looks_.count(&entity) != 0; }
    /// Whether the object was made later: put_back() takes it out again.
    bool newer(const Entity& entity) const;

    struct Changes {
        std::size_t made = 0;        // objects that were new, taken out again
        std::size_t destroyed = 0;   // objects that were gone, back in their place
    };
    /// Makes the scene what it was. The snapshot stays valid.
    Changes put_back();

    struct Object {
        std::shared_ptr<Entity> entity, parent;
        std::vector<std::shared_ptr<Entity>> children;
        glm::vec3 position, scale;      // in its parent
        glm::quat rotation;
        bool      active;
    };
    /// What was in the scene, in its order.
    const std::vector<Object>& objects() const { return objects_; }

private:
    struct Look {
        std::shared_ptr<Entity> entity;
        glm::vec4 color{1.0f};
        glm::vec3 emissive{0.0f};
        float     emissive_intensity = 0.0f;
        SkinnedMeshComponent character;
    };

    void put_back_links(const std::vector<std::shared_ptr<Entity>>& made);

    std::shared_ptr<Scene>                  scene_;
    std::vector<Object>                     objects_;
    std::unordered_map<const Entity*, Look> looks_;
    std::uint32_t                           last_id_ = 0;   // objects made later have higher ones
};

} // namespace schizo::scene
