// ============================================================================
// Plays scenarios that expect something (docs/testing/SCENARIOS.md, "Tests that
// play") without a window, as fast as it goes.
//
// The scene, its gameplay, the physics, the player and the scripts are the
// editor's own code (the libraries editor_core, editor_scripting and editor_play),
// and so are the steps of a frame (editor/include/play_step.h). What the editor's
// main loop does beside them is not here. Each of those parts is named below: a
// scenario that asks for one fails and says so, and one that has it in its scene
// is told.
// ============================================================================
#include "play_scenario.h"

#include "../scenario_run/scenario.h"

#include "ability_objects.h"
#include "ecs/gameplay_loadout.h"
#include "ecs/gameplay_melee.h"
#include "ecs/gameplay_perks.h"
#include "ecs/world.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "jobs/job_system.h"
#include "nav_cut.h"
#include "npc_agents.h"
#include "physics_ray.h"
#include "play_camera_mode.h"
#include "play_contacts.h"
#include "play_cameras.h"
#include "play_joints.h"
#include "play_movers.h"
#include "play_loop.h"
#include "play_settings.h"
#include "play_step.h"
#include "play_test_host.h"
#include "play_ui.h"
#include "play_wind.h"
#include "project_file.h"
#include "project_paths.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "script_api_editor.h"
#include "script_system.h"

#include <imgui.h>
#include <spdlog/sinks/stdout_sinks.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace ed = schizo::editor;
namespace ecs = schizo::ecs;
namespace pt = schizo::playtest;

namespace {

void set_env(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
}

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream text;
    text << f.rdbuf();
    return text.str();
}

/// What is not simulated here and was noticed, each once.
class Notes {
public:
    void add(const std::string& what) {
        if (std::find(list_.begin(), list_.end(), what) == list_.end()) list_.push_back(what);
    }
    const std::vector<std::string>& list() const { return list_; }
private:
    std::vector<std::string> list_;
};

// ---- what the editor's main loop does and this does not ---------------------

/// Actions that only parts outside of this run listen to.
bool action_not_here(const std::string& action) {
    static const char* const those[] = {"fire", "aim", "reload", "guard", "parry", "lock_on", "next_weapon", "prev_weapon", "last_weapon",
                                        "quick_save", "quick_load"};
    return std::find(std::begin(those), std::end(those), action) != std::end(those) || action.rfind("ability_", 0) == 0 || action.rfind("weapon_", 0) == 0;
}

/// Events that only those parts send.
const char* event_not_here(const std::string& event) {
    if (event.rfind("melee.", 0) == 0) return "fighting with blades";
    if (event.rfind("anim.", 0) == 0)  return "the events of animation clips";
    if (event == "biome.enter")        return "walking into another biome";
    if (event == "project.peer_action") return "online play";
    if (event == "ui.click")           return "clicks on UI documents";
    if (event == "input.rebound")      return "rebinding a key";
    return nullptr;
}

/// What the scenario itself asks for and cannot get. It fails with this.
std::vector<std::string> asked_in_vain(const gws::scenario::Scenario& s, const schizo::input::ActionMap& controls, Notes& notes) {
    std::vector<std::string> out;
    for (const auto& p : s.play_test.presses)
        for (const auto& name : p.names) {
            if (controls.has(name)) {
                if (action_not_here(name)) out.push_back("press = " + p.text + ": '" + name + "' is not simulated in a headless run (weapons, abilities, blades, quick save)");
                continue;
            }
            // A key may be meant for a script, so it is only said.
            for (const auto& b : controls.bindings())
                if (b.key != 0 && b.key == schizo::input::key_code(name) && action_not_here(b.action))
                    notes.add("the key " + name + " reaches scripts, but not '" + b.action + "'");
        }
    for (const auto& e : s.play_test.expectations)
        if (e.condition.what == pt::Condition::What::Event)
            if (const char* part = event_not_here(e.condition.name))
                out.push_back("event " + e.condition.name + ": " + part + " is not simulated in a headless run");
    for (const auto& [name, value] : s.env)
        if (name.rfind("GWS_TEST_", 0) == 0) out.push_back("env = " + name + " is for the editor: a headless run does not have it");
        else notes.add("env = " + name);
    return out;
}

/// What a script asked for that has no answer here: it is told "no", as by an object without a model.
void answer_for_the_picture(ed::EditorScriptCtx& ctx, Notes& notes) {
    static const char* const anim = "animations of characters (a script asked for one)";
    ctx.play_animation    = [&](uint32_t, const std::string&, bool, float, float, bool) { notes.add(anim); return false; };
    ctx.play_montage      = [&](uint32_t, const std::string&, const std::string&, float, float, float) { notes.add(anim); return false; };
    ctx.stop_montage      = [&](uint32_t, const std::string&, float) { notes.add(anim); return false; };
    ctx.set_anim_param    = [&](uint32_t, const std::string&, float) { notes.add(anim); return false; };
    ctx.anim_state        = [&](uint32_t, int, std::string&) { notes.add(anim); return -1; };
    ctx.set_bone_rotation = [&](uint32_t, const std::string&, const float*) { notes.add(anim); return false; };
    ctx.bone_position     = [&](uint32_t, const std::string&, float*) { notes.add(anim); return false; };
    ctx.bone_point        = [&](uint32_t, const std::string&, const float*, float*) { notes.add(anim); return false; };
    ctx.spawn_effect      = [](const char* name, const float*, const float*, float, float) { return schizo::vfx::find_effect(name) != nullptr; };
}

/// What the frame left for the parts that are not here. They would have taken it.
void take_what_nobody_does(ecs::World& w, const std::vector<ecs::AbilityImpact>& impacts, Notes& notes) {
    auto& blasts = ecs::explosions(w).list;
    const bool knocks_down = std::any_of(impacts.begin(), impacts.end(), [](const ecs::AbilityImpact& i) {
        const auto* def = ecs::find_ability_def(i.id);
        return def && def->knockdown > 0.0f;
    });
    if (!blasts.empty() || knocks_down) notes.add("what a blast throws and knocks down (its damage counts)");
    blasts.clear();
    ecs::action_visuals(w) = {};
}

/// What the player has now that does nothing here.
void look_at_the_player(ecs::World& w, ecs::Entity player, const pt::Plan& plan, Notes& notes) {
    // "Never" would come true here because nobody fires: that is no answer.
    const auto no_answer = [&](const char* events, const char* part) {
        notes.add(part);
        for (const auto& e : plan.expectations)
            if (e.when == pt::Expectation::When::Never && e.condition.what == pt::Condition::What::Event && e.condition.name.rfind(events, 0) == 0)
                ed::play_test().problem("never " + e.text + ": " + part + " are not simulated in a headless run, and the player has them");
    };
    if (w.valid(player) && (w.has<ecs::WeaponState>(player) || w.has<ecs::WeaponLoadout>(player))) no_answer("weapon.", "the player's weapons");
    if (w.valid(player) && w.has<ecs::AbilityBar>(player)) no_answer("ability.", "the player's abilities");
}

void look_at_the_scene(const schizo::scene::Scene& scene, ecs::World& w, Notes& notes) {
    if (!w.registry().view<ecs::MeleeFighter>().empty()) notes.add("fighting with blades");
    for (const auto& e : scene.GetEntities())
        if (e && !std::as_const(*e).GetSkinnedMeshComponent()->gltf_path.empty()) { notes.add("animations of characters, and the events of their clips"); break; }
}

// ---- one run ----------------------------------------------------------------

ecs::Entity entity_of_player(const ed::ScenePlaybackManager& play, const ed::EcsSceneBridge& bridge) {
    const auto* player = play.GetPlayerEntity();
    const uint32_t id  = player ? bridge.ecs_entity_id(player->GetTransform()) : ed::kNoEcsEntity;
    return id == ed::kNoEcsEntity ? ecs::null_entity : static_cast<ecs::Entity>(id);
}

/// The working folder is the project's.
pt::Report play(const gws::scenario::Scenario& s, Notes& notes) {
    ed::EcsSceneBridge bridge;
    bridge.load_gameplay_data("assets/gameplay");
    auto& settings = ed::play_settings();
    settings.states.clear();
    ed::play_ui().reset();
    ed::play_wind().reset();

    auto& test = ed::play_test();
    test.set_plan(s.play_test);
    const auto cannot = [&](const std::string& why) { test.problem(why); return *test.report(); };

    ed::EditorScene file;
    file.SetEcsBridge(&bridge);
    if (!file.LoadScene(s.scene)) return cannot("the scene " + s.scene + " cannot be opened: " + file.LoadError());
    const auto scene = file.GetScene();
    ed::SyncGameplay(scene, bridge);

    ed::ScenePlaybackManager play;
    schizo::ai::NavMesh      navmesh;
    ed::NavBakeStats         nav_stats;
    ed::EditorNpcAgents      npcs;
    ed::NavCutter            nav_cutter;
    nav_cutter.at_once = true;
    ed::PlayGameLoop         loop;
    ed::ScriptSystem         scripts;
    ed::EditorScriptCtx      ctx;
    ed::ScriptApi            api;
    ed::PlayContacts         contacts;
    ed::PlayMovers movers;
    ed::PlayCameras cameras;
    ed::PlayJoints joints;
    double                   script_time = 0.0;
    ecs::CameraRig           rig;
    ed::RegisterScriptHosts(scripts);
    ed::bind_editor_script_api(api, &ctx);
    ctx.ignore_real_mouse = true;
    answer_for_the_picture(ctx, notes);
    // A game that goes elsewhere is another run: what the scenario expects after it would be judged here.
    const auto not_here = [&test](const std::string& what) { test.problem("a script asked for " + what + ": that is not simulated in a headless run"); return false; };
    ctx.open_scene = [not_here](const std::string& to, const std::string&) { return not_here("the scene " + to); };
    ctx.save_game  = [not_here](const std::string&) { return not_here("a saved game"); };
    ctx.load_game  = [not_here](const std::string&) { return not_here("a saved game"); };

    // As the editor does it: Play begins late in a frame, which still ends with the rules.
    const float dt = static_cast<float>(s.fixed_dt);
    if (!ed::StartPlayWorld(scene, &bridge, play, navmesh, nav_stats))
        return cannot(scene->GetEntityByName("Player") ? "Play did not start (--log says why)" : "Play did not start: the scene has no object named \"Player\"");
    test.begin(settings.map, bridge);
    for (const auto& why : asked_in_vain(s, settings.map, notes)) test.problem(why);
    play.SetInputFocused(true);
    ed::SyncGameplay(scene, bridge);
    ed::StepGameplay(scene, bridge, &play, dt);
    look_at_the_scene(*scene, bridge.world(), notes);

    while (test.running()) {
        ecs::World& w = bridge.world();
        const ecs::WorldRayFn level = ed::physics_world_ray(play.GetPhysicsWorld());
        std::vector<ecs::AbilityImpact> impacts;
        if (!play.IsGamePaused()) nav_cutter.update(scene, navmesh, dt);
        if (!play.IsGamePaused()) npcs.update(scene, navmesh, dt, &bridge, &level);

        test.next_frame();
        const bool stunned = ed::PlayerIsStunned(play, bridge);
        settings.states.update(settings.map, [&](int code) { return !stunned && test.holds(code); });
        play.SetActions(&settings.states);
        play.SetLook(settings.map.mouse_sensitivity, settings.map.invert_y);
        auto& ui = ed::play_ui();
        ed::LetUiTakeInput(play, {.pauses = ui.pauses(), .modal = ui.modal()});
        if (ui.quit_requested) { test.end(); break; }

        ed::SetPlayerMoves(play, bridge);
        play.SetCameraRig(ed::play_camera_rig(w, entity_of_player(play, bridge), {}, rig), false);
        movers.frame(scene, bridge, play, dt);
        cameras.frame(scene, bridge, play, dt);
        joints.frame(scene, bridge, play);
        play.Update(dt);
        contacts.frame(scene, bridge, play);

        if (!play.IsGamePaused()) {
            loop.update(dt, play, bridge, scene, play.HasInputFocus() && settings.states.pressed("interact"));
            ed::SetPlayerBonuses(play, bridge);
        }
        ed::StepAbilities(scene, bridge, play, navmesh, nav_stats, dt, true, &impacts);
        take_what_nobody_does(w, impacts, notes);

        ed::BeginScripts(ctx, scene, &play, &bridge, dt, script_time);
        ed::RunScripts(scripts, api, ctx, script_time, true);

        ed::SyncGameplay(scene, bridge);
        look_at_the_player(w, entity_of_player(play, bridge), s.play_test, notes);
        ed::StepGameplay(scene, bridge, &play, dt);
    }
    scripts.clear();
    ed::clear_ability_objects(scene, bridge, play);
    play.StopPlayback();
    ed::play_ui().reset();
    return *test.report();
}

// ---- the command line -------------------------------------------------------

int usage(const std::string& why) {
    std::fprintf(stderr,
                 "headless: %s\n"
                 "  <project> --scenario <file or name>   play this one (again for one more)\n"
                 "  <project> --scenarios                 play every one that expects something\n"
                 "  --log                                 what the engine and the scripts say\n", why.c_str());
    return 2;
}

/// Where a scenario's project begins: the folder above scenarios/.
fs::path project_of(const fs::path& file) { return fs::absolute(file).lexically_normal().parent_path().parent_path(); }

std::string project_name(const fs::path& project) {
    std::ifstream in(project / "project.schizo");
    for (const auto& [key, value] : ed::read_manifest_lines(in, {"name"}).keys) return value;
    return project.filename().string();
}

}  // namespace

bool asks_for_scenarios(int argc, char** argv) {
    for (int i = 1; i < argc; ++i)
        if (const std::string a = argv[i]; a == "--scenario" || a == "--scenarios") return true;
    return false;
}

int play_scenarios(int argc, char** argv) {
    fs::path project;
    std::vector<std::string> wanted;
    bool all = false, log = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        const bool more = i + 1 < argc;
        if (a == "--scenario" && more)     wanted.emplace_back(argv[++i]);
        else if (a == "--scenarios")       all = true;
        else if (a == "--log")             log = true;
        else if (a == "--project" && more) project = argv[++i];
        else if (a.rfind("--", 0) == 0)    return usage(a + " does not go with scenarios, or needs something after it");
        else if (project.empty())          project = a;
        else                               return usage("one project at a time, and '" + a + "' is one more");
    }

    std::error_code ec;
    std::vector<fs::path> files;
    for (const auto& w : wanted) {
        fs::path f = w;
        if (!fs::is_regular_file(f, ec) && !project.empty()) f = project / "scenarios" / (fs::path(w).extension() == ".scenario" ? w : w + ".scenario");
        if (!fs::is_regular_file(f, ec)) return usage("there is no scenario " + w);
        files.push_back(fs::absolute(f));
    }
    if (project.empty() && !files.empty()) project = project_of(files.front());
    if (!fs::is_directory(project, ec)) return usage(project.empty() ? "which project?" : "there is no folder " + project.string());
    project = fs::absolute(project).lexically_normal();
    if (all) {
        for (const auto& e : fs::directory_iterator(project / "scenarios", ec))
            if (e.path().extension() == ".scenario") files.push_back(e.path());
        std::sort(files.begin(), files.end());
        files.erase(std::unique(files.begin(), files.end()), files.end());
        if (files.empty()) return usage("there are no scenarios in " + (project / "scenarios").string());
    }

    // The log goes to the other stream; without --log only what went wrong.
    spdlog::set_default_logger(std::make_shared<spdlog::logger>("headless", std::make_shared<spdlog::sinks::stderr_sink_mt>()));
    spdlog::set_level(log ? spdlog::level::info : spdlog::level::warn);

    // A run is the same on every computer: chance starts from the same number, and what a
    // person has saved and set for this game stays out of it, as this run does of theirs.
    const fs::path own = fs::temp_directory_path() / ("gws_headless_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    set_env("GWS_TEST_SEED", "1");
    set_env("GWS_FIXED_DT", "1");                // Play begins with every collider there, not only the near ones
    set_env("GWS_SETTINGS_DIR", (own / "settings").string());
    gws::jobs::JobSystem::instance().init();
    ImGui::CreateContext();                      // a few things ask it for keys; there are none

    ed::init_base_dir();
    if (!ed::set_project_root(project)) return usage("the project cannot be opened");
    ed::play_settings().load_for_project(project.string(), project_name(project));

    int passed = 0, failed = 0, skipped = 0;
    for (const auto& file : files) {
        const std::string name = file.stem().string();
        gws::scenario::Scenario s;
        std::string error;
        const bool read = gws::scenario::parse(read_file(file), s, error);
        if (read && !s.expects()) {
            if (all && std::find_if(wanted.begin(), wanted.end(), [&](const std::string& w) { return fs::path(w).stem() == name; }) == wanted.end()) {
                ++skipped;
                std::printf("skip  %s: it expects nothing, only its pictures are compared (scenario_run)\n", name.c_str());
                continue;
            }
            error = "it expects nothing: a headless run has nothing to judge";
        }
        if (!error.empty()) {
            ++failed;
            std::printf("FAIL  %s: %s\n", name.c_str(), error.c_str());
            continue;
        }
        set_env("GWS_SAVE_DIR", (own / name).string());

        const auto from = std::chrono::steady_clock::now();
        Notes notes;
        const pt::Report r = play(s, notes);
        const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
        (r.passed() ? passed : failed)++;
        std::printf("%s  %s: %d frames of Play in %.1f s\n", r.passed() ? "PASS" : "FAIL", name.c_str(), r.frames, took);
        for (const auto& line : pt::lines_of(r)) std::printf("      %s\n", line.c_str());
        for (const auto& n : notes.list()) std::printf("      not simulated here: %s\n", n.c_str());
        if (!s.shots.empty()) std::printf("      not simulated here: its pictures (scenario_run compares them)\n");
        std::fflush(stdout);
    }
    fs::current_path(project.parent_path(), ec);
    fs::remove_all(own, ec);
    std::printf("\n%d passed, %d failed%s\n", passed, failed, skipped ? (", " + std::to_string(skipped) + " skipped").c_str() : "");
    if (passed + failed == 0) return usage("no scenario of this project expects anything");
    return failed ? 1 : 0;
}
