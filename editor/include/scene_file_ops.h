#pragma once

// ============================================================================
// A scene on the disk is several files: `north.scene`, and beside it what the
// objects in it are made of -- `north.scene.gameplay` (health, weapons ...),
// `north.scene.logic`, the ground `north.scene.terrain_0.r32`, its paint and
// plants. The scene's text names the ground's files; the others are found by
// their name. So a scene cannot be renamed, copied or moved like any other
// file: alone, it opens without all of that.
//
// A prefab with a terrain in it has such files too and is treated the same.
// ============================================================================

#include <filesystem>
#include <string>
#include <vector>

namespace schizo::editor {

/// A scene or a prefab, by its ending.
bool is_scene_file(const std::filesystem::path& p);

/// All files of a scene, itself first: what is called `<scene>.<something>`,
/// and data files its text names under other names (scenes from before 0.9.48
/// name them `terrain_11.r32`).
std::vector<std::filesystem::path> files_of_scene(const std::filesystem::path& scene);

/// Whether a scene can go to `p`: neither it nor anything called `<p>.…` is
/// there. Left over from a deleted scene, such a file would become the new
/// one's.
bool scene_name_is_free(const std::filesystem::path& p);

/// Copies or moves a scene with all its files to `to`, which has to be free
/// (or the same name in other letters: `North` -> `north`). The copy names its
/// files by their new names. All of them or none; the reason is in the log. A
/// moved scene leaves behind the files another scene in the folder names too.
bool transfer_scene(const std::filesystem::path& from, const std::filesystem::path& to, bool move);

/// Deletes a scene with all its files, but not those another scene in the
/// folder names too. False when the scene itself is still there.
bool delete_scene(const std::filesystem::path& scene);

/// What `path` is called after `from` (a file or a folder) has become `to`:
/// another name if it is that file or lies in that folder, else the same. For
/// what is open while its file is renamed in the asset browser.
std::string path_after_move(const std::string& path, const std::filesystem::path& from, const std::filesystem::path& to);

}  // namespace schizo::editor
