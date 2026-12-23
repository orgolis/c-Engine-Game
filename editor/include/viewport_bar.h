#pragma once

// ============================================================================
// The viewport's tools, in the main menu bar: the picture has all of its window.
// The two Show functions are called between BeginMainMenuBar and EndMainMenuBar.
// ============================================================================

struct EditorState;   // editor_state.h

/// The menu "Camera": how fast it flies, where it is, and how to move it.
void ShowCameraMenu(EditorState& st);

/// Play, the handles that move, rotate and scale the selected object, and full screen.
/// True: Play or Stop was pressed.
bool ShowViewportTools(EditorState& st);

/// The handles with the keys 1, 2 and 3. Every frame: full screen has no menu bar.
void ViewportToolKeys(EditorState& st);
