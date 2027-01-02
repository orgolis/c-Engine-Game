#pragma once
/**
 * @file project_upgrade.h
 * @brief Files of a project that an older editor has written: which they are, and making them
 *        what this one writes.
 *
 * Every older form is still read, so an old project opens as it is. What can be wrong with an
 * old file is that it lacks something: permanent IDs, without which two people cannot work on
 * one scene and Git does not recognise an object. Saving it once adds that. This does it for
 * all of them at once, and keeps what they were.
 */

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace schizo::editor {

struct OldFile {
    enum class Kind { Scene, Prefab };
    std::string file;      // from the project's folder, '/'
    Kind        kind = Kind::Scene;
    std::string what;      // what bringing it up to date does, in words
};

/// The project's scenes and prefabs in an older form. Reads only their first lines.
std::vector<OldFile> old_files(const std::filesystem::path& project);

struct UpgradeResult {
    std::filesystem::path    kept_in;    // the files as they were
    std::vector<std::string> said;       // a line for each: "scenes/a.scene: its objects have permanent IDs now"
    std::vector<std::string> failed;     // these are what they were
};

/// Saves each of them in today's form. What they were goes into `<project>/.old_files/<when>/`
/// first; a file that cannot be kept is not touched. The project's folder has to be the current
/// one (a scene's old logic graph becomes a script, named from there). On the main thread.
/// `step(done, of)`: after each file.
UpgradeResult upgrade_files(const std::filesystem::path& project, const std::vector<OldFile>& files,
                            const std::function<void(size_t, size_t)>& step = {});

}  // namespace schizo::editor
