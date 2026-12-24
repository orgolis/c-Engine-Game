#pragma once

// ============================================================================
// Stamps and splines: hills, craters and roads that stand on a terrain and stay apart from
// its ground (terrain_stamps.h). Here is how the editor changes them: the section in the
// Inspector, and the handles in the viewport. Each change is one undo step, a whole drag too.
// ============================================================================

#include <memory>

struct EditorState;                         // editor_state.h
struct ViewportPicture;                     // terrain_brushes.h
namespace schizo::scene { class Entity; }

/// The Inspector's section.
void ShowStampsAndSplines(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& terrain);

/// The handles of the terrain that is selected, while no tool is in hand. Once a frame. A drag
/// moves a stamp or a point of a spline, Alt+click takes a point away, and Ctrl+click beside
/// the chosen spline adds one. `mouse_on_picture`: a click may be for them. True when it was.
bool UseStampHandles(EditorState& st, const ViewportPicture& picture, bool mouse_on_picture);
