#pragma once

// ============================================================================
// The question before a project is opened, when an editor went down with it.
//
// What was not saved then can be opened again, from the copy that editor has left
// (autosave.h). And a project that brings the editor down as soon as it is opened can be
// opened without what does it: its scripts, its editor extensions, its scene.
//
// Nothing of the project is loaded before the answer. This knows no editor either: it asks,
// and open_project.h does it. autosave_check answers it with the mouse.
// ============================================================================

#include "autosave_folder.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace schizo::editor {

class ProjectQuestion {
public:
    enum class Answer {
        None,      // not yet
        Copy,      // open what was not saved: take_copy()
        Saved,     // open the project as it was saved. The copy stays, for the next start
        Empty,     // open the project, but no scene
        Back,      // do not open it
    };

    /// What there is to ask about this project; nothing: it can be opened. `without_scripts`:
    /// what the box starts with (it is ticked anyway after an editor that stopped while it
    /// opened the project).
    static std::optional<ProjectQuestion> before(const std::filesystem::path& project, std::string name, bool without_scripts);

    /// The window, once a frame until there is an answer.
    Answer frame();

    /// Neither the scripts of the game nor the extensions of the editor.
    bool without_scripts = false;

    LeftOver take_copy();

private:
    void offer_newest();
    void delete_copy();

    std::string              name_;
    std::vector<LeftOver>    left_;                // the newest first
    std::size_t              copy_ = 0;            // the one that is offered; left_.size(): there is none
    std::vector<std::string> lines_;               // what is in it
    bool                     opening_ = false;     // it stopped while it opened the project
    bool                     deleting_ = false;    // "Really?"
    bool                     shown_ = false;
};

}  // namespace schizo::editor
