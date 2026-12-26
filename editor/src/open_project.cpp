#include "open_project.h"

#include "asset_browser_panel.h"
#include "audio/audio_engine.h"
#include "audio_mixer_panel.h"
#include "ecs/gameplay_definitions.h"
#include "autosave.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "open_documents.h"
#include "play_settings.h"
#include "profiler/profiler.h"
#include "project_paths.h"
#include "save_files.h"
#include "scene_playback_manager.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>

namespace ed = schizo::editor;

namespace {

void LoadExtensions(EditorState& st) {
    GWS_PROFILE_ZONE("extensions.load_all");
    st.extensions.load_all(ed::project_root() / "editor_scripts", st.commands, st.extension_api);
}

// The scene a project starts with, made when it is not there yet.
void OpenFirstScene(EditorState& st, const std::string& path, const std::string& project_name) {
    std::error_code ec;
    if (std::filesystem::exists(path, ec)) {
        OpenSceneFile(st, path);
        return;
    }
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    st.editor_scene->NewScene(project_name);
    SaveSceneTo(st, path);
}

// What was not saved, from the copy. Its scene takes the place of the first one, so that
// one is only opened when there is none in the copy, or when it cannot be read.
void OpenCopy(EditorState& st, ed::LeftOver& copy, const std::string& first_scene, const std::string& project_name) {
    bool scene = false, all = true;
    for (const ed::CopiedDocument& d : copy.documents) {
        const bool opened = OpenCopied(st, d, copy.copy);
        if (d.kind == "scene") scene = opened;
        all = all && opened;
        if (!opened) spdlog::error("[autosave] '{}' cannot be opened from the copy: {}", d.file, copy.copy.string());
    }
    if (!scene) {
        const auto why = std::exchange(st.scene_not_opened_why, {});      // a window tells it, also when the first scene is open
        const auto what = std::exchange(st.scene_not_opened, {});
        OpenFirstScene(st, first_scene, project_name);
        if (!what.empty()) { st.scene_not_opened = what; st.scene_not_opened_why = why; }
    }
    if (all) {
        st.set_status("The copy is open: " + ed::when_text(copy.saved) + ". It is not saved yet");
        ed::autosave().keep(std::move(copy));
    } else {
        st.set_status("Not everything in the copy could be opened. The copy stays, and is offered again");
    }
}

}  // namespace

void OpenProject(EditorState& st, const schizo::project::ProjectManifest& project, const HowToOpen& how) {
    GWS_PROFILE_ZONE("project.open");
    st.project        = project;
    st.features       = project.features;
    st.project_loaded = true;
    st.safe_start     = how.without_scripts;
    ed::set_project_root(project.project_dir);              // the working folder from now on
    ed::autosave().begin(project.project_dir);

    if (st.ecs_bridge) {                                    // its items, weapons and abilities
        const int n = st.ecs_bridge->load_gameplay_data(schizo::ecs::kGameplayFolder);
        spdlog::info("[project] {} gameplay definition(s) from assets/gameplay", n);
    }
    if (st.audio && !ed::load_audio_buses(*st.audio))       // its mixer
        st.audio->mixer().buses_setup().reset_to_defaults();
    ed::play_settings().load_for_project(project.project_dir, project.name);
    if (st.asset_browser) st.asset_browser->Reroot();       // shows its files

    const std::string scene = how.scene.empty() ? project.default_scene_path() : how.scene;
    if (how.copy)          OpenCopy(st, *how.copy, scene, project.name);
    else if (how.no_scene) st.editor_scene->NewScene("Untitled");
    else                   OpenFirstScene(st, scene, project.name);
    if (!std::getenv("GWS_ONLINE_DISABLE")) st.online_game.configure(project.project_dir);

    // Last: an extension can use everything there is as soon as it starts.
    if (st.safe_start)    st.extensions.unload_all(st.commands);
    else if (!st.is_game) LoadExtensions(st);
    st.in_launcher         = false;
    st.viewport_takes_keys = 3;
    spdlog::info("[project] opened '{}' ({}){}", project.name, st.editor_scene->GetSceneFilepath(),
                 st.safe_start ? " without scripts and editor extensions" : "");
}

std::optional<WaitingProject> AskFirst(const schizo::project::ProjectManifest& project, const std::string& scene, bool without_scripts) {
    if (!ed::autosave().on) return std::nullopt;
    if (auto question = ed::ProjectQuestion::before(project.project_dir, project.name, without_scripts))
        return WaitingProject{project, scene, std::move(*question)};
    ed::autosave().begin(project.project_dir);
    return std::nullopt;
}

void OpenProjectOrAsk(EditorState& st, const schizo::project::ProjectManifest& project, bool without_scripts) {
    st.waiting_project = AskFirst(project, {}, without_scripts);
    if (st.waiting_project) return;
    HowToOpen how;
    how.without_scripts = without_scripts;
    OpenProject(st, project, how);
}

void AskAboutProject(EditorState& st) {
    if (!st.waiting_project) return;
    using Answer = ed::ProjectQuestion::Answer;
    const Answer answer = st.waiting_project->question.frame();
    if (answer == Answer::None) return;
    WaitingProject waiting = std::move(*st.waiting_project);
    st.waiting_project.reset();
    if (answer == Answer::Back) return;                     // what is in .autosave stays, and is offered again

    ed::LeftOver copy;
    if (answer == Answer::Copy) copy = waiting.question.take_copy();
    HowToOpen how;
    how.scene           = waiting.scene;
    how.without_scripts = waiting.question.without_scripts;
    how.no_scene        = answer == Answer::Empty;
    how.copy            = copy.copy.empty() ? nullptr : &copy;
    OpenProject(st, waiting.project, how);
}

void CloseProject(EditorState& st) {
    LeaveScene(st, true, "The project is about to be closed.", [&st] {
        st.editor_scene->SetUnsavedChanges(false);          // saved, or given up
        CloseDocuments(st);
        st.extensions.unload_all(st.commands);
        ed::autosave().end();
        st.safe_start     = false;
        st.project_loaded = false;
        st.in_launcher    = true;
    });
}

void LoadScriptsAndExtensions(EditorState& st) {
    st.safe_start = false;
    LoadExtensions(st);
    st.set_status("The scripts run in Play again. " + std::to_string(st.extensions.extensions().size()) + " editor extension(s) loaded");
}

static std::vector<ed::UnsavedWork> Everything(EditorState& st) { return UnsavedOf(st, true); }

void AutosaveFrame(EditorState& st) {
    ed::Autosave::Moment m;
    m.now     = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    m.loading = !st.tasks.idle();
    m.playing = st.scene_playback_manager && st.scene_playback_manager->IsPlaying();
    m.busy    = ImGui::IsAnyItemActive() || ImGui::IsAnyMouseDown() || st.gizmo_dragging;
    ed::autosave().frame(m, [&st] { return Everything(st); });

    static std::string told;
    if (told == ed::autosave().problem()) return;
    told = ed::autosave().problem();
    if (!told.empty()) st.set_status("There is no copy of what is not saved: " + told);
}

bool KeepWorkForNextStart(EditorState& st) {
    // (In Play there is one from before it: what the game has made of the scene is not to be kept.)
    if (!st.scene_playback_manager || !st.scene_playback_manager->IsPlaying())
        ed::autosave().copy_now([&st] { return Everything(st); });
    return ed::autosave().crashed();
}
