#include "edit_commands.h"

#include "command_palette.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "scene.h"
#include "undo_commands.h"
#include "undo_redo_manager.h"

#include <imgui.h>

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace {

struct EditCommand {
    const char*   name;
    const char*   shortcut;
    ImGuiKeyChord keys;
    bool          of_objects;
    bool        (*possible)(const EditorState&);
    std::string (*label)(const EditorState&);    // in the menu; none: its name
    void        (*run)(EditorState&);
};

std::shared_ptr<schizo::scene::Scene> open_scene(const EditorState& st) {
    return st.editor_scene ? st.editor_scene->GetScene() : nullptr;
}

std::shared_ptr<schizo::scene::Entity> selected(const EditorState& st) {
    return FindEntityById(open_scene(st), st.selected_entity_id);
}

bool any_selected(const EditorState& st) { return selected(st) != nullptr; }

// What it does to the selected objects.
template <auto Do>
void to_selected(EditorState& st) {
    if (const auto scene = open_scene(st)) Do(st, scene, schizo::editor::top_objects(*scene, st.selected_entity_id));
}

void select_all(EditorState& st) {
    std::vector<uint32_t> ids;
    for (const auto& o : open_scene(st)->GetEntities())
        if (!o->GetParent()) ids.push_back(o->GetId());
    st.selected_entity_id.set(ids);
}

void undo(EditorState& st) {
    st.undo_redo_manager.FinishOpenEdits();       // the first one there is may be going on right now
    if (st.undo_redo_manager.CanUndo()) st.undo_redo_manager.Undo();
    else if (st.undo_redo_manager.HasStepsFromBeforePlay()) st.set_status("What was done before Play can be undone after Stop");
}

void redo(EditorState& st) {
    if (st.undo_redo_manager.CanRedo()) st.undo_redo_manager.Redo();
}

const EditCommand kCommands[] = {
    {"Undo", "Ctrl+Z", ImGuiMod_Ctrl | ImGuiKey_Z, false, [](const EditorState& st) { return st.undo_redo_manager.CanUndo(); },
     [](const EditorState& st) { return st.undo_redo_manager.GetUndoDescription(); }, undo},
    {"Redo", "Ctrl+Y", ImGuiMod_Ctrl | ImGuiKey_Y, false, [](const EditorState& st) { return st.undo_redo_manager.CanRedo(); },
     [](const EditorState& st) { return st.undo_redo_manager.GetRedoDescription(); }, redo},
    {"Cut", "Ctrl+X", ImGuiMod_Ctrl | ImGuiKey_X, true, any_selected, nullptr, to_selected<CutObjects>},
    {"Copy", "Ctrl+C", ImGuiMod_Ctrl | ImGuiKey_C, true, any_selected, nullptr, to_selected<CopyObjects>},
    {"Paste", "Ctrl+V", ImGuiMod_Ctrl | ImGuiKey_V, true,
     [](const EditorState& st) { return !st.clipboard.copied().empty() && open_scene(st); },
     [](const EditorState& st) { return "Paste " + st.clipboard.copied().what; }, [](EditorState& st) { PasteObjects(st, open_scene(st)); }},
    {"Duplicate", "Ctrl+D", ImGuiMod_Ctrl | ImGuiKey_D, true, any_selected, nullptr, to_selected<DuplicateObjects>},
    {"Delete", "Delete", ImGuiKey_Delete, true, any_selected, nullptr,
     [](EditorState& st) { if (const auto s = open_scene(st)) DeleteObjects(st, s, schizo::editor::top_objects(*s, st.selected_entity_id)); }},
    {"Select All", "Ctrl+A", ImGuiMod_Ctrl | ImGuiKey_A, true, [](const EditorState& st) { return open_scene(st) != nullptr; }, nullptr, select_all},
};

}  // namespace

void ShowEditMenu(EditorState& st) {
    if (ImGui::IsWindowAppearing()) LookAtClipboard(st);
    for (const EditCommand& c : kCommands) {
        if (&c != kCommands && c.of_objects != (&c)[-1].of_objects) ImGui::Separator();
        const bool possible = c.possible(st);
        if (ImGui::MenuItem((c.label && possible ? c.label(st) : c.name).c_str(), c.shortcut, false, possible)) c.run(st);
    }
    ImGui::Separator();
    if (ImGui::MenuItem("Graphics Settings...")) st.show_post_processing = st.focus_post_processing = true;
}

void EditKeys(EditorState& st, bool keys, bool object_keys) {
    if (!keys) return;
    for (const EditCommand& c : kCommands) {
        // Ctrl also snaps what is being dragged. A copy in the middle of it would be of an
        // object that is not where it will be.
        if (c.of_objects && (!object_keys || st.gizmo_dragging)) continue;
        if (ImGui::IsKeyChordPressed(c.keys)) c.run(st);
    }
}

void AddEditCommands(EditorState& st) {
    for (const EditCommand& c : kCommands) st.commands.add(c.name, "Edit", c.shortcut, [&st, run = c.run] { run(st); });
}

void LeaveClipboardAlone() {
    static std::string text;
    static const char* const file = std::getenv("GWS_TEST_CLIPBOARD");
    ImGuiPlatformIO& io = ImGui::GetPlatformIO();
    io.Platform_SetClipboardTextFn = [](ImGuiContext*, const char* t) {
        text = t;
        if (file) std::ofstream(std::filesystem::u8path(file), std::ios::binary) << text;
    };
    io.Platform_GetClipboardTextFn = [](ImGuiContext*) -> const char* {
        if (file) {
            std::ifstream in(std::filesystem::u8path(file), std::ios::binary);
            text.assign(std::istreambuf_iterator<char>(in), {});
        }
        return text.c_str();
    };
}
