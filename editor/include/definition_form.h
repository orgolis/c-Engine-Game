#pragma once

// ============================================================================
// The form of a definition -- drawn from the description of its fields
// (ecs/definition_text.h), so every type of definition has one, and a new field
// is in it without a line here.
// ============================================================================
//
// A field that names another thing (its description says names("ability")) is a
// list of what there is of that type, with a search. A name nothing has is red.

#include "ecs/gameplay_definitions.h"

#include <string>

namespace schizo::editor {

/// A text field of any length.
bool input_text(const char* label, std::string& s, const char* hint = "");

/// The names there are in the project, read again now and then.
ecs::DefinitionNames& project_names();

/// The name of one thing of a type (`kind`: a word of definition_types()), chosen from what
/// there is, with a search. `none`: what it says without one.
bool definition_combo(const char* label, const char* kind, std::string& id, ecs::DefinitionNames& names, const char* none = "(none)");

/// The fields of `thing` without its id. True: one was changed.
bool draw_definition_form(const def::Fields& fields, void* thing, ecs::DefinitionNames& names);

}  // namespace schizo::editor
