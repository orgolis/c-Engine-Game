#pragma once

// ============================================================================
// Work that is not saved is not gone when the editor goes down.
//
// Every few minutes a copy of everything that is not saved goes into .autosave/ in the
// project, and one more right before Play. The files themselves are written only when the
// user saves. When everything is saved, or the project is closed, there is no copy. After
// a crash there is, and the next start of the project offers it (project_question.h).
//
// This decides when. What there is to copy, and what writes it, comes with UnsavedWork;
// the folder and what lies in it is autosave_folder.h.
//
// A copy is written between two frames, by the thread that draws them: 70 ms for a city
// on 16 km of ground, a few for a small scene. So it waits while the mouse or a field is
// in use, and the next one waits longer when it took long.
// ============================================================================

#include "autosave_folder.h"
#include "unsaved_question.h"

#include <cstdint>
#include <ctime>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace schizo::editor {

class Autosave {
public:
    using Unsaved = std::function<std::vector<UnsavedWork>()>;

    /// What the editor is doing in this frame.
    struct Moment {
        double now     = 0.0;      // in seconds, since any time
        bool   loading = false;    // files of the project are still being read
        bool   playing = false;    // the scene is what Play has made of it
        bool   busy    = false;    // somebody drags or types
    };

    /// Off in a game and in a run that nobody watches: no copies there, and no questions.
    bool on = true;
    /// From a change to its copy. 0: no copies.
    int  minutes = 2;

    /// Before anything of the project is loaded.
    void begin(const std::filesystem::path& project);
    /// Once a frame.
    void frame(const Moment& moment, const Unsaved& unsaved);
    /// What comes next can bring the editor down: the scripts of the game.
    void before_play(const Unsaved& unsaved);
    /// A copy now. True when what is not saved is in one.
    bool copy_now(const Unsaved& unsaved);
    /// The project is closed, or the editor: what is not saved was given up. Nobody who
    /// leaves by another way calls this, and what is there stays for the next start.
    void end();

    /// What was opened again from a copy is not saved yet. So that copy stays until there
    /// is another one, or nothing to lose any more.
    void keep(LeftOver left);

    /// The editor is going down, and may stay for a while with a message. True when there
    /// is a copy: the message can say so. Only atomics, for the crash handler.
    bool crashed() noexcept;

    /// The entry of the File menu.
    void menu();
    /// Why there is no copy although there should be one. Empty: all is well.
    const std::string& problem() const { return problem_; }

private:
    // What the last copy holds, and as of when.
    struct Copied {
        std::string                     kind, original;
        std::uint64_t                   version = 0;
        std::filesystem::file_time_type file{};
    };
    enum class State { Same, Changed, OutOfDate };

    double   every() const;
    State    compare(const std::vector<UnsavedWork>& work) const;
    bool     copy(const std::vector<UnsavedWork>& work);
    void     no_copies();

    AutosaveFolder        folder_;
    std::filesystem::path project_;
    std::vector<Copied>   copied_;
    LeftOver              kept_;
    std::string           problem_;
    std::time_t           last_ = 0;              // the copy there is
    double                now_ = 0.0;
    double                open_since_ = -1.0;     // the project; -1: not looked at yet
    double                look_at_ = 0.0;         // the next time
    double                changed_at_ = -1.0;     // since the last copy; -1: it is the same
    double                not_before_ = 0.0;
    bool                  opening_ = false;
};

/// The one of this editor.
Autosave& autosave();

/// For the messages of an editor that goes down.
inline constexpr const char* kWorkIsKept =
    "What was not saved is kept: the editor offers it when you open the project again.";

/// "today, 15:40", "3 December, 15:40"
std::string when_text(std::time_t when);

}  // namespace schizo::editor
