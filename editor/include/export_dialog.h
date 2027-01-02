#pragma once
// Project > Export Game: the windows of it, the same on Windows and Linux, and the export from
// a command line.

#include <string>

struct EditorState;

namespace schizo::editor {

/// Once a frame: the settings (when st.show_game_export_options asks for them), the progress, the result.
void show_export_windows(EditorState& st);

/// What the button Export does, with the project's saved settings.
void export_with_saved_settings(EditorState& st);

/// `--project <manifest> --export-game <folder>`: with the project's saved settings and no window,
/// for scripts and checks. 0 when the game was made.
int export_without_window(const std::string& manifest, const std::string& out_dir);

}  // namespace schizo::editor
