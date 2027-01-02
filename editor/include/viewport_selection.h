#pragma once
/**
 * @file viewport_selection.h
 * @brief Selecting objects in the picture: a click for one, Ctrl or Shift and a click for one more
 *        or one less, and a frame, drawn with the mouse, for all that are in it.
 */

#include <imgui.h>

struct EditorState;
struct ViewportPicture;      // terrain_brushes.h

/// The left button went down at `at` (on the screen), and not on the gizmo. What is there is
/// selected, and a frame begins: it is one as soon as the mouse moves.
void SelectInPicture(EditorState& st, const ViewportPicture& picture, ImVec2 at);

/// Whether a click with Ctrl or Shift is for the gizmo all the same: then it is right on one of
/// its lines. Without these keys the gizmo is taken from further away.
bool ClickIsForGizmo(const EditorState& st, const ViewportPicture& picture, ImVec2 at);

/// Once a frame, over the picture: the frame, and the boxes round the objects when several are
/// selected. Also while the mouse is somewhere else.
void ShowSelection(EditorState& st, const ViewportPicture& picture);
