#include "play_test_host.h"

#include "ecs/gameplay_attributes.h"
#include "ecs/gameplay_events.h"
#include "ecs/gameplay_inventory.h"
#include "ecs/world.h"
#include "ecs_bridge.h"
#include "entity.h"
#include "scene.h"
#include "script_component.h"
#include "transform.h"

#include <spdlog/spdlog.h>

#include <cstdlib>
#include <fstream>
#include <sstream>

namespace schizo::editor {

namespace pt = schizo::playtest;

namespace {

pt::Reading missing(std::string why) { return {false, 0.0, std::move(why)}; }

/// Every script of the scene runs. One that does not would leave a "never" true for nothing.
void look_at_scripts(const schizo::scene::Scene& scene, pt::Run& run) {
    for (const auto& e : scene.GetEntities()) {
        if (!e || !e->IsActiveInHierarchy()) continue;
        const auto script = e->GetComponent<schizo::scene::ScriptComponent>();
        if (!script || !script->IsEnabled() || script->GetScriptPath().empty()) continue;
        if (const std::string& now = script->GetStatus(); !now.empty() && now != "running")
            run.problem("the script " + script->GetScriptPath() + " on '" + e->GetName() + "' does not run: " + now);
    }
}

}  // namespace

pt::Reading read_from_game(const pt::Condition& c, const schizo::scene::Scene& scene, EcsSceneBridge& bridge) {
    using What = pt::Condition::What;
    if (c.what == What::Flag) return {true, static_cast<double>(bridge.world_flag(c.name)), {}};

    const auto object = scene.GetEntityByName(c.object);
    if (!object) return missing("there is no object '" + c.object + "'");
    if (c.what == What::Active) return {true, object->IsActiveInHierarchy() ? 1.0 : 0.0, {}};
    if (c.what == What::Position) {
        const glm::vec3 p = object->GetTransform()->GetWorldPosition();
        return {true, static_cast<double>(c.name == "x" ? p.x : c.name == "y" ? p.y : p.z), {}};
    }

    // (also of an object that is switched off: its components wait elsewhere)
    const auto at = bridge.components_of(*object);
    const auto e  = static_cast<schizo::ecs::Entity>(at.entity);
    if (c.what == What::Attribute) {
        const auto* all = at ? at.world->try_get<schizo::ecs::AttributeSet>(e) : nullptr;
        const auto* a   = all ? all->find(c.name) : nullptr;
        return a ? pt::Reading{true, static_cast<double>(a->current), {}} : missing("'" + c.object + "' has no attribute '" + c.name + "'");
    }
    const auto* bag = at ? at.world->try_get<schizo::ecs::Inventory>(e) : nullptr;
    return bag ? pt::Reading{true, static_cast<double>(schizo::ecs::inventory_count(*bag, c.name)), {}}
               : missing("'" + c.object + "' has no inventory");
}

void PlayTestHost::take_from_environment() {
    if (looked_) return;
    looked_ = true;
    const char* file = std::getenv("GWS_PLAY_TEST");
    if (!file) return;
    if (const char* to = std::getenv("GWS_PLAY_TEST_RESULT")) result_file_ = to;
    std::ifstream in(file, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    pt::Plan plan;
    std::string error = "it cannot be read";
    if (in && pt::from_text(text.str(), plan, error)) plan_ = std::move(plan);
    else problem(std::string("the plan ") + file + ": " + error);
}

void PlayTestHost::begin(const schizo::input::ActionMap& controls, EcsSceneBridge& bridge) {
    take_from_environment();
    if (!plan_) return;
    run_.emplace(*std::exchange(plan_, std::nullopt));
    run_->bind(controls);
    report_.reset();
    bridge_ = &bridge;
    heard_  = bridge.events().subscribe("*", [this](const schizo::ecs::GameplayEvent& e) { if (run_) run_->event(e.name); });
}

void PlayTestHost::judge(const schizo::scene::Scene& scene) {
    if (!run_ || run_->frame() == 0) return;      // (Play begins late in a frame: that one does not count)
    look_at_scripts(scene, *run_);
    run_->judge([&](const pt::Condition& c) { return read_from_game(c, scene, *bridge_); });
    if (run_->done()) finish();
}

void PlayTestHost::end() { if (run_) finish(); }

void PlayTestHost::finish() {
    bridge_->events().unsubscribe(heard_);
    pt::Report r = run_->report();
    run_.reset();
    give(std::move(r));
}

void PlayTestHost::problem(const std::string& what) {
    take_from_environment();
    if (run_) { run_->problem(what); return; }
    if (!plan_ && result_file_.empty()) return;   // nobody is testing
    pt::Run none(plan_ ? *std::exchange(plan_, std::nullopt) : pt::Plan{});
    none.problem(what);
    give(none.report());
}

void PlayTestHost::give(pt::Report r) {
    for (const auto& line : pt::lines_of(r)) spdlog::info("[test] play: {}", line);
    if (!result_file_.empty()) {
        std::ofstream out(result_file_, std::ios::binary | std::ios::trunc);
        out << pt::to_text(r);
        if (!out.flush()) spdlog::error("[test] play: {} cannot be written", result_file_);
    }
    report_ = std::move(r);
}

PlayTestHost& play_test() { static PlayTestHost host; return host; }

}  // namespace schizo::editor
