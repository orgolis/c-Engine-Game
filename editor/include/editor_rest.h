/**
 * @file editor_rest.h
 * @brief How long a frame of the editor lasts at least while nobody works with it.
 *
 * An editor that stands open draws the same picture hundreds of times a second, and takes a
 * core and the graphics card for it, also behind a game or a browser. It rests instead: 10
 * pictures a second while another window is in front, 30 when nothing has been touched for a
 * while. Any input ends that at once, because the loop waits FOR input (glfwWaitEventsTimeout).
 */
#pragma once

namespace schizo::editor {

class EditorRest {
public:
    struct Now {
        double seconds = 0.0;      ///< a clock
        bool   in_front = true;    ///< the window has the keyboard
        bool   touched = false;    ///< the mouse moved, a button or a key is down, another scene is open
        bool   at_work = false;    ///< Play, a task in the background, a measured run
    };
    static constexpr double kBehindAfter = 2.0, kUntouchedAfter = 10.0;    // seconds
    static constexpr double kBehind = 1.0 / 10.0, kUntouched = 1.0 / 30.0;

    /// The least a frame should last, in seconds; 0: as fast as it goes.
    double least(const Now& now) {
        if (touched_at_ < 0.0) front_at_ = now.seconds;
        if (now.touched || now.at_work || touched_at_ < 0.0) touched_at_ = now.seconds;
        if (now.in_front || now.at_work) front_at_ = now.seconds;
        if (!on || now.at_work) return resting_ = 0.0;
        if (now.seconds - front_at_ >= kBehindAfter) return resting_ = now.touched ? 0.0 : kBehind;
        return resting_ = now.seconds - touched_at_ >= kUntouchedAfter ? kUntouched : 0.0;
    }
    /// What it said last.
    double resting() const { return resting_; }

    bool on = true;    ///< View > Rest while nobody works with it (EDITOR_RESTS)

private:
    double touched_at_ = -1.0, front_at_ = 0.0, resting_ = 0.0;
};

/// The one of this program.
inline EditorRest& editor_rest() {
    static EditorRest one;
    return one;
}

}  // namespace schizo::editor
