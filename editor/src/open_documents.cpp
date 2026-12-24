#include "open_documents.h"

#include "asset_file_ops.h"
#include "doc_io.h"
#include "ecs/gameplay_item_file.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "editor_windows.h"
#include "items_panel.h"
#include "logic_script_panel.h"
#include "play_mode.h"
#include "prefabs.h"
#include "project.h"
#include "save_files.h"
#include "scene.h"
#include "scene_playback_manager.h"

#include <GLFW/glfw3.h>

#include <cctype>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#else
#include "gws/platform/file_dialog.h"
#endif

#ifdef _WIN32
static std::string OpenSceneDialogNative(GLFWwindow* window) {
    char buf[MAX_PATH * 3] = {0};   // in UTF-8: up to three bytes a character
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = window ? glfwGetWin32Window(window) : NULL;
    ofn.lpstrFile   = buf;
    ofn.nMaxFile    = sizeof(buf);
    ofn.lpstrFilter = "Scene Files (*.scene)\0*.scene\0All Files\0*.*\0";
    ofn.lpstrTitle  = "Open Scene";
    ofn.Flags       = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&ofn) ? std::string(buf) : std::string();
}

static std::string SaveSceneDialogNative(GLFWwindow* window) {
    char buf[MAX_PATH * 3] = {0};   // in UTF-8: up to three bytes a character
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = window ? glfwGetWin32Window(window) : NULL;
    ofn.lpstrFile   = buf;
    ofn.nMaxFile    = sizeof(buf);
    ofn.lpstrFilter = "Scene Files (*.scene)\0*.scene\0All Files\0*.*\0";
    ofn.lpstrTitle  = "Save Scene As";
    ofn.lpstrDefExt = "scene";
    ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    return GetSaveFileNameA(&ofn) ? std::string(buf) : std::string();
}
#else
static std::string OpenSceneDialogNative(GLFWwindow*) {
    return gws::platform::browse_file("Open Scene");
}
static std::string SaveSceneDialogNative(GLFWwindow*) {
    std::string path = gws::platform::save_file("Save Scene As", "scenes/scene.scene");
    if (!path.empty() && std::filesystem::path(path).extension() != ".scene") path += ".scene";
    return path;
}
#endif

bool SaveSceneTo(EditorState& st, const std::string& path) {
    if (st.scene_playback_manager && st.scene_playback_manager->IsPlaying()) {
        // What Play has moved, hurt or destroyed would be the scene from then on.
        st.set_status("Not saved: the game is running. Stop it first, then save.");
        return false;
    }
    const std::string file = schizo::scene::to_utf8(path);
    if (st.editor_scene->SaveScene(file)) {
        st.scene_not_saved.clear();
        st.set_status("Saved " + file.substr(file.find_last_of("/\\") + 1));
        return true;
    }
    st.scene_not_saved     = file;
    st.scene_not_saved_why = st.editor_scene->SaveError();
    st.scene_not_saved_of  = st.editor_scene->GetScene();
    return false;
}

bool SaveSceneAs(EditorState& st, GLFWwindow* window) {
    const std::string path = SaveSceneDialogNative(window);
    return !path.empty() && SaveSceneTo(st, path);
}

bool SaveCurrentScene(EditorState& st, GLFWwindow* window) {
    const std::string path = st.editor_scene->GetSceneFilepath();
    return path.empty() ? SaveSceneAs(st, window) : SaveSceneTo(st, path);
}

bool OpenSceneFile(EditorState& st, const std::string& path) {
    st.scene_not_opened.clear();
    if (st.editor_scene->LoadScene(path)) return true;
    st.scene_not_opened     = path;
    st.scene_not_opened_why = st.editor_scene->LoadError();
    if (!st.scene_not_opened_why.empty()) st.scene_not_opened_why[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(st.scene_not_opened_why[0])));
    return false;
}

void FollowMovedFile(EditorState& st, const std::filesystem::path& from, const std::filesystem::path& to) {
    namespace ed = schizo::editor;
    if (st.editor_scene) st.editor_scene->SetSceneFilepath(ed::path_after_move(st.editor_scene->GetSceneFilepath(), from, to));
    for (ed::DocumentFile* d : {&st.material_graph_doc, &st.anim_graph_doc, &st.items_doc, &st.sequence_doc})
        d->path = ed::path_after_move(d->path, from, to);
    if (!st.project_loaded) return;
    const std::string was = st.project.default_scene_path(), now = ed::path_after_move(was, from, to);
    if (now == was) return;
    std::error_code ec;
    const std::filesystem::path in_project = std::filesystem::relative(now, st.project.project_dir, ec);
    if (ec || in_project.empty() || *in_project.begin() == "..") return;
    st.project.default_scene = in_project.generic_string();
    schizo::project::ProjectManifest::save((std::filesystem::path(st.project.project_dir) / schizo::project::kManifestFilename).string(), st.project);
}

bool SaveDocument(EditorState& st, schizo::editor::DocumentFile& d) {
    namespace ed = schizo::editor;
    bool ok = false;
    std::string now;
    if (&d == &st.material_graph_doc) { ok = ed::save_material_graph(d.path, st.material_graph); now = ed::material_graph_to_text(st.material_graph); }
    if (&d == &st.anim_graph_doc)     { ok = ed::save_anim_graph(d.path, st.anim_graph);         now = ed::anim_graph_to_text(st.anim_graph); }
    if (&d == &st.items_doc)          { ok = ed::save_items_doc(d.path, st.items_panel.doc);     now = schizo::ecs::items_doc_to_text(st.items_panel.doc); }
    if (&d == &st.sequence_doc)       { ok = ed::save_sequence(d.path, st.sequence);             now = ed::sequence_to_text(st.sequence); }
    d.save_requested = false;
    d.status = ok ? "saved" : "SAVE FAILED";
    if (ok) { d.saved_text = now; d.dirty = false; }
    return ok;
}

static void StopGame(EditorState& st) {
    if (!st.scene_playback_manager || !st.scene_playback_manager->IsPlaying()) return;
    EndPlayMode(st, st.editor_scene->GetScene());
    st.pending_play_changes = {};              // "Keep changes from Play?" would be about a scene that is gone
    st.show_play_changes_popup = false;
}

std::vector<schizo::editor::UnsavedWork> UnsavedOf(EditorState& st, bool everything) {
    std::vector<schizo::editor::UnsavedWork> out;
    const auto name = [](const std::string& path) { return path.substr(path.find_last_of("/\\") + 1); };
    // The scene being edited, not the one an online game has gone on to.
    const auto& scene = st.play_origin ? *st.play_origin : *st.editor_scene;
    if (scene.HasUnsavedChanges())
        out.push_back({scene.GetSceneFilepath().empty() ? std::string("The new scene") : name(scene.GetSceneFilepath()),
                       [&st] { StopGame(st); return SaveCurrentScene(st, st.window); }});
    if (!everything) return out;
    if (st.prefab_dirty) out.push_back({name(st.prefab_edit_path), [&st] { return FlushPrefabEdits(st); }});
    for (auto* d : {&st.material_graph_doc, &st.anim_graph_doc, &st.items_doc, &st.sequence_doc})
        if (d->dirty) out.push_back({name(d->path), [&st, d, name] {
            if (SaveDocument(st, *d)) return true;
            st.set_status("Not saved: " + name(d->path) + " could not be written");
            return false;
        }});
    if (st.vfx_stack.unsaved())
        out.push_back({st.vfx_stack.path().empty() ? std::string("The new effect") : name(st.vfx_stack.path()), [&st] {
            if (st.vfx_stack.save()) return true;
            st.show_vfx_stack = true;
            st.set_status("The effect is not saved: give it an asset path that can be written, then save");
            return false;
        }});
    for (auto& script : schizo::editor::unsaved_logic_scripts())
        out.push_back({script.name, [&st, save = script.save] {
            if (save()) return true;
            st.show_logic_script = true;
            st.set_status("A logic script is not saved: its tab says why");
            return false;
        }});
    return out;
}

void LeaveScene(EditorState& st, bool everything, std::string what, std::function<void()> then) {
    auto& pm = st.scene_playback_manager;
    if (pm && pm->IsCursorCaptured() && !UnsavedOf(st, everything).empty()) {   // the question needs the mouse
        pm->SetCursorCaptured(false);
        st.play_cursor_released_by_escape = true;
    }
    st.unsaved_question.ask(std::move(what), [&st, everything] { return UnsavedOf(st, everything); },
                            [&st, then = std::move(then)] { StopGame(st); then(); });
}

void NewScene(EditorState& st) {
    LeaveScene(st, false, "A new scene takes its place.", [&st] { st.editor_scene->NewScene("Untitled"); });
}

void OpenScene(EditorState& st, const std::string& path) {
    const std::string name = path.substr(path.find_last_of("/\\") + 1);
    LeaveScene(st, false, "Opening " + name + " closes it.", [&st, path, name] {
        st.set_status(OpenSceneFile(st, path) ? "Opened " + name : "Could not open " + name);
    });
}

void OpenSceneFromDialog(EditorState& st) {
    const std::string path = OpenSceneDialogNative(st.window);
    if (!path.empty()) OpenScene(st, path);
}
