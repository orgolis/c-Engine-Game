#include "scene_change.h"

#include "ability_objects.h"
#include "ecs/gameplay_savegame.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "nav_bake.h"
#include "play_mode.h"
#include "play_save.h"
#include "play_ui.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "script_system.h"
#include "world_save.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <utility>

namespace schizo::editor {

std::string scene_file_named(const std::string& name) {
    if (name.empty()) return {};
    std::string n = name;
    std::replace(n.begin(), n.end(), '\\', '/');
    for (const std::string& at : {n, n + ".scene", "scenes/" + n, "scenes/" + n + ".scene"}) {
        const auto      path = utf8_path(at);
        std::error_code ec;
        if (path.extension() == ".scene" && std::filesystem::is_regular_file(path, ec)) return at;
    }
    return {};
}

std::string prepare_scene_scripts(const std::string& scene_file) {
    std::ifstream input(utf8_path(scene_file));
    if (!input) return "Cannot open " + scene_file;
    std::set<std::string> scripts;
    for (std::string line; std::getline(input, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("SCRIPT_PATH=", 0) == 0 && std::filesystem::path(line).extension() == ".cpp") scripts.insert(line.substr(12));
    }
    for (const auto& script : scripts) {
        std::string error;
        if (!prepare_cpp_script(script, error)) return script + ": " + error;
    }
    return {};
}

SceneChange::SceneChange() = default;
SceneChange::~SceneChange() = default;

SceneChange& scene_change() {
    static SceneChange c;
    return c;
}

bool SceneChange::ask(const std::string& scene, const std::string& beside) {
    const std::string file = scene_file_named(scene);
    if (file.empty()) {
        spdlog::error("Open Scene: the project has no scene '{}'", scene);
        return false;
    }
    loading_.reset();
    file_   = file;
    beside_ = beside;
    title_  = std::filesystem::path(file).stem().string();
    if (stage_ != Stage::Waiting) stage_ = Stage::Covering;
    return true;
}

bool SceneChange::save(EditorState& st, const std::string& slot, std::string* where) {
    auto* play = st.scene_playback_manager.get();
    if (busy() || !play || !play->IsPlaying() || !st.ecs_bridge || st.online_game.networked()) return false;
    const auto scene = st.editor_scene->GetScene();
    const auto save  = save_world(*play, *st.ecs_bridge, scene, st.editor_scene->GetSceneFilepath(),
                                  [&](uint32_t id) { return st.script_system.saved(id, *scene); });
    if (!write_play_save(slot, save, where)) {
        spdlog::error("The game could not be saved to {}", play_save_path(slot));
        return false;
    }
    last_slot_ = slot;
    return true;
}

bool SceneChange::load(const std::string& slot, std::string* where) {
    ecs::PlaySave save;
    if (!read_play_save(slot, save, where)) return false;
    std::string file;
    if (save.has_world && !save.scene.empty()) {
        file = scene_file_named(save.scene);
        if (file.empty()) {
            spdlog::error("The saved game '{}' is in the scene '{}', which the project does not have", slot, save.scene);
            return false;
        }
        title_ = std::filesystem::path(file).stem().string();
    } else title_.clear();
    file_ = file;                       // empty: the one that plays
    beside_.clear();
    loading_   = std::move(save);
    last_slot_ = slot;
    if (stage_ != Stage::Waiting) stage_ = Stage::Covering;
    return true;
}

void SceneChange::forget() {
    stage_ = Stage::None;
    cover_ = waited_ = 0.0f;
    file_.clear();
    beside_.clear();
    loading_.reset();
    picture_.reset();
}

void SceneChange::draw(ImDrawList* out, ImVec2 view_min, ImVec2 view_max) {
    if (stage_ == Stage::None || cover_ <= 0.0f) return;
    const float width = view_max.x - view_min.x, height = view_max.y - view_min.y;
    out->AddRectFilled(view_min, view_max, hud32(8, 9, 12, static_cast<int>(255.0f * cover_)));
    if (cover_ < 1.0f) return;
    static const char* const kPicture = "ui/loading.ui";
    if (std::error_code ec; !picture_ && std::filesystem::is_regular_file(kPicture, ec)) {
        picture_ = std::make_unique<PlayUi>();
        if (std::string error; !picture_->show(kPicture, &error) || !error.empty()) spdlog::error("Open Scene: {}", error);
    }
    if (picture_ && !picture_->empty()) {
        picture_->frame(out, view_min, view_max, false);
        return;
    }
    const float  size = ImGui::GetFontSize() * 2.0f * std::clamp(height / 1080.0f, 0.8f, 2.0f);
    const ImVec2 text = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, title_.c_str());
    const ImVec2 at(view_min.x + (width - text.x) * 0.5f, view_min.y + height * 0.5f - text.y);
    out->AddText(ImGui::GetFont(), size, at, hud32(225, 228, 235), title_.c_str());
    // A light that runs along a line: something is being done.
    const float line = width * 0.16f, from = view_min.x + (width - line) * 0.5f, y = at.y + text.y * 1.6f;
    const float run  = static_cast<float>(std::fmod(ImGui::GetTime() * 0.7, 1.0)) * line * 0.75f;
    out->AddRectFilled(ImVec2(from, y), ImVec2(from + line, y + 2.0f), hud32(60, 66, 78));
    out->AddRectFilled(ImVec2(from + run, y), ImVec2(from + run + line * 0.25f, y + 2.0f), hud32(200, 206, 220));
}

namespace {
/// What the player and the world flags hold, from one scene into the next.
struct Carried {
    schizo::ecs::Prefab player, flags;
    bool has_player = false, has_flags = false;
};

schizo::ecs::Entity player_of(ScenePlaybackManager& play, EcsSceneBridge& bridge) {
    auto* pl = play.GetPlayerEntity();
    if (!pl) return schizo::ecs::null_entity;
    const uint32_t id = bridge.ecs_entity_id(pl->GetTransform());
    const auto     e  = static_cast<schizo::ecs::Entity>(id);
    return id != kNoEcsEntity && bridge.world().valid(e) ? e : schizo::ecs::null_entity;
}

Carried take_along(ScenePlaybackManager& play, EcsSceneBridge& bridge) {
    Carried c;
    auto&   w = bridge.world();
    if (const auto e = player_of(play, bridge); e != schizo::ecs::null_entity) {
        c.player     = schizo::ecs::Prefab::capture(w, e, "Player");
        without_what_passes(w, e, c.player);
        c.has_player = true;
    }
    if (const auto f = static_cast<schizo::ecs::Entity>(bridge.world_flags_holder()); w.valid(f)) {
        c.flags     = schizo::ecs::Prefab::capture(w, f, "Flags");
        c.has_flags = true;
    }
    // Which saved game's entry it is belongs to the object, not to what it holds.
    for (auto* p : {&c.player, &c.flags})
        std::erase_if(p->components, [](const auto& x) { return x.first == "Save Id"; });
    return c;
}

void hand_over(const Carried& c, ScenePlaybackManager& play, EcsSceneBridge& bridge) {
    auto& w = bridge.world();
    if (const auto e = player_of(play, bridge); c.has_player && e != schizo::ecs::null_entity)
        with_new_attributes(w, e, [&] { c.player.apply(w, e); });
    if (const auto f = static_cast<schizo::ecs::Entity>(bridge.world_flags_holder()); c.has_flags && w.valid(f)) c.flags.apply(w, f);
}
}  // namespace

void SceneChange::frame(EditorState& st, float dt, bool near_loaded) {
    if (stage_ == Stage::None) return;
    auto* play = st.scene_playback_manager.get();
    if (!play || !play->IsPlaying()) return forget();
    auto* bridge = st.ecs_bridge;
    constexpr float kFade = 0.25f, kLongest = 20.0f;   // seconds; what is far may take longer than anyone waits
    dt = std::min(dt, 0.1f);                           // the frame that loaded the scene is a long one
    switch (stage_) {
    case Stage::Covering:
        cover_ = std::min(1.0f, cover_ + dt / kFade);
        if (cover_ < 1.0f) return;
        // This frame draws it solid; the next one may stand for as long as it takes.
        scripts_ = std::async(std::launch::async, [file = file_] { return file.empty() ? std::string() : prepare_scene_scripts(file); });
        stage_   = Stage::Waiting;
        return;
    case Stage::Waiting: {
        if (scripts_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        if (const std::string wrong = scripts_.get(); !wrong.empty()) spdlog::error("Open Scene: {}", wrong);   // its host says so again, on the object
        const bool    the_same = file_.empty() || file_ == st.editor_scene->GetSceneFilepath();
        const Carried with     = bridge && !loading_ ? take_along(*play, *bridge) : Carried{};
        if (bridge) bridge->clear_play();
        // One that was changed in the editor and not saved is not what its file says.
        const bool there = loading_ && the_same && !st.play_scene_changed ? RestartPlayScene(st)
                                                                          : ChangePlayScene(st, file_.empty() ? st.editor_scene->GetSceneFilepath() : file_, false);
        if (!there) return forget();
        if (loading_) {
            frames_ = 0;
            stage_  = Stage::Beginning;
            return;
        }
        if (bridge) hand_over(with, *play, *bridge);
        if (!beside_.empty()) {
            const auto scene = st.editor_scene->GetScene();
            if (const auto at = scene ? scene->GetEntityByName(beside_) : nullptr) {
                // Upright, the way the object faces.
                const glm::vec3 to = at->GetTransform()->GetWorldRotation() * glm::vec3(0.0f, 0.0f, 1.0f);
                play->TeleportPlayer(at->GetTransform()->GetWorldPosition(), glm::angleAxis(std::atan2(to.x, to.z), glm::vec3(0, 1, 0)));
            } else spdlog::warn("Open Scene: '{}' has no object '{}'; the player appears where the scene has them", file_, beside_);
        }
        waited_ = 0.0f;
        stage_  = Stage::Loading;
        return;
    }
    case Stage::Beginning: {
        // Two frames for its scripts to begin: what they do then belongs below what was saved.
        if (++frames_ < 3) return;
        const auto scene = st.editor_scene->GetScene();
        if (bridge && scene) {
            auto world = load_world(*loading_, *play, *bridge, scene);
            st.script_system.load(std::move(world.scripts));
            st.play_loop.end();
            for (const auto& l : world.loot) st.play_loop.lay_down(scene, l.position, l.item);
            st.npc_agents.clear();
            st.play_effects.clear();
        }
        loading_.reset();
        came_from_save_ = true;
        waited_ = 0.0f;
        stage_  = Stage::Loading;
        return;
    }
    case Stage::Loading:
        // A few frames until what the new scene needs has been asked for at all.
        waited_ += std::max(dt, 0.001f);
        if (waited_ < 0.3f || (!near_loaded && waited_ < kLongest)) return;
        stage_ = Stage::None;                     // (nothing is saved while something is on its way)
        if (!came_from_save_) save(st, kAutosaveSlot);
        came_from_save_ = false;
        stage_ = Stage::Lifting;
        return;
    case Stage::Lifting:
        cover_ -= dt / kFade;
        if (cover_ <= 0.0f) forget();
        return;
    case Stage::None: return;
    }
}

}  // namespace schizo::editor

namespace {
/// What belongs to the scene that plays goes: it is again as it was before.
void LeavePlayScene(EditorState& st) {
    namespace ed = schizo::editor;
    auto& play = *st.scene_playback_manager;
    auto  old  = st.editor_scene->GetScene();
    st.world_streaming.restore_all(old);
    FollowOriginShift(st, st.world_streaming.bring_home(old));
    if (st.ecs_bridge) ed::clear_ability_objects(old, *st.ecs_bridge, play);
    play.StopPlayback();
    st.play_loop.end();
    st.script_system.clear();
    ed::play_ui().reset();
    ed::play_message() = {};
    st.melee_play.reset();
    st.play_effects.clear();
    st.npc_agents.clear();
    st.script_ctx.environment_darkness = st.script_ctx.environment_whiteout = 0;
    st.script_ctx.feed_incoming.clear();
    st.script_ctx.feed_current.clear();
}
}  // namespace

bool RestartPlayScene(EditorState& st) {
    GWS_PROFILE_ZONE("play.restart_scene");
    LeavePlayScene(st);
    const auto scene = st.editor_scene->GetScene();
    if (st.ecs_bridge && !st.play_gameplay_snapshot.empty()) st.ecs_bridge->load_gameplay(scene, st.play_gameplay_snapshot);
    if (st.scene_playback_manager->StartPlayback(scene)) return true;
    EndPlayMode(st, scene);
    return false;
}

bool ChangePlayScene(EditorState& st, const std::string& file, bool as_guest) {
    GWS_PROFILE_ZONE("play.change_scene");
    namespace ed = schizo::editor;
    auto& play = *st.scene_playback_manager;
    LeavePlayScene(st);
    st.scene_navmesh = schizo::ai::NavMesh{};
    st.play_scene_changed = true;
    const auto old = st.editor_scene->GetScene();
    if (!st.is_game && !st.play_origin) {
        st.play_origin.emplace(std::move(*st.editor_scene));
        st.editor_scene->SetEcsBridge(st.ecs_bridge);
    }
    if (!st.editor_scene->LoadScene(file)) {
        spdlog::error("Could not load scene {}", file);
        EndPlayMode(st, old);
        return false;
    }
    const auto scene = st.editor_scene->GetScene();
    play.SetNetClientMode(as_guest);
    if (!as_guest) ed::bake_navmesh_for_play(scene, st.scene_navmesh, st.nav_stats);
    if (!play.StartPlayback(scene)) spdlog::error("Scene {} has no player that can be set up", file);
    return true;
}
