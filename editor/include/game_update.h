#pragma once
// ============================================================================
// Small updates for a game that players have already
// ============================================================================
//
// An export writes a list beside the game, `The Beacon-1.0.0.files`: every file of it, cut into
// pieces of about 64 KB, each with its hash. The next version is compared with that list, and
// `The Beacon-1.0.0-to-1.1.0.update` holds the pieces that are new and where the others are in
// the old copy. The old game itself is not needed any more, only its list.
//
// Where a piece ends is decided by its contents: what is put into the middle of a large file
// makes one new piece, not all the pieces after it.
//
// The player puts the .update into the game's folder and starts the game. apply_waiting() builds
// the new files beside the old ones, checks each, and only then exchanges them. Interrupted
// (the power went), the next start finishes it. What does not fit changes nothing.
//
// Tested by tools/gameupdate_check.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace schizo::editor::gupdate {

inline constexpr const char* kListEnding   = ".files";
inline constexpr const char* kUpdateEnding = ".update";
/// In the game's folder while an update is put in.
inline constexpr const char* kStageFolder  = ".update";

using Progress = std::function<void(float, const std::string&)>;      // 0..1, what it is doing

struct Hash {
    uint64_t a = 0, b = 0;
    bool operator==(const Hash&) const = default;
};
Hash hash_of(const void* data, size_t size);

struct Piece {
    Hash     hash;
    uint32_t size = 0;
};
struct File {
    std::string        path;          // from the game's folder, '/'-separated
    uint64_t           size = 0;
    std::vector<Piece> pieces;
};
/// What is in a version of a game.
struct Contents {
    std::string       title, version;
    std::vector<File> files;          // by path
};

/// Reads every file of a game's folder.
bool read_contents(const std::filesystem::path& game_dir, const std::string& title, const std::string& version,
                   Contents& out, std::string& error, const Progress& progress = {});
std::string contents_to_text(const Contents& c);
/// False: not such a list, or a damaged one.
bool contents_from_text(const std::string& text, Contents& out);
/// The list in `dir` of the version that was exported last before `version` (by the files' time).
std::filesystem::path list_before(const std::filesystem::path& dir, const std::string& game_name, const std::string& version);

struct Made {
    int      changed = 0, added = 0, removed = 0;      // files
    uint64_t bytes = 0;                                // of the .update
};
/// Writes what leads from `before` to the game in `game_dir`, whose contents are `now`.
bool make(const Contents& before, const Contents& now, const std::filesystem::path& game_dir,
          const std::filesystem::path& out, Made& made, std::string& error, const Progress& progress = {});

/// Who an .update is for.
struct About {
    std::string title, from, to;
};
bool read_about(const std::filesystem::path& update, About& out);

/// The words for the player are German instead of English.
inline bool& in_german() { static bool german = false; return german; }

struct Applied {
    int         count = 0;            // updates put in; more than none: start the game again
    std::string version;              // what the game is now
    std::string problem;              // for the player; empty: none
};
/// At a game's start: finishes an interrupted update, and puts in those that lie in its folder,
/// one after the other. One that is not for this version is renamed, and said once.
Applied apply_waiting(const std::filesystem::path& game_dir, const std::string& title, const std::string& version,
                      const Progress& progress = {});

}  // namespace schizo::editor::gupdate
