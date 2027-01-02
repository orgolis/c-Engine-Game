#pragma once

// What editor extensions add to the editor's own windows (editor_extensions.h): windows of
// theirs, entries in the menu bar, sections in the Inspector, and files they read.

#include "script_api.h"

#include <string>

struct EditorState;
namespace schizo::scene { class Entity; }

namespace schizo::editor {

/// The parts of a window as functions of the script API: a text, a button, a number ...
void BindExtensionParts(ScriptApi& api);

/// The windows that are open. Once a frame.
void ShowExtensionWindows(EditorState& st);
/// "Extensions" in the menu bar, when there is something in it.
void ShowExtensionsMenu(EditorState& st);
/// Their sections for this object, inside the Inspector. True when one of them has changed it.
bool ShowExtensionSections(EditorState& st, const scene::Entity& object);

/// Files that were dropped on the window and that an extension reads: it does, and they are
/// taken out of `EditorState::dropped_files`.
void ImportDroppedFiles(EditorState& st);
/// The same for one file. False when no extension reads such files.
bool ImportWithExtension(EditorState& st, const std::string& file);

}  // namespace schizo::editor
