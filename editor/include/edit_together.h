#pragma once
/**
 * @file edit_together.h
 * @brief A change that was made to one object, made to another: what of it can be, and how it
 *        reads in the other one's text (field_edits.h).
 */

#include "field_edits.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace schizo::scene { class Component; class Entity; }

namespace schizo::editor {

/// `made` on one object, as a change of an object whose text is `settings`
/// (SceneSerializer::WriteSettings). Only what was changed of a value is: of a position the
/// one axis, of a colour its one channel. Left out are its name and its place in the tree, what
/// it already has, and what belongs to a component it does not have.
FieldChanges for_another(const FieldChanges& made, const std::string& settings);

/// Of a value that is several numbers ("1,2,3"), which of them a change changes. Empty when it
/// is not such a value, or one that only says something as a whole.
std::vector<std::size_t> changed_parts(const FieldChange& change);
/// What the change makes of the value when only some of its numbers are changed.
std::string with_parts(const FieldChange& change, const std::function<bool(std::size_t)>& wanted);

/// Whether the text has a line of the component that the key belongs to.
bool says_component(std::string_view settings, std::string_view key);

/// One more component with all that this one of an object has. Null when it cannot be.
std::shared_ptr<scene::Component> copy_of_component(const std::shared_ptr<scene::Entity>& object, const scene::Component& component);

}  // namespace schizo::editor
