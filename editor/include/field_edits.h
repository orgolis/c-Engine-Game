#pragma once

// ============================================================================
// What somebody has changed on an object: the lines of its text that are not the
// same any more (SceneSerializer::WriteSettings), before and after. An undo step of
// the Inspector is a few of these, and says nothing about the rest of the object.
//
// FieldGesture makes ONE step of a drag, however many frames it takes, like the
// EditCoalescer does for the gameplay components. The Inspector has a hundred
// widgets for an object, and none of them has to do anything for its undo: the
// text is compared round all of them, in every frame.
// ============================================================================

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace schizo::editor {

/// All lines that begin with KEY=, before and after a change. Empty: there was none.
struct FieldChange {
    std::string key, before, after;
};
using FieldChanges = std::vector<FieldChange>;

/// Which lines of a text are not the same, or not there, in the other one.
FieldChanges changed_fields(const std::string& before, const std::string& after);

/// The text with these lines as they were before or after a change. Its other lines
/// stay as they are.
std::string with_fields(const std::string& text, const FieldChanges& changes, bool after);

/// For the Edit menu: "Move Crate", "Edit light (Lamp)". Without an object it is about
/// the scene: "Edit fog".
std::string name_of(const FieldChanges& changes, const std::string& object = {});

/// Whether Stop gives this line back by itself: where an object is and whether it is on.
/// Its colour, its glow and its clip only when a script has changed them in this Play (`look`).
bool stop_gives_back(std::string_view key, bool look);

class FieldGesture {
public:
    struct Step {
        uint32_t     object = 0;     // Entity::GetId, 0 for the scene's own settings
        FieldChanges changes;
    };

    /// Once a frame, after the widgets of an object.
    ///
    ///   widget         which one has the mouse or the keyboard, or had it last
    ///   before, after  the object's text before the widgets of this frame, and now
    ///   held           whether a widget is still being used
    ///
    /// Returns a step when something is complete: the mouse was let go, another widget
    /// or another object is in use. Only what the widgets changed is in it, not what a
    /// running game did to the object in the same time. Dragging back to where it began
    /// is no step.
    std::optional<Step> update(uint32_t object, uint32_t widget, const std::string& before, const std::string& after, bool held);

    /// Completes what is going on: something else is about to happen.
    std::optional<Step> finish();

    /// Once a frame, after the panel: what was not drawn in this frame is complete.
    std::optional<Step> end_frame();

    /// Forgets what is going on: its object is gone.
    void drop() { open_ = false; }

    bool going_on() const { return open_; }

private:
    bool     open_ = false;
    bool     seen_ = false;     // update() ran since the last end_frame()
    uint32_t widget_ = 0;
    Step     step_;
};

}  // namespace schizo::editor
