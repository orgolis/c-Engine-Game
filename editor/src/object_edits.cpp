#include "object_edits.h"

#include "entity.h"
#include "scene_serializer.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <typeinfo>
#include <utility>

namespace schizo::editor {

static bool in(const Components& list, const std::shared_ptr<schizo::scene::Component>& c) {
    return std::find(list.begin(), list.end(), c) != list.end();
}

ObjectState ObjectState::of(const schizo::scene::Entity& object) {
    return {SceneSerializer::WriteSettings(object), object.GetComponents()};
}

ObjectChange ObjectChange::between(const ObjectState& before, const ObjectState& after) {
    ObjectChange out;
    out.fields = changed_fields(before.settings, after.settings);
    if (before.components != after.components) {
        out.had = before.components;
        out.has = after.components;
    }
    return out;
}

bool ObjectChange::apply(schizo::scene::Entity& object, bool after, const glm::vec3& moved) const {
    // First the components: the lines of one that comes back are then there, and those of
    // one that goes are not.
    if (had != has) {
        const Components& from = after ? had : has;
        const Components& to   = after ? has : had;
        const Components  now  = object.GetComponents();
        Components list;
        for (const auto& c : to)
            if (in(now, c) || !in(from, c)) list.push_back(c);
        for (const auto& c : now)                                   // one that it got in another way stays
            if (!in(to, c) && !in(from, c)) list.push_back(c);
        object.SetComponents(std::move(list));
    }
    return fields.empty() || SceneSerializer::ChangeSettings(object, fields, after, moved);
}

std::string ObjectChange::name(const std::string& object) const {
    for (const auto& c : has)
        if (!in(had, c)) return "Add " + component_name(*c) + " (" + object + ")";
    for (const auto& c : had)
        if (!in(has, c)) return "Remove " + component_name(*c) + " (" + object + ")";
    return name_of(fields, object);
}

std::string component_name(const schizo::scene::Component& component) {
    // "class schizo::scene::FogVolumeComponent", or "N6schizo5scene18FogVolumeComponentE":
    // the letters before "Component", a space before each capital.
    const std::string type = typeid(component).name();
    const std::size_t end = type.rfind("Component");
    std::string name;
    for (std::size_t i = end == std::string::npos ? 0 : end; i > 0 && std::isalpha(static_cast<unsigned char>(type[i - 1])); --i) {
        name.insert(name.begin(), type[i - 1]);
        if (std::isupper(static_cast<unsigned char>(type[i - 1])) && i > 1 && std::isalpha(static_cast<unsigned char>(type[i - 2])))
            name.insert(name.begin(), ' ');
    }
    return name.empty() ? type : name;
}

}  // namespace schizo::editor
