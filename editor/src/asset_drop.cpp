// ============================================================================
// Files dropped on the scene, in the hierarchy or in the viewport.
//
// What a file does is decided in asset_drop.h, which knows no ImGui and has a
// check of its own; here it is only done. So the hierarchy and the viewport
// cannot come to different opinions about a texture.
// ============================================================================

#include "asset_drop.h"

#include "asset_browser_panel.h"
#include "asset_path_util.h"       // import_asset_into_project
#include "audio_components.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "editor_windows.h"
#include "open_documents.h"
#include "mesh_renderer_component.h"
#include "prefabs.h"
#include "scene.h"
#include "script_component.h"
#include "terrain_component.h"
#include "undo_commands.h"
#include "viewport_pick.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <functional>
#include <memory>
#include <string>
#include <utility>

// Accept ANY asset payload and hand back the path it carries.
//
// The browser tags a drag by the file's kind so a typed slot can refuse the
// wrong thing, but a general drop target wants all of them -- the decision
// about what a file MEANS is made from its extension, not from which payload
// tag it arrived under. That matters for one case in particular: an .hdr is
// dragged as a TEXTURE_ASSET, and treating it as a plain texture would set an
// object's albedo to an equirectangular sky.
std::string accept_any_asset_payload() {
    using AB = schizo::editor::AssetBrowserPanel;
    static const char* const kAll[] = {
        AB::kPayloadMesh, AB::kPayloadTexture, AB::kPayloadAudio, AB::kPayloadScript,
        AB::kPayloadScene, AB::kPayloadMaterial, AB::kPayloadPrefab, AB::kPayloadOther,
    };
    for (const char* tag : kAll) {
        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(tag)) {
            const char* p = static_cast<const char*>(pl->Data);
            if (p && p[0]) return p;
        }
    }
    return {};
}

void apply_asset_drop(EditorState& editor_state,
                      const std::shared_ptr<schizo::scene::Entity>& target,
                      const std::string& path) {
    namespace ad = schizo::editor::assetdrop;
    using namespace schizo::scene;

    auto scene = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr;
    if (!scene || path.empty()) return;

    const ad::Kind kind = ad::kind_of(path);

    // Describe the target from the real scene, then let the rules decide.
    ad::Target t;
    std::string name = "this object";
    std::shared_ptr<MeshRendererComponent> mr;
    std::shared_ptr<TerrainComponent> terrain;
    if (target) {
        t.exists = true;
        name     = target->GetName();
        mr       = target->GetComponent<MeshRendererComponent>();
        terrain  = target->GetComponent<TerrainComponent>();
        t.has_mesh_renderer  = (mr != nullptr);
        t.has_terrain        = (terrain != nullptr);
        t.has_material_asset = mr && mr->HasMaterial();
        if (t.has_material_asset) {
            for (const auto& e : scene->GetEntities()) {
                if (!e || e == target) continue;
                if (auto other = e->GetComponent<MeshRendererComponent>())
                    if (other->GetMaterialPath() == mr->GetMaterialPath()) ++t.material_sharers;
            }
        }
    }

    const ad::Decision d = ad::decide(kind, t, name);
    // Each of these is one undo step.
    const auto edit = [&](const std::function<void()>& change) { EditObject(editor_state, target, change); };
    // An imported model ignores the object's material until told to use it; dropping one on it
    // is that instruction (0.9.24).
    const auto use_it = [&] {
        if (const auto* mc = std::as_const(*target).GetMeshComponent(); mc && !mc->mesh_path.empty()) mr->SetOverrideAssetMaterial(true);
    };

    switch (d.action) {
        case ad::Action::Reject:
            break;

        case ad::Action::SetSceneSky:
            EditScene(editor_state, [&] { scene->SetSkyHdr(path); });
            break;

        case ad::Action::SetObjectMaterial:
            edit([&] { mr->SetMaterialPath(path); use_it(); });
            break;

        case ad::Action::SetTerrainLayerMaterial:
            edit([&] { terrain->SetLayerMaterial(editor_state.terrain_paint_layer, path); });
            break;

        case ad::Action::SetTerrainLayerTexture:
            edit([&] { terrain->SetLayerPath(editor_state.terrain_paint_layer, path); });
            break;

        case ad::Action::SetInlineAlbedo:
            edit([&] { mr->SetAlbedoTexturePath(path); use_it(); });
            break;

        case ad::Action::SetMaterialAlbedo: {
            // Changes the file, and not the scene, which has only its path.
            const std::string mat_path = mr->GetMaterialPath();
            const auto read = [&] { return editor_state.material_assets ? editor_state.material_assets->get(mat_path) : nullptr; };
            const gws::assets::MaterialDesc* const now = read();
            if (!now) {
                editor_state.set_status("Nothing changed: " + mat_path + " cannot be read");
                return;
            }
            gws::assets::MaterialDesc next = *now;
            next.albedo_map = path;
            EditMaterial(editor_state, mat_path, next);
            editor_state.undo_redo_manager.FinishOpenEdits();
            if (const auto* done = read(); !done || done->albedo_map != path) return;   // the status line says why
            break;
        }

        case ad::Action::AddScript:
            edit([&] {
                auto sc = target->GetComponent<ScriptComponent>();
                if (!sc) sc = target->AddComponent<ScriptComponent>();
                sc->SetScriptPath(path);
            });
            editor_state.script_system.force_reload(target->GetId());
            break;

        case ad::Action::SetMesh: {
            // Meshes are dragged with their ABSOLUTE path so they can be
            // imported from outside the project; the entity stores the
            // project-relative one the import produced.
            const std::string proj = schizo::editor::import_asset_into_project(path, "models");
            if (proj.empty()) {
                editor_state.set_status("Mesh not found on disk: " + path);
                return;
            }
            edit([&] { target->SetMesh(proj); });
            break;
        }

        case ad::Action::AttachAudio:
            edit([&] {
                auto src = target->GetComponent<AudioSourceComponent>();
                if (!src) src = target->AddComponent<AudioSourceComponent>();
                src->SetClipPath(path);
                src->SetClipGuid(AudioGuidFromPath(path));
            });
            break;

        case ad::Action::InstantiatePrefab:
            if (!PlacePrefab(editor_state, path, target)) return;      // the status line says why
            break;

        case ad::Action::LoadScene:
            OpenScene(editor_state, path);
            break;
    }

    editor_state.set_status(d.message);
    if (d.action == ad::Action::Reject) spdlog::info("[drop] refused: {}", d.message);
    else                                spdlog::info("[drop] {} -> {}", path, d.message);
}

void drop_on_viewport(EditorState& editor_state, const std::string& path, float x, float y, float width, float height) {
    namespace ad = schizo::editor::assetdrop;
    const auto scene = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr;
    // A prefab stands by itself. What is under the mouse is nearly always the ground, and below
    // that it would get its scale: sixty times as wide on the ground of a new project.
    const auto target = ad::kind_of(path) == ad::Kind::Prefab ? nullptr :
        schizo::editor::DropTargetAt(scene, editor_state.viewport_camera, x, y, width, height);
    apply_asset_drop(editor_state, target, path);
}
