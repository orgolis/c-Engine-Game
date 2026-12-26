#pragma once

// ============================================================================
// A test that plays the game (engine/core/playtest/play_test.h), with a scene
// under it. The editor and the headless run both go through here:
//
//   play_test().begin(...)         Play has started
//   play_test().next_frame()       before the keys are read
//   play_test().holds(code)        one of the keys that are down
//   play_test().judge(...)         after the frame's gameplay
//   play_test().end()              Play is over, early or not
//
// In the editor GWS_PLAY_TEST is the file with the plan and GWS_PLAY_TEST_RESULT
// the one the report goes to; scenario_run sets both. Without a plan none of this
// does anything.
// ============================================================================

#include "playtest/play_test.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace schizo::scene { class Scene; }

namespace schizo::editor {

class EcsSceneBridge;

/// What the game says about a condition: a flag, an attribute, an item's count, a place.
schizo::playtest::Reading read_from_game(const schizo::playtest::Condition& c, const schizo::scene::Scene& scene, EcsSceneBridge& bridge);

class PlayTestHost {
public:
    /// The plan for the next Play, instead of one from the environment.
    void set_plan(schizo::playtest::Plan plan) { plan_ = std::move(plan); looked_ = true; }

    void begin(const schizo::input::ActionMap& controls, EcsSceneBridge& bridge);
    void next_frame() { if (run_) run_->begin_frame(); }
    bool holds(int code) const { return run_ && run_->holds(code); }
    /// Reads and judges this frame. After the plan's last one the report is there.
    void judge(const schizo::scene::Scene& scene);
    void end();
    /// Play did not start, or something else that makes the run worthless.
    void problem(const std::string& what);

    bool running() const { return run_.has_value(); }
    /// The last run's, once it is over.
    const std::optional<schizo::playtest::Report>& report() const { return report_; }

private:
    std::optional<schizo::playtest::Plan>   plan_;     // waits for Play
    std::optional<schizo::playtest::Run>    run_;
    std::optional<schizo::playtest::Report> report_;
    std::string                             result_file_;
    EcsSceneBridge*                         bridge_ = nullptr;
    uint32_t                                heard_  = 0;       // on its event bus
    bool                                    looked_ = false;   // into the environment, once a process

    void take_from_environment();
    void finish();
    void give(schizo::playtest::Report report);
};

PlayTestHost& play_test();

}  // namespace schizo::editor
