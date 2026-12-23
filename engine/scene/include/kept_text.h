#pragma once

// ============================================================================
// What a file said that this version of the editor does not know.
//
// A newer editor writes lines an older one has never heard of. The older one
// used to drop them on loading, so opening a scene and saving it deleted a
// colleague's work without a word. They are kept here and written back.
// ============================================================================

#include <string>
#include <utility>
#include <vector>

namespace schizo::scene {

struct KeptText {
    std::vector<std::string> lines;        // of the object's block; of the scene's header
    std::vector<std::string> sections;     // a scene's blocks that are no objects, line by line
    std::vector<std::string> header;       // of the prefab this object is the root of
    std::vector<std::string> components;   // gameplay components: "Name<tab>bytes"
    /// Fields that a component we do know has gained: its name, their bytes.
    std::vector<std::pair<std::string, std::string>> component_ends;
};

}  // namespace schizo::scene
