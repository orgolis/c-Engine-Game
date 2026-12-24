#pragma once

// ============================================================================
// The Inspector's section for how a surface looks. There are two cases, and it says which
// one it is:
//
//   a material file    the object uses a .mat. What is changed changes the file, and with it
//                      everything that uses it. The section says how many others do.
//   its own settings   a colour, a few numbers and one texture, which belong to this object
//                      alone. The slots for more maps are there but off, with the reason: a
//                      field that does nothing is worse than none.
//
// A drag is seen at once. The file is written when it is over, and that is one undo step
// (EditMaterial in undo_commands.h).
// ============================================================================

#include <memory>
#include <string>

struct EditorState;                         // editor_state.h
namespace schizo::scene { class Entity; }

/// For an object. True when it has changed, and not only the file that it uses.
bool ShowMaterial(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& object);

/// For a .mat that is chosen in the Asset Browser: it may be on no object yet, or on a
/// terrain, whose layers have no other place where one is edited.
void ShowMaterialFile(EditorState& st, const std::string& path);
