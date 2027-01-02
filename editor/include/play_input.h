#pragma once

// ============================================================================
// PlayInput -- everything a running game gets from outside is asked for here, and nowhere
// else. So a Play can be recorded, and played again (play_record.h begins and ends both).
// ============================================================================
//
// begin_frame() and read() stand at the top of the main loop, before anything of the game
// runs; end_frame() stands at its end. In between, whoever needs something says what it is
// now and uses what comes back:
//
//   if (play_input().is(TapeFrame::Focused, window_has_focus)) ...
//
// While nothing is played back that is what was given. In a replay it is what the tape says,
// and what the person at the computer does counts for nothing in the game.

#include "input/gamepad.h"
#include "playtest/play_tape.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct GLFWwindow;

namespace schizo::editor {

class PlayInput {
public:
    using Is = playtest::TapeFrame::Is;
    enum class Mode { Live, Record, Replay };
    Mode mode() const { return mode_; }
    bool records() const { return mode_ == Mode::Record; }
    bool replays() const { return mode_ == Mode::Replay; }

    // ---- a whole run
    /// What follows is written to `file`. False: it cannot be (`error`).
    bool record(const std::filesystem::path& file, const playtest::TapeHead& head, std::string& error);
    /// What follows comes from `file`, whose head was read before.
    bool replay(const std::filesystem::path& file, std::string& error);
    void stop();
    struct Result {
        std::size_t frames = 0;
        double      seconds = 0.0;
        bool        whole = false;                 // it came to the end of the tape
        std::size_t sums = 0;                      // so often the world was compared
        std::size_t first_other = 0;               // the frame from which on it was another one (0: never)
        double      first_other_at = 0.0;          // in seconds
        std::string what;                          // which part of the world, for a person
    };
    const Result& so_far() const { return so_far_; }

    // ---- a frame
    /// The game's next frame begins. False: the tape has ended, and Play should.
    bool begin_frame(float& dt);
    /// The keys and mouse buttons. Each frame, whether something is recorded or not.
    void read(GLFWwindow* window, bool ignore_mouse);
    /// A key (GLFW_KEY_...) or a mouse button (input::kMouseButton + n).
    bool down(int code) const;
    bool is(Is what, bool now);
    void look(float& dx, float& dy);              // the camera's
    void script_look(float& dx, float& dy);       // what scripts are told
    float wheel(float notches);
    void pad(input::PadState& state);

    /// What the documents of the game hear. Once a frame, from ImGui: the view stands at
    /// `x, y`. Afterwards in menus().
    struct Menus { float view_w = 0, view_h = 0, x = 0, y = 0, wheel = 0; std::uint8_t keys = 0; std::vector<std::uint32_t> typed; };
    const Menus& read_menus(float x, float y, float w, float h);

    /// The program is about to die, in the middle of a frame: that one is written too. It is
    /// the one that matters. Only from the main loop's thread.
    void dying() noexcept;

    /// The frame is over. `sum` is asked for once a second of the game.
    void end_frame(const std::function<playtest::TapeSum()>& sum);

private:
    Mode                                  mode_ = Mode::Live;
    std::ofstream                         out_;
    std::ifstream                         in_;
    std::unique_ptr<playtest::TapeWriter> writer_;
    std::unique_ptr<playtest::TapeReader> reader_;
    playtest::TapeFrame                   now_;
    bool                                  in_frame_ = false;
    Menus                                 menus_;
    float                                 since_sum_ = 0.0f;
    Result                                so_far_;
};

PlayInput& play_input();

}  // namespace schizo::editor
