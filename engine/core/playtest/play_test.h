#pragma once

// ============================================================================
// Tests that play the game: the lines of a scenario that press something or
// expect something, and the one judge of them.
// ============================================================================
//
//   press  = E @ 60 for 5                       a key or an action, at a frame, held for frames
//   press  = move_forward+sprint @ 1 for 120    held together
//   expect = flag door_open == 1 by 200         true at some frame up to this one
//   expect = event quest.done by 600
//   expect = attribute Player.Health > 50 at 300   true at exactly this frame
//   expect = item Player.key_red >= 1 by 90
//   expect = position Door.y > 2.5 by 200       in the world, in metres
//   expect = active Lamp == 0 by 30             switched on in the scene (1) or not (0)
//   never  = event died                         at no frame of the whole run
//
// Frames count from the start of Play, the first one is 1, and each takes the
// scenario's fixed step. `flag x` alone means that it is not 0, `event x` alone that
// it came; with a comparison an event is how often it came so far.
//
// The editor and the headless run read the values with the same function
// (editor/include/play_test_host.h) and ask the same Run here, so a scenario
// means the same in both.

#include "input/action_map.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace schizo::playtest {

struct Condition {
    enum class What { Flag, Event, Attribute, Item, Position, Active };
    enum class Is { Less, LessEqual, Equal, NotEqual, GreaterEqual, Greater };
    What        what = What::Flag;
    std::string object;          // empty for a flag and an event
    std::string name;            // the flag, the event, the attribute, the item, or x / y / z
    Is          is = Is::NotEqual;
    double      number = 0.0;

    bool holds(double value) const;
};

struct Expectation {
    enum class When { By, At, Never };
    Condition   condition;
    When        when = When::By;
    int         frame = 0;       // not for Never
    std::string text;            // as the scenario says it
};

struct Press {
    std::vector<std::string> names;   // keys and actions held together
    int         from = 1, frames = 1;
    std::string text;
};

/// What a scenario presses and expects.
struct Plan {
    std::vector<Expectation> expectations;
    std::vector<Press>       presses;
    int                      frames = 0;   // of Play; the run ends after this one

    bool empty() const { return expectations.empty() && presses.empty(); }
    /// The last frame that a line names (0: none).
    int  last_frame() const;
};

bool is_play_key(const std::string& key);                     // press, expect or never
/// One line of a scenario. False: `error` says what is wrong with it.
bool read_line(const std::string& key, const std::string& value, Plan& plan, std::string& error);

/// How scenario_run hands a plan to the editor.
std::string to_text(const Plan& plan);
bool        from_text(const std::string& text, Plan& plan, std::string& error);

/// What the game says about a condition. Not `there`: `why` says what is missing,
/// which is never the same as 0.
struct Reading {
    bool        there = true;
    double      value = 0.0;
    std::string why;
};
using Probe = std::function<Reading(const Condition&)>;       // is not asked about events

struct Verdict {
    bool        passed = false;
    std::string text;            // the line of the scenario
    std::string detail;          // when it came true, or what the value was instead
};

struct Report {
    int  frames = 0, wanted_frames = 0;
    std::vector<Verdict>     verdicts;
    std::vector<std::string> problems;   // what makes the whole run worthless

    bool passed() const;
};

std::string to_text(const Report& report);
/// False when the text is not a whole report: the run ended before it was written.
bool        from_text(const std::string& text, Report& report);
/// For a person: a line each, those that passed too.
std::vector<std::string> lines_of(const Report& report);

/// One run of a plan. Each frame: begin_frame(), the game with holds() as its keys
/// and event() for each event, then judge().
class Run {
public:
    explicit Run(Plan plan);

    /// Which keys the presses are. An action that the project does not have, and one
    /// without a key, is a problem.
    void bind(const schizo::input::ActionMap& map);

    void begin_frame() { ++frame_; }
    int  frame() const { return frame_; }
    /// Is this key held in this frame? (Codes as in input/action_map.h.)
    bool holds(int code) const;
    void event(const std::string& name) { ++events_[name]; }
    void judge(const Probe& probe);
    /// Something that makes the run worthless. Said once.
    void problem(const std::string& what);
    bool done() const { return frame_ >= plan_.frames; }

    const Plan& plan() const { return plan_; }
    /// The run is over, early or not.
    Report      report() const;

private:
    struct State {
        bool    decided = false, passed = false;
        bool    ever_read = false;
        int     frame = 0;       // when it was decided
        Reading then, last;
    };
    struct Held { std::vector<int> codes; int from = 0, until = 0; };

    Reading read(const Condition& c, const Probe& probe) const;

    Plan                       plan_;
    std::vector<State>         states_;
    std::vector<Held>          held_;
    std::map<std::string, int> events_;
    std::vector<std::string>   problems_;
    int                        frame_ = 0;
};

}  // namespace schizo::playtest
