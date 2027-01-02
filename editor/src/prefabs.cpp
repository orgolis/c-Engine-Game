#include "prefabs.h"

#include "asset_browser_panel.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "mesh_renderer_component.h"
#include "prefab_copies.h"
#include "save_files.h"           // disk_path
#include "scene.h"
#include "scene_serializer.h"
#include "transform.h"
#include "undo_commands.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <filesystem>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

using schizo::editor::SceneSerializer;

static std::string text_of(const std::filesystem::path& p) {
    const auto s = p.generic_u8string();
    return std::string(s.begin(), s.end());
}

// Its size and when it was written: whoever writes it changes one of them.
static std::pair<std::uintmax_t, std::filesystem::file_time_type> file_now(const std::string& path) {
    const std::filesystem::path p = schizo::scene::disk_path(path);
    std::error_code gone;                                    // then both are values that no file has
    return {std::filesystem::file_size(p, gone), std::filesystem::last_write_time(p, gone)};
}

std::string SaveAsPrefab(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& object, const std::string& folder) {
    if (!object) return {};
    const std::filesystem::path dir = schizo::scene::disk_path(folder);
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);   // a project has no assets/prefabs before its first one
    const auto file = schizo::editor::assetops::unique_sibling(
        dir / schizo::scene::disk_path(schizo::editor::prefab_file_name(object->GetName()) + ".prefab"));

    // While the game runs, the world may have been moved.
    const glm::vec3 at = std::as_const(*object).GetTransform()->GetLocalPosition(), moved = st.world_streaming.total_shift();
    const bool move = !object->GetParent() && moved != glm::vec3(0.0f);
    std::string why = "there is no name left for it in " + folder;
    if (move) object->GetTransform()->SetLocalPosition(at - moved);
    const bool saved = !file.empty() && SceneSerializer::SavePrefab(text_of(file), object, st.ecs_bridge, &why);
    if (move) object->GetTransform()->SetLocalPosition(at);
    if (!saved) {
        st.set_status(object->GetName() + " was not saved as a prefab: " + why);
        return {};
    }
    // What it was made of is its first copy.
    std::vector<std::shared_ptr<schizo::scene::Entity>> all;
    const std::function<void(const std::shared_ptr<schizo::scene::Entity>&)> take = [&](const auto& o) {
        all.push_back(o);
        for (const auto& c : o->GetChildren()) take(c);
    };
    take(object);
    if (st.editor_scene && st.editor_scene->GetScene() && st.editor_scene->GetScene()->GetEntityById(object->GetId()) == object) {
        schizo::editor::prefab_copies().link(all, text_of(file));
        st.editor_scene->MarkModified();
    }
    st.set_status("Saved " + text_of(file.lexically_proximate(std::filesystem::current_path(ec))));
    if (st.asset_browser) st.asset_browser->RefreshAssets();
    return text_of(file.filename());
}

bool PlacePrefab(EditorState& st, const std::string& path, const std::shared_ptr<schizo::scene::Entity>& parent,
                 const std::optional<glm::vec3>& on) {
    const auto scene = st.editor_scene ? st.editor_scene->GetScene() : nullptr;
    if (!scene) return false;
    const std::string name = text_of(schizo::scene::disk_path(path).stem());
    std::string why;
    const auto made = AddObjects(st, scene, "Place " + name, [&] {
        const std::size_t before = scene->GetEntities().size();
        const auto root = SceneSerializer::LoadPrefab(path, scene, st.ecs_bridge, nullptr, &why);
        if (root && parent) root->SetParent(parent);
        const glm::vec3 moved = st.world_streaming.total_shift();
        for (std::size_t i = before; i < scene->GetEntities().size() && moved != glm::vec3(0.0f); ++i)
            if (const auto& o = scene->GetEntities()[i]; !o->GetParent())
                o->GetTransform()->SetLocalPosition(std::as_const(*o).GetTransform()->GetLocalPosition() + moved);
        if (!root) return;
        const auto& all = scene->GetEntities();
        schizo::editor::prefab_copies().link({all.begin() + static_cast<std::ptrdiff_t>(before), all.end()}, path);
        if (!on) return;
        // A box, a ball and the like have their middle in the middle, a model stands on its feet.
        const auto* mesh = std::as_const(*root).GetMeshComponent();
        const bool  solid = root->GetComponent<schizo::scene::MeshRendererComponent>() && (!mesh || mesh->mesh_path.empty());
        root->GetTransform()->SetWorldPosition(*on + glm::vec3(0.0f, solid ? root->GetTransform()->GetLocalScale().y * 0.5f : 0.0f, 0.0f));
    });
    if (made.empty()) st.set_status(name + " was not placed: " + why);
    return !made.empty();
}

bool EnsurePrefabStage(EditorState& st) {
    const std::string& path = st.asset_inspector.rel_path();
    if (path.empty()) return false;
    const auto file = file_now(path);
    const bool other = st.prefab_edit_path != path || !st.prefab_stage;
    if (other || (file != st.prefab_file && !st.prefab_dirty)) {
        // Don't lose edits to the prefab being left: while it cannot be saved, it stays.
        if (!st.prefab_not_saved_why.empty() || !FlushPrefabEdits(st)) return false;
        st.prefab_stage  = std::make_shared<schizo::scene::Scene>("prefab-stage");
        st.prefab_bridge = std::make_shared<schizo::editor::EcsSceneBridge>();
        st.prefab_bridge->sync_and_run(st.prefab_stage);     // from now on that is its scene
        std::string why;
        auto root = SceneSerializer::OpenPrefab(path, st.prefab_stage, st.prefab_bridge.get(), &why);
        if (!root) st.set_status(path + " cannot be edited here: " + why);
        if (!other) st.asset_inspector.Refresh();
        st.prefab_edit_path = path;
        st.prefab_file      = file;
        st.prefab_root_id     = root ? root->GetId() : 0;
        st.prefab_selected_id = st.prefab_root_id;
        st.prefab_dirty       = false;
    }
    st.prefab_bridge->sync_and_run(st.prefab_stage);         // what was switched off or deleted since the last frame
    return st.prefab_root_id != 0;
}

bool FlushPrefabEdits(EditorState& st) {
    if (!st.prefab_dirty || !st.prefab_stage || st.prefab_edit_path.empty()) return true;
    if (auto root = st.prefab_stage->GetEntityById(st.prefab_root_id)) {
        if (!SceneSerializer::SavePrefab(st.prefab_edit_path, root, st.prefab_bridge.get(), &st.prefab_not_saved_why)) {
            spdlog::error("Prefab not saved to {}: {}", st.prefab_edit_path, st.prefab_not_saved_why);
            return false;
        }
        st.prefab_file = file_now(st.prefab_edit_path);
        st.set_status("Saved " + st.prefab_edit_path);
        st.asset_inspector.Refresh();   // size and timestamp changed
    }
    st.prefab_dirty = false;
    st.prefab_not_saved_why.clear();
    return true;
}

void PrefabChanged(EditorState& st) {
    st.prefab_dirty = true;
    if (st.prefab_not_saved_why.empty() && !ImGui::IsAnyItemActive()) FlushPrefabEdits(st);
}

bool PrefabStageIsCurrent(const EditorState& st) {
    return st.prefab_dirty || (!st.prefab_edit_path.empty() && file_now(st.prefab_edit_path) == st.prefab_file);
}
