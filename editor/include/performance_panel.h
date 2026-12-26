#pragma once

// The Performance window (View > Performance): what a frame costs on the CPU and the
// GPU, memory, network. Averages of half a second, so that they can be read.

namespace engine::network { struct NetProfileView; }

struct EditorState;   // editor_state.h

namespace schizo::editor {

void draw_performance_panel(EditorState& editor_state, const engine::network::NetProfileView& net);

}  // namespace schizo::editor
