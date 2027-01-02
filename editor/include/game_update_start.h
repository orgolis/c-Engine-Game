#pragma once
// An exported game at its start: puts in the updates that lie in its folder (game_update.h), shows
// how far it is when that takes longer, and starts the game again.

#include <filesystem>
#include <string>

namespace schizo::editor {

/// True: updated, and the new game is starting; this program ends now. `quiet`: a test run; no
/// windows, and it does not start again.
bool update_game_at_start(const std::filesystem::path& game_dir, const std::string& title, const std::string& version, bool quiet);

}  // namespace schizo::editor
