#pragma once

// What an editor extension changes in the scene can be undone.
//
// The functions of the script API change objects as they are; in Play that is enough, for Stop
// brings everything back. In the editor this stands round every call of an extension: what is
// different on an object afterwards is an undo step, a whole drag in one of its windows is one,
// and a command that makes, deletes and moves things is one as well.

#include "undo_commands.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

struct EditorState;

namespace schizo::editor {

class ExtensionEdits {
public:
    /// Ties it to the extensions' functions and to undo. Once, after their hosts are there.
    void attach(EditorState& st);

    /// Once a frame, after everything is drawn: a drag that is over becomes its step.
    void frame();
    /// What is not a step yet becomes one; or is forgotten, with another scene.
    void finish();
    void drop();

    /// Whether the last call of an extension has changed this object.
    bool changed(const scene::Entity& object) const;

private:
    void begin(const std::string& what);
    void end();
    void touch(uint32_t object);
    void settle();                      // what this call has changed so far
    void group();                       // all that this call does is one step
    bool playing() const;

    EditorState*                 st_ = nullptr;
    int                          depth_ = 0;       // a command may run another one
    bool                         grouped_ = false;
    std::string                  now_, what_;      // what runs, and what the open step is of
    std::vector<ObjectWas>       call_, pending_;
    std::unordered_set<uint32_t> changed_, made_;
    int                          quiet_ = 0;       // frames since something changed
};

ExtensionEdits& extension_edits();

}  // namespace schizo::editor
