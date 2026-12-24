#pragma once

// ============================================================================
// Undo, and what can be done with the selected object: cut, copy, paste,
// duplicate, delete.
//
// One table (edit_commands.cpp) for the Edit menu, the keys and the command
// palette, so all three do the same. What each of them does to a scene is in
// undo_commands.h.
// ============================================================================

struct EditorState;

/// The entries of the Edit menu. Between BeginMenu and EndMenu.
void ShowEditMenu(EditorState& st);

/// Their keys. `keys`: they are for the editor now, not for a text field or the game.
/// `object_keys`: and the viewport or the hierarchy has them -- in another panel Ctrl+C
/// is for what stands there.
void EditKeys(EditorState& st, bool keys, bool object_keys);

/// The same for the command palette (Ctrl+P).
void AddEditCommands(EditorState& st);

/// For runs nobody watches (--frames): the computer's clipboard stays as it is, and what
/// the run copies stays in the program. Or in a file, GWS_TEST_CLIPBOARD=<path>, so that
/// one editor can paste what another one has copied.
void LeaveClipboardAlone();
