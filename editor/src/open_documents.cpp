#include "open_documents.h"

#include "asset_file_ops.h"
#include "definitions_window.h"
#include "doc_io.h"
#include "ecs/gameplay_definitions.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "editor_windows.h"
#include "items_panel.h"
#include "logic_script_panel.h"
#include "play_mode.h"
#include "prefabs.h"
#include "project.h"
#include "project_git.h"
#include "project_paths.h"
#include "save_files.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "ui_designer.h"
#include "vfx/vfx_io.h"

#include <GLFW/glfw3.h>

#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <functional>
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

namespace {

namespace ed = schizo::editor;
using schizo::scene::write_file;

std::string file_name(const std::string& path) { return path.substr(path.find_last_of("/\\") + 1); }

std::uint64_t version_of(const std::string& text) { return std::hash<std::string>{}(text); }

constexpr const char* kScene  = "scene";       // the kinds in a copy, beside the ones below
constexpr const char* kEffect = "effect";

// The editors that hold one file each. What the file is, they need not know.
struct DocumentKind {
    const char*                      name;     // as the user calls it, and in a copy
    const char*                      extension;
    ed::DocumentFile EditorState::*  file;
    bool EditorState::*              window;
    std::string (*text)(const EditorState& st);
    bool (*load)(EditorState& st, const std::string& path);
    void (*clear)(EditorState& st);
    void (*saved)(EditorState& st, const std::string& path, const std::string& text);   // who else has to know
    bool (*also)(const std::filesystem::path& file) = nullptr;   // files with other endings it opens
};

const DocumentKind kDocuments[] = {
    {"material graph", ed::kMaterialGraphExtension, &EditorState::material_graph_doc, &EditorState::show_material_graph,
     [](const EditorState& st) { return ed::material_graph_to_text(st.material_graph); },
     [](EditorState& st, const std::string& path) {
         st.material_graph_dirty = true;       // its shader is that of the last one
         return ed::load_material_graph(path, st.material_graph);
     },
     [](EditorState& st) { st.material_graph = gws::shadergraph::MaterialGraph{}; }, nullptr},
    {"state machine", ed::kAnimGraphExtension, &EditorState::anim_graph_doc, &EditorState::show_anim_graph,
     [](const EditorState& st) { return ed::anim_graph_to_text(st.anim_graph); },
     [](EditorState& st, const std::string& path) { return ed::load_anim_graph(path, st.anim_graph); },
     [](EditorState& st) { st.anim_graph = ed::AnimGraph{}; }, nullptr},
    {"items file", schizo::ecs::kItemsExtension, &EditorState::items_doc, &EditorState::show_items,
     [](const EditorState& st) { return schizo::ecs::items_doc_to_text(st.items_panel.doc); },
     [](EditorState& st, const std::string& path) {
         st.items_panel.selected = 0;
         return ed::load_items_doc(path, st.items_panel.doc);
     },
     [](EditorState& st) { st.items_panel = ed::ItemsPanelState{}; },
     &DefinitionsSaved, &schizo::ecs::is_definition_file},   // Play and the Inspector see it now; .weapon, .ability ...
    {"sequence", ed::kSequenceExtension, &EditorState::sequence_doc, &EditorState::show_timeline,
     [](const EditorState& st) { return ed::sequence_to_text(st.sequence); },
     [](EditorState& st, const std::string& path) { return ed::load_sequence(path, st.sequence); },
     [](EditorState& st) { st.sequence = ed::Sequence{}; }, nullptr},
    {"screen", ed::kUiExtension, &EditorState::ui_designer_doc, &EditorState::show_ui_designer,
     [](const EditorState& st) { return st.ui_designer.text; },
     [](EditorState& st, const std::string& path) {
         std::ifstream f(schizo::scene::disk_path(path), std::ios::binary);
         if (!f) return false;
         st.ui_designer = {std::string(std::istreambuf_iterator<char>(f), {}), nullptr, false};
         return true;
     },
     [](EditorState& st) { st.ui_designer = {}; }, &UiDocumentSaved},
};

ed::UnsavedWork unsaved(EditorState& st, const DocumentKind& k) {
    return {file_name((st.*k.file).path), [&st, &k] { return SaveDocument(st, st.*k.file); },
            k.name, (st.*k.file).path, version_of(k.text(st)),
            [&st, &k](const std::string& file) { return write_file(file, k.text(st)); }};
}

/// "", or that somebody else works on the file that was just saved.
std::string and_who_has_it(const std::string& path) {
    std::error_code   no;
    const auto        rel = std::filesystem::relative(ed::utf8_path(path), no).generic_u8string();
    const std::string who = no ? std::string() : LockedBy(std::string(rel.begin(), rel.end()));
    return who.empty() ? "" : ". But " + who + " has locked it and is working on it: only one of you two can send it";
}

}  // namespace

bool SaveSceneTo(EditorState& st, const std::string& path) {
    if (st.scene_playback_manager && st.scene_playback_manager->IsPlaying()) {
        // What Play has moved, hurt or destroyed would be the scene from then on.
        st.set_status("Not saved: the game is running. Stop it first, then save.");
        return false;
    }
    const std::string file = schizo::scene::to_utf8(path);
    if (st.editor_scene->SaveScene(file)) {
        st.scene_not_saved.clear();
        st.set_status("Saved " + file.substr(file.find_last_of("/\\") + 1) + and_who_has_it(file));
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
    if (st.editor_scene) st.editor_scene->SetSceneFilepath(ed::path_after_move(st.editor_scene->GetSceneFilepath(), from, to));
    for (const DocumentKind& k : kDocuments) (st.*k.file).path = ed::path_after_move((st.*k.file).path, from, to);
    if (!st.project_loaded) return;
    const std::string was = st.project.default_scene_path(), now = ed::path_after_move(was, from, to);
    if (now == was) return;
    std::error_code ec;
    const std::filesystem::path in_project = std::filesystem::relative(now, st.project.project_dir, ec);
    if (ec || in_project.empty() || *in_project.begin() == "..") return;
    st.project.default_scene = in_project.generic_string();
    schizo::project::ProjectManifest::save((std::filesystem::path(st.project.project_dir) / schizo::project::kManifestFilename).string(), st.project);
}

bool SaveDocument(EditorState& st, ed::DocumentFile& d) {
    for (const DocumentKind& k : kDocuments) {
        if (&(st.*k.file) != &d) continue;
        const std::string text = k.text(st);
        const std::string why  = write_file(d.path, text);
        d.save_requested = false;
        d.status = why.empty() ? "saved" : "NOT SAVED: " + why;
        if (!why.empty()) {
            st.set_status("Not saved: " + why);
            return false;
        }
        d.saved_text = text;
        d.dirty      = false;
        if (const std::string who = and_who_has_it(d.path); !who.empty()) st.set_status("Saved" + who);
        if (k.saved) k.saved(st, d.path, text);
        return true;
    }
    return false;
}

void SaveRequestedDocuments(EditorState& st) {
    for (const DocumentKind& k : kDocuments)
        if ((st.*k.file).save_requested) SaveDocument(st, st.*k.file);
}

// Compared, and not marked by whoever changes something: the place that forgets it would
// leave work unsaved, and nobody would know until the editor is closed.
void CompareDocuments(EditorState& st) {
    for (const DocumentKind& k : kDocuments) {
        ed::DocumentFile& d = st.*k.file;
        // (An items file is long: it cannot change while its window is closed.)
        if (k.file == &EditorState::items_doc && !st.show_items && !d.dirty) continue;
        d.dirty = !d.path.empty() && k.text(st) != d.saved_text;
    }
}

bool OpenDocument(EditorState& st, const std::string& path, const std::string& in_project) {
    const std::string name = file_name(path), extension = schizo::scene::disk_path(path).extension().string();
    if (extension == ".lgraph") {
        ed::open_logic_script(in_project.empty() ? path : in_project, &st.show_logic_script);
        st.set_status("Opened " + name);
        return true;
    }
    for (const DocumentKind& k : kDocuments) {
        if (extension != k.extension && !(k.also && k.also(schizo::scene::disk_path(path)))) continue;
        ed::DocumentFile& d = st.*k.file;
        if (d.dirty && schizo::scene::disk_path(d.path) == schizo::scene::disk_path(path)) {   // reading it again would take the changes away
            st.*k.window = true;
            st.set_status(name + " is open, with changes that are not saved");
            return true;
        }
        st.unsaved_question.ask("Opening " + name + " closes it.",
            [&st, &k] { return (st.*k.file).dirty ? std::vector<ed::UnsavedWork>{unsaved(st, k)} : std::vector<ed::UnsavedWork>{}; },
            [&st, &k, path, name] {
                st.*k.window = true;
                if (!k.load(st, path)) {
                    st.set_status("Could not open " + name);
                    return;
                }
                ed::DocumentFile& opened = st.*k.file;
                opened            = {};
                opened.path       = path;
                opened.saved_text = k.text(st);
                st.set_status("Opened " + name);
            });
        return true;
    }
    return false;
}

bool OpenCopied(EditorState& st, const ed::CopiedDocument& document, const std::filesystem::path& copy) {
    using schizo::scene::path_text;
    const std::string file = path_text(copy / schizo::scene::disk_path(document.file));
    const std::string own  = document.original.empty() ? std::string() : path_text(ed::project_root() / schizo::scene::disk_path(document.original));
    if (document.kind == kScene) {
        if (!OpenSceneFile(st, file)) return false;
        st.editor_scene->SetSceneFilepath(own);
        st.editor_scene->MarkModified();
        return true;
    }
    if (document.kind == kEffect) {
        schizo::vfx::VfxGraph effect;
        if (!schizo::vfx::load_vfx(file, effect)) return false;
        st.vfx_stack.restore(std::move(effect), document.original);
        st.show_vfx_stack = true;
        return true;
    }
    if (document.kind == ed::kLogicScriptKind) return ed::open_logic_script_copy(document.original, file, &st.show_logic_script);
    for (const DocumentKind& k : kDocuments) {
        if (document.kind != k.name) continue;
        const std::string saved = k.load(st, own) ? k.text(st) : std::string();   // what it is compared with from now on
        if (!k.load(st, file)) {
            k.clear(st);
            return false;
        }
        ed::DocumentFile& d = st.*k.file;
        d            = {};
        d.path       = own;
        d.saved_text = saved;
        d.dirty      = true;
        st.*k.window = true;
        return true;
    }
    return false;                                // from an editor that knows more kinds
}

void CloseDocuments(EditorState& st) {
    for (const DocumentKind& k : kDocuments) {
        k.clear(st);
        st.*k.file   = {};
        st.*k.window = false;
    }
    st.vfx_stack      = {};
    st.show_vfx_stack = false;
    ed::close_logic_scripts();
    st.show_logic_script = false;
    st.prefab_edit_path.clear();                 // read again when one is selected
    st.prefab_dirty = false;
}

static void StopGame(EditorState& st) {
    if (!st.scene_playback_manager || !st.scene_playback_manager->IsPlaying()) return;
    EndPlayMode(st, st.editor_scene->GetScene());
    st.pending_play_changes = {};              // "Keep changes from Play?" would be about a scene that is gone
    st.show_play_changes_popup = false;
}

std::vector<ed::UnsavedWork> UnsavedOf(EditorState& st, bool everything) {
    std::vector<ed::UnsavedWork> out;
    // The scene being edited, not the one an online game has gone on to.
    const auto& scene = st.play_origin ? *st.play_origin : *st.editor_scene;
    if (scene.HasUnsavedChanges()) {
        const std::string& file = scene.GetSceneFilepath();
        out.push_back({file.empty() ? std::string("The new scene") : file_name(file),
                       [&st] { StopGame(st); return SaveCurrentScene(st, st.window); },
                       kScene, file, scene.Changes(), [&st](const std::string& to) {
                           return st.editor_scene->SaveCopy(to) ? std::string() : st.editor_scene->SaveError();
                       }});
    }
    if (!everything) return out;
    // (A prefab goes into its file after every change. No copy: it is not saved only when that did not work.)
    if (st.prefab_dirty) out.push_back({file_name(st.prefab_edit_path), [&st] { return FlushPrefabEdits(st); }});
    for (const DocumentKind& k : kDocuments)
        if ((st.*k.file).dirty) out.push_back(unsaved(st, k));
    if (st.vfx_stack.unsaved()) {
        const std::string& file = st.vfx_stack.path();
        const std::string  text = schizo::vfx::vfx_to_text(st.vfx_stack.graph());
        out.push_back({file.empty() ? std::string("The new effect") : file_name(file), [&st] {
            if (st.vfx_stack.save()) return true;
            st.show_vfx_stack = true;
            st.set_status("The effect is not saved: its window says why");
            return false;
        }, kEffect, file, version_of(text), [text](const std::string& to) { return write_file(to, text); }});
    }
    for (ed::UnsavedWork& script : ed::unsaved_logic_scripts()) {
        script.save = [&st, save = std::move(script.save)] {
            if (save()) return true;
            st.show_logic_script = true;
            st.set_status("A logic script is not saved: its tab says why");
            return false;
        };
        out.push_back(std::move(script));
    }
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
