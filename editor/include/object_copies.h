#pragma once

// ============================================================================
// Copies of objects: Duplicate, Copy and Paste, and the level tools.
//
// A copy has all that its original has, with everything below it (object_text.h),
// and is another object: it gets an ID of its own when the scene is saved.
// ============================================================================

#include "object_text.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace schizo::scene { class Entity; class Scene; }

namespace schizo::editor {

using SceneObjects = std::vector<std::shared_ptr<scene::Entity>>;

/// Names for copies: "Crate" is followed by "Crate 2" and "Crate 3".
class CopyNames {
public:
    explicit CopyNames(const scene::Scene& scene);

    /// `name` itself when nothing has it, otherwise the next number. Taken from then on.
    std::string next(const std::string& name);

private:
    void take(const std::string& name);

    std::unordered_set<std::string>           taken_;
    std::unordered_map<std::string, unsigned> highest_;   // by the name without its number
};

/// `times` copies of each of these objects, right after it in the scene and in the
/// hierarchy. One that is below another of them is copied with that one only.
/// Returns the copies without those below them: all of the first object, then of the
/// next, in the scene's order.
SceneObjects copy_beside(const std::shared_ptr<scene::Scene>& scene, const SceneObjects& objects, std::size_t times,
                         ObjectGameplay* gameplay);

/// What Copy took: the objects as they were at that moment. They can be pasted as often
/// as you like, into another scene as well.
struct CopiedObjects {
    struct Place {                   // in the world, of each one on top
        glm::vec3 position{0.0f};    // without what World Streaming had moved the world by
        glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3 scale{1.0f};
        bool      had_parent = false;
    };
    ObjectText         text;
    std::vector<Place> places;       // in the text's order
    std::string        what;         // "Crate", "3 objects"

    bool empty() const { return text.empty(); }
};

/// `moved`: what World Streaming has moved the world by (EditorWorldStreaming::total_shift).
CopiedObjects copy_objects(const scene::Scene& scene, const SceneObjects& objects, ObjectGameplay* gameplay,
                           const glm::vec3& moved = glm::vec3(0.0f));

/// Puts them at the end of the scene, at the same place in the world; or below `parent`,
/// as they were below their own. Returns those on top.
SceneObjects paste_objects(const std::shared_ptr<scene::Scene>& scene, const CopiedObjects& copied, ObjectGameplay* gameplay,
                           const std::shared_ptr<scene::Entity>& parent = nullptr, const glm::vec3& moved = glm::vec3(0.0f));

}  // namespace schizo::editor
