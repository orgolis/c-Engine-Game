#pragma once
// View > Account and Groups: who is signed in, their groups and shared projects, and how the
// open project stands to its repository. What it shows is the same as in the Hub (src/online/).
#include <string>

struct EditorState;   // editor_state.h

namespace schizo::editor {

/// Each frame. Nothing is looked up, and nobody asked, before the window was open once.
void ShowAccountWindow(EditorState& st);

}  // namespace schizo::editor
