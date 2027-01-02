#pragma once

// The letters of a game's texts. The editor's own font has those of Europe and the Near East; a font
// of the system for Chinese, Japanese, Korean, Thai or Hindi is added the first time a text needs it.
// A project that has `assets/fonts/ui.ttf` (and `ui_bold.ttf`) shows its game with that one instead.

#include "ui/text_scripts.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

struct ImFont;

namespace schizo::editor {

/// The kinds of letters the texts drawn so far have had.
inline std::uint32_t& ui_scripts_seen() { static std::uint32_t seen = 0; return seen; }
/// Called with each text of the game before it is drawn.
inline void ui_note_letters(std::string_view text) { ui_scripts_seen() |= ui::scripts_in(text); }

/// The face the game's texts use; null: the editor's.
inline ImFont*& ui_own_font(bool bold) { static ImFont* faces[2] = {}; return faces[bold ? 1 : 0]; }

/// Before a frame of ImGui begins: adds what the texts of the last one lacked. `language` decides how
/// letters look that Chinese and Japanese share. Costs nothing while nothing is missing.
void load_missing_letters(const std::string& language);
/// The project's own face, or none. Before a frame begins, too.
void open_game_fonts(const std::filesystem::path& project_dir);

}  // namespace schizo::editor
