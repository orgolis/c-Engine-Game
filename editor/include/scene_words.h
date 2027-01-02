#pragma once

// ============================================================================
// What is different between two versions of a file, in words.
//
// Git shows 400 changed lines where somebody has added two objects and turned a lamp up. The
// objects have permanent IDs in the file, so the same one is found again when it has another
// name, another place in the file and other values.
// ============================================================================

#include <string>
#include <vector>

namespace schizo::editor {

struct FileDifference {
    struct One {
        std::string object;      // "Lamp Post"; empty: about the file as a whole
        std::string what;        // "added", "moved, light intensity 800 to 1200"
    };
    std::vector<One> all;
    std::string      in_short;   // "2 objects added, 1 light changed"; "no difference"
};

/// What one version of a file says. Empty: it was not there.
struct FileVersion {
    std::string text;
    std::string gameplay;        // of a scene: the file beside it
};

/// `path` says what kind of file it is: a scene or a prefab is compared object by object, a file
/// of KEY=value or "key value" lines by these, anything else by its lines.
FileDifference difference_of(const std::string& path, const FileVersion& before, const FileVersion& after);

}  // namespace schizo::editor
