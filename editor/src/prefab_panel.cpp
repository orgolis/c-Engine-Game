#include "prefab_panel.h"

#include "component_inspector.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "object_edits.h"
#include "prefab_copies.h"
#include "prefab_part.h"
#include "prefabs.h"
#include "save_files.h"           // disk_path
#include "scene.h"
#include "scene_playback_manager.h"
#include "undo_commands.h"

#include <imgui.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using schizo::editor::ObjectChange;
using schizo::editor::ObjectState;
using schizo::editor::prefab_copies;
using schizo::editor::PrefabCopies;
using schizo::scene::Entity;
using schizo::scene::PrefabPart;
using Object = std::shared_ptr<Entity>;

namespace {

bool playing(const EditorState& st) { return st.scene_playback_manager && st.scene_playback_manager->IsPlaying(); }

void follow_now(EditorState& st) {
    prefab_copies().look();
    if (prefab_copies().follow(st.editor_scene->GetScene(), st.ecs_bridge)) st.editor_scene->MarkModified();
}

std::string bytes_of(const std::string& file) {
    std::ifstream in(schizo::scene::disk_path(file), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

void each_below(const Object& o, const std::function<void(const Object&)>& one) {
    one(o);
    for (const auto& c : o->GetChildren()) each_below(c, one);
}

/// A change of an object's settings and gameplay components, as one undo step.
void edit(EditorState& st, const Object& o, const std::string& what, const std::function<void()>& change) {
    st.undo_redo_manager.FinishOpenEdits();
    const ObjectState                     was = ObjectState::of(*o);
    schizo::editor::CoalescedEdit         gameplay;
    if (st.ecs_bridge) gameplay.before = schizo::editor::component_state(*st.ecs_bridge, *o);
    change();
    if (st.ecs_bridge) gameplay.after = schizo::editor::component_state(*st.ecs_bridge, *o);
    schizo::editor::keep_changed_components(gameplay);
    const auto made = std::make_shared<const ObjectChange>(ObjectChange::between(was, ObjectState::of(*o)));
    if (made->empty() && gameplay.before.empty() && gameplay.after.empty()) return;
    st.editor_scene->MarkModified();
    const auto put = [&st, made, gameplay](bool after) {
        return [&st, made, gameplay, after](Entity& e) {
            made->apply(e, after);
            if (const auto& state = after ? gameplay.after : gameplay.before; st.ecs_bridge && !state.empty())
                schizo::editor::apply_component_state(*st.ecs_bridge, e, state);
        };
    };
    PushObjectStep(st, o, what, put(true), put(false));
}

/// Something is written into the prefab's file, and every copy follows it. Undo writes the file
/// as it was, and this copy has again what is different on it.
void write_to_prefab(EditorState& st, const Object& top, const std::string& what, const std::function<bool(std::string&)>& write) {
    st.undo_redo_manager.FinishOpenEdits();
    if (!FlushPrefabEdits(st)) return;
    const std::string file = top->GetPrefabPart()->file, before = bytes_of(file);
    follow_now(st);      // what somebody else has written meanwhile comes first
    std::vector<std::pair<Object, std::shared_ptr<PrefabPart>>> parts;
    each_below(top, [&](const Object& o) { parts.emplace_back(o, o->GetPrefabPart() ? std::make_shared<PrefabPart>(*o->GetPrefabPart()) : nullptr); });
    std::string why;
    if (!write(why)) {
        st.set_status("The prefab was not changed: " + (why.empty() ? std::string("it cannot be written") : why));
        return;
    }
    follow_now(st);
    const auto put = [&st, file](const std::string& text) {
        std::ofstream(schizo::scene::disk_path(file), std::ios::binary | std::ios::trunc) << text;
    };
    st.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
        [&st, put, after = bytes_of(file)] { put(after); follow_now(st); },
        [&st, put, before, parts, file] {
            put(before);
            prefab_copies().look();
            const auto now = prefab_copies().version(file);
            for (const auto& [o, part] : parts) {
                if (!part) { o->DropPrefabPart(); continue; }
                PrefabPart& p = o->MakePrefabPart();
                p = *part;
                if (p.file == file) p.version = now;
            }
            follow_now(st);
        },
        what));
    st.set_status(what + ": " + file);
}

}  // namespace

bool ShowPrefabCopy(EditorState& st, const Object& object) {
    const PrefabPart* part = object ? object->GetPrefabPart() : nullptr;
    if (!part || !st.editor_scene) return false;
    bool did = false;
    PrefabCopies&     copies = prefab_copies();
    const Object      top    = PrefabCopies::top_of(object);
    const std::string file   = part->file;
    const auto        name   = schizo::scene::disk_path(file).stem().generic_u8string();
    const std::string called(name.begin(), name.end());
    const auto        version = copies.version(file);

    ImGui::Separator();
    ImGui::PushID("prefab copy");
    ImGui::TextColored(ImVec4(0.55f, 0.78f, 1.0f, 1.0f), object == top ? "A copy of the prefab %s" : "Part of a copy of the prefab %s", called.c_str());
    if (!version) {
        ImGui::TextWrapped("%s cannot be read, so this copy stays as it is.", file.c_str());
    } else {
        const bool still = playing(st);
        if (still) ImGui::TextDisabled("(what is different is written to the prefab after Stop)");
        ImGui::BeginDisabled(still);
        const auto own = copies.own(object, st.ecs_bridge);
        const auto without = [&](std::size_t i) { auto rest = own; rest.erase(rest.begin() + static_cast<std::ptrdiff_t>(i)); return rest; };
        if (own.empty()) ImGui::TextDisabled("This object is as the file says.");
        else if (ImGui::TreeNodeEx("##own", ImGuiTreeNodeFlags_DefaultOpen, own.size() == 1 ? "%zu thing is different here" : "%zu things are different here", own.size())) {
            for (std::size_t i = 0; i < own.size(); ++i) {
                ImGui::PushID(static_cast<int>(i));
                const std::string words = schizo::editor::words_for_own(own[i]);
                if (ImGui::SmallButton("Reset")) did = true, edit(st, object, "Reset " + words + " (" + object->GetName() + ")", [&] { copies.reset(object, without(i), st.ecs_bridge); });
                ImGui::SameLine();
                if (ImGui::SmallButton("Apply")) did = true,
                    write_to_prefab(st, top, "Apply " + words + " to the prefab", [&](std::string& why) { return copies.apply(object, without(i), st.ecs_bridge, &why); });
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Writes it into the prefab: every copy that has nothing of its own there gets it");
                ImGui::SameLine();
                ImGui::TextUnformatted(words.c_str());
                ImGui::PopID();
            }
            ImGui::TreePop();
        }
        const std::size_t gone = copies.gone(top).size(), more = PrefabCopies::added(top).size();
        if (more) ImGui::TextDisabled(more == 1 ? "%zu object was added to this copy" : "%zu objects were added to this copy", more);
        if (gone) {
            ImGui::TextDisabled(gone == 1 ? "%zu object of the prefab was deleted here" : "%zu objects of the prefab were deleted here", gone);
            ImGui::SameLine();
            if (ImGui::SmallButton("Bring Back")) did = true,
                AddObjects(st, st.editor_scene->GetScene(), "Bring back what belongs to " + called,
                           [&] { copies.bring_back(st.editor_scene->GetScene(), top, st.ecs_bridge); }, /*select=*/false);
        }
        if (!own.empty()) {
            if (ImGui::Button("Reset All")) did = true, edit(st, object, "Reset " + object->GetName() + " to the prefab", [&] { copies.reset(object, {}, st.ecs_bridge); });
            ImGui::SameLine();
        }
        if (ImGui::Button("Apply the Whole Copy")) did = true,
            write_to_prefab(st, top, "Apply " + top->GetName() + " to the prefab", [&](std::string& why) { return copies.apply_all(top, st.ecs_bridge, &why); });
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("The prefab becomes this copy as it stands, with every object that was added and without those\n"
                              "that were deleted. Its name and its place stay as they are in the file.");
        ImGui::SameLine();
        ImGui::EndDisabled();
    }
    ImGui::BeginDisabled(playing(st));
    if (ImGui::Button("Unlink")) {
        st.undo_redo_manager.FinishOpenEdits();
        std::vector<std::pair<Object, PrefabPart>> parts;
        each_below(top, [&](const Object& o) { if (o->GetPrefabPart() && o->GetPrefabPart()->file == file) parts.emplace_back(o, *o->GetPrefabPart()); });
        PrefabCopies::unlink(top);
        st.editor_scene->MarkModified();
        st.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
            [&st, parts] { for (const auto& [o, p] : parts) o->DropPrefabPart(); st.editor_scene->MarkModified(); },
            [&st, parts] { for (const auto& [o, p] : parts) o->MakePrefabPart() = p; st.editor_scene->MarkModified(); }, "Unlink " + top->GetName()));
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("This copy does not follow the prefab any more and stays as it is now");
    ImGui::EndDisabled();
    ImGui::PopID();
    ImGui::Separator();
    return did;
}

void FollowPrefabs(EditorState& st) {
    if (!st.editor_scene || playing(st)) return;
    // The files are looked at once a second; objects that come back by Undo, at once.
    static auto     next = std::chrono::steady_clock::now();
    static uint64_t tree = 0;
    const auto      now  = std::chrono::steady_clock::now();
    const uint64_t  is   = schizo::scene::detail::hierarchy_generation();
    const bool      look = now >= next;
    if (look) next = now + std::chrono::seconds(1);
    const bool news = look && prefab_copies().look();
    if (!news && tree == is) return;
    // A value that is being dragged right now is not taken away from the one who drags it.
    if (ImGui::IsAnyItemActive() || st.gizmo_dragging) return;
    if (prefab_copies().follow(st.editor_scene->GetScene(), st.ecs_bridge)) {
        st.editor_scene->MarkModified();
        if (news) st.set_status("The copies of a prefab follow its file");
    }
    tree = schizo::scene::detail::hierarchy_generation();
}
