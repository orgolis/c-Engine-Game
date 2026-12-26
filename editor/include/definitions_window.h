#pragma once

// ============================================================================
// The files that define a game's things (ecs/gameplay_definitions.h) in the
// editor: they are loaded again when one of them changes, an .items file is
// split into single ones, and the Items window shows them (items_panel.h).
// ============================================================================

#include <filesystem>
#include <string>

struct EditorState;   // editor_state.h

/// Reads the project's definition files again: what is new is there, what was deleted is
/// gone. Returns how many things they define.
int ReloadDefinitions(EditorState& st);
/// One of them was saved.
void DefinitionsSaved(EditorState& st, const std::string& path, const std::string& text);
/// Makes single files of an .items file, or of all the project has (an empty path). A
/// window says how it went.
void SplitItemsFiles(EditorState& st, const std::filesystem::path& which);

/// What the asset browser needs for them.
void ConnectDefinitions(EditorState& st);
/// Their entries in the Tools menu.
void DrawDefinitionsMenu(EditorState& st);
/// The Items window and what it asks for. Once a frame.
void DrawItemsWindow(EditorState& st);
