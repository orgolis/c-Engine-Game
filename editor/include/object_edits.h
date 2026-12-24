#pragma once

// ============================================================================
// What is different on an object between two moments: its settings, as lines of text
// (field_edits.h), and which components it has. An undo step of the Inspector is one
// of these, and so is that of anything else in the editor that changes an object.
//
// It holds the components themselves. One that was removed comes back with all it had,
// a terrain with its ground, and the steps before and after it find the same one.
// ============================================================================

#include "field_edits.h"

#include <glm/glm.hpp>

#include <memory>
#include <string>
#include <vector>

namespace schizo::scene { class Component; class Entity; }

namespace schizo::editor {

using Components = std::vector<std::shared_ptr<schizo::scene::Component>>;

struct ObjectState {
    std::string settings;          // SceneSerializer::WriteSettings
    Components  components;

    static ObjectState of(const schizo::scene::Entity& object);
};

struct ObjectChange {
    FieldChanges fields;
    Components   had, has;         // both empty when it has the same ones

    static ObjectChange between(const ObjectState& before, const ObjectState& after);
    bool empty() const { return fields.empty() && had == has; }

    /// Makes the object what it was before or after the change, as far as the change goes:
    /// whatever else has happened to it since stays.
    /// @param moved What World Streaming has moved the world by since
    /// @return False when a setting does not come back (SceneSerializer::ChangeSettings)
    bool apply(schizo::scene::Entity& object, bool after, const glm::vec3& moved = glm::vec3(0.0f)) const;

    /// For the Edit menu: "Move Crate", "Edit light (Lamp)", "Add Fog Volume (Cellar)".
    std::string name(const std::string& object) const;
};

/// "Fog Volume" for a FogVolumeComponent.
std::string component_name(const schizo::scene::Component& component);

}  // namespace schizo::editor
