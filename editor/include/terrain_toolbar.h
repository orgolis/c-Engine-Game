#pragma once

// ============================================================================
// The buttons at the top left of the viewport while a terrain is selected: which tool the
// mouse has (terrain_brushes.h), how large and how strong it is, and what belongs to it.
// Its keys are here, too: 1-0 for the brush or the layer, [ ] size, - = strength, Esc.
// ============================================================================

struct EditorState;       // editor_state.h
struct ViewportPicture;   // terrain_brushes.h

/// Once a frame, over the picture. True while the mouse is on the buttons, and not on the
/// ground behind them.
bool ShowTerrainToolbar(EditorState& st, const ViewportPicture& picture);
