#pragma once

// ============================================================================
// The settings of an object's components by name: "Light.Intensity".
//
// What a script reads and sets with Get Property and Set Property, so that not
// every setting needs a function of its own. The components with public fields,
// the gameplay ones too, are listed by the reflection ("Health.current"); those
// that check what they are given (a light, a camera) by hand, in the .cpp.
//
// Set in Play like everything a script does: Stop brings back what was there.
// ============================================================================

#include <string>
#include <vector>

namespace schizo::scene { class Entity; }
namespace schizo::ecs { class World; }

namespace schizo::editor {

/// What a property is; the numbers are part of the script API.
enum class PropertyKind : int { None = 0, Number = 1, YesNo = 2, Vector = 3, Color = 4, Text = 5 };

struct PropertyValue {
    PropertyKind kind = PropertyKind::None;
    float        v[4] = {0.0f, 0.0f, 0.0f, 1.0f};   // a number and a yes/no in v[0]
    std::string  text;
};

struct ObjectProperty {
    std::string  name;   // "Light.Intensity"
    PropertyKind kind = PropertyKind::None;
};

/// All there are, component by component.
const std::vector<ObjectProperty>& object_properties();
PropertyKind property_kind(const std::string& name);

/// False when the object has no such component. `world` and `entity` are for the gameplay
/// components (null: the object has none).
bool get_property(const scene::Entity& object, ecs::World* world, unsigned entity, const std::string& name, PropertyValue& out);
/// A value of another kind is taken as far as it makes sense: 1 for yes, a vector for a colour.
bool set_property(scene::Entity& object, ecs::World* world, unsigned entity, const std::string& name, const PropertyValue& value);

}  // namespace schizo::editor
