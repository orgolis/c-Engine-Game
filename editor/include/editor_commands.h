#pragma once

// ============================================================================
// Everything the editor can do by itself, for the command palette (Ctrl+P).
//
// One list, and not one entry beside each menu item: what only a menu's callback can do
// is invisible to the palette, and to an extension, a script or a test that drives the
// editor by name.
// ============================================================================

struct EditorState;                       // editor_state.h

/// Before a project is opened: the extensions in it may run any of them when they start.
void AddEditorCommands(EditorState& st);

/// On or off, from the menu and from the palette. Off, everything that was put away comes
/// back, and the world to where it is in the file.
void SetWorldStreaming(EditorState& st, bool on);
