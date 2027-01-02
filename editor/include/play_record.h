#pragma once

// ============================================================================
// Recordings of a Play (DBG-1): what was pressed, and what the game started from. Played
// back, the same game happens again, on the same computer down to the last bit.
// ============================================================================
//
// A recording starts with Play and ends with Stop. It holds the scene as it stood then, the
// project's saved games and the player's keys, so that it also plays back after all of these
// have changed. Nothing of a replay is kept: it has folders of its own for what the game
// saves, and Stop brings back the scene that was open.
//
// The files lie in the player's folder for the game (PlaySettings::user_game_dir): the newest
// kKept, and no more than kMostBytes.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

struct EditorState;
namespace schizo::scene { class Scene; }

namespace schizo::editor {

class PlayRecord {
public:
    static constexpr std::size_t    kKept = 20;
    static constexpr std::uintmax_t kMostBytes = 1ull << 30;      // all of them together (a large terrain is written into each)

    PlayRecord();
    ~PlayRecord();

    bool every_play = false;              // each Play is recorded

    /// The next Play goes to this file, whatever every_play says (a test run).
    void record_next(std::filesystem::path file);
    /// Ends Play if one is running, and plays this back from the next frame on. False: it
    /// cannot be (`error`).
    bool replay(EditorState& st, const std::filesystem::path& file, std::string& error);
    bool replays() const;
    bool records() const;

    // ---- to another place in what is played back
    /// Goes to this second. There is no way back in a game, so what lies before the place it
    /// stands at starts once more. On the way nothing is drawn, and nothing is left out of the
    /// game either: it is the same one there as in the recording.
    void go_to(EditorState& st, double second);
    /// On the way: the loop draws no picture and waits for no screen.
    bool on_the_way() const;
    /// How long what is played back is, in seconds.
    double length() const;
    /// From here on whoever sits at the computer plays. Stop ends it as it ends a replay:
    /// nothing of it is kept.
    void take_over();

    /// The file that is being written, in UTF-8, with the frame the program dies in. For a
    /// crash report; empty: none, or called from another thread than the loop's.
    std::string dying() noexcept;

    // ---- where Play begins and ends (play_mode.cpp)
    /// True: this Play is recorded or played back, and begins at the top of the next frame. Then
    /// its first frame is a whole one, wherever in a frame it was asked for.
    bool begins_later(EditorState& st);
    bool begins() const { return asked_ > 0; }
    /// Before the world is made. Gives back the scene to play: another one when the
    /// recording was made with another.
    std::shared_ptr<scene::Scene> begin(EditorState& st, const std::shared_ptr<scene::Scene>& scene);
    /// After the world is gone. Also when it was never made.
    void end(EditorState& st);

    // ---- a frame of the main loop
    /// Before anything of the game runs. A replay sets the length of the frame, and ends Play
    /// when the recording has ended.
    void begin_frame(EditorState& st, float& dt);
    void end_frame(EditorState& st);

    /// View > Recordings of Play.
    void window(EditorState& st, bool* open);

    /// What the last replay came to, for a person. Empty: there was none.
    const std::string& result() const { return result_; }
    enum class Came { Nothing, Same, Other, Broken };
    Came came() const { return came_; }

    static std::filesystem::path folder(const EditorState& st);

private:
    struct Run;
    struct Row { std::filesystem::path file; std::string when, scene, size; };
    void read_rows(const EditorState& st);
    void time_line(EditorState& st);

    std::unique_ptr<Run>  run_;           // while one is recorded or played back
    std::filesystem::path next_file_;     // what the next Play is recorded to
    std::filesystem::path next_replay_;   // what the next Play comes from
    double                next_goal_ = 0.0;   // and how far it goes at once
    int                   asked_ = 0;      // frames until it begins: one in which nothing is played comes first
    bool                  at_top_ = false;
    std::string           result_;
    Came                  came_ = Came::Nothing;
    std::vector<Row>      rows_;
    bool                  rows_read_ = false;
};

PlayRecord& play_record();

/// Where the sea and the wind stand in time. It goes on while the scene is edited, and a
/// recording has to know where it was: what swims, swims on it.
float& world_clock();

}  // namespace schizo::editor
