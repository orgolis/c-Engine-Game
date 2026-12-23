#include "editor_windows.h"

#include "asset_browser_panel.h"
#include "asset_file_ops.h"
#include "asset_inspector.h"
#include "assets/exact_numbers.h"
#include "audio/audio_engine.h"
#include "audio_components.h"
#include "biome.h"
#include "biome_water.h"
#include "camera_component.h"
#include "collider_component.h"
#include "component_inspector.h"
#include "curve_editor.h"
#include "dry_volume_component.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "fog_volume_component.h"
#include "foliage.h"
#include "light_component.h"
#include "logic_script_panel.h"
#include "material_asset_cache.h"
#include "material_editor_panel.h"
#include "mesh_renderer_component.h"
#include "npc_agent_component.h"
#include "particle_emitter_component.h"
#include "scene.h"
#include "scene_component_reflect.h"
#include "scene_serializer.h"
#include "script_component.h"
#include "script_params.h"
#include "terrain_brush.h"
#include "terrain_component.h"
#include "terrain_hydrology.h"
#include "terrain_stamps.h"
#include "transform_component.h"
#include "undo_commands.h"
#include "vscript/value.h"       // a logic script's fields
#include "water_component.h"
#include "water_tools.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/euler_angles.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <utility>
#include <vector>

// A water's look only: colours, waves, clarity, reflections (W4.4).
static void CopyWaterLookOnly(const schizo::scene::WaterComponent& a, schizo::scene::WaterComponent& b) {
    b.SetDeepColor(a.GetDeepColor());
    b.SetShallowColor(a.GetShallowColor());
    b.SetWaveHeight(a.GetWaveHeight());
    b.SetWaveSpeed(a.GetWaveSpeed());
    b.SetWaveScale(a.GetWaveScale());
    b.SetClarity(a.GetClarity());
    b.SetReflectivity(a.GetReflectivity());
}

// Looks to start from (W4.4): name, deep, shallow, wave height, speed (a
// river's flow), length, clarity, reflectivity.
struct WaterPreset {
    const char* name;
    glm::vec3 deep, shallow;
    float height, speed, length, clarity, reflect;
};
static const WaterPreset kWaterPresets[] = {
    {"Stream",       {0.03f, 0.10f, 0.09f}, {0.20f, 0.32f, 0.24f}, 0.02f,  1.6f, 2.0f,  2.0f,  0.70f},
    {"Muddy river",  {0.10f, 0.08f, 0.04f}, {0.32f, 0.26f, 0.15f}, 0.02f,  0.9f, 3.5f,  0.35f, 0.60f},
    {"Swamp",        {0.03f, 0.05f, 0.02f}, {0.14f, 0.17f, 0.07f}, 0.005f, 0.2f, 6.0f,  0.6f,  0.50f},
    {"Alpine lake",  {0.01f, 0.07f, 0.12f}, {0.08f, 0.33f, 0.36f}, 0.03f,  0.8f, 8.0f,  7.0f,  0.85f},
    {"Tropical sea", {0.00f, 0.12f, 0.22f}, {0.10f, 0.55f, 0.55f}, 0.18f,  1.0f, 14.0f, 12.0f, 0.80f},
};

// A water entity as it is, to put back (W4.2: undo of a split or a merge).
static void CopyWaterLook(const schizo::scene::WaterComponent& a, schizo::scene::WaterComponent& b) {
    b.SetSize(a.GetSize());
    b.SetDeepColor(a.GetDeepColor());
    b.SetShallowColor(a.GetShallowColor());
    b.SetWaveHeight(a.GetWaveHeight());
    b.SetWaveSpeed(a.GetWaveSpeed());
    b.SetWaveScale(a.GetWaveScale());
    b.SetClarity(a.GetClarity());
    b.SetReflectivity(a.GetReflectivity());
    b.SetPriority(a.GetPriority());
    b.SetRiverBed(a.GetRiverBed());
    b.SetPhysical(a.IsPhysical());
    if (a.HasMask()) b.SetMask(a.GetMaskNx(), a.GetMaskNz(), a.GetMask());
    b.SetPath(a.GetPath());
}

struct WaterSnapshot {
    std::string name;
    uint32_t parent = 0;
    glm::vec3 pos{0.0f};
    std::shared_ptr<schizo::scene::WaterComponent> water;
};
static WaterSnapshot SnapshotWater(schizo::scene::Entity& e) {
    WaterSnapshot s;
    s.name = e.GetName();
    s.parent = e.GetParent() ? e.GetParent()->GetId() : 0;
    s.pos = e.GetTransform()->GetWorldPosition();
    s.water = std::make_shared<schizo::scene::WaterComponent>();
    if (auto wc = e.GetComponent<schizo::scene::WaterComponent>()) CopyWaterLook(*wc, *s.water);
    return s;
}
static uint32_t RestoreWater(const std::shared_ptr<schizo::scene::Scene>& scene, const WaterSnapshot& s) {
    auto e = scene ? scene->CreateEntity(s.name) : nullptr;
    if (!e) return 0;
    if (auto p = s.parent ? FindEntityById(scene, s.parent) : nullptr) p->AddChild(e);
    e->GetTransform()->SetWorldPosition(s.pos);
    if (auto wc = e->AddComponent<schizo::scene::WaterComponent>()) CopyWaterLook(*s.water, *wc);
    return e->GetId();
}

// Write the staged prefab back to its file. False when that did not work: the
// changes stay on the stage, and ShowNotSaved asks what to do with them.
bool FlushPrefabEdits(EditorState& st) {
    if (!st.prefab_dirty || !st.prefab_stage || st.prefab_edit_path.empty()) return true;
    if (auto root = st.prefab_stage->GetEntityById(st.prefab_root_id)) {
        if (!schizo::editor::SceneSerializer::SavePrefab(st.prefab_edit_path, root, &st.prefab_not_saved_why)) {
            spdlog::error("Prefab not saved to {}: {}", st.prefab_edit_path, st.prefab_not_saved_why);
            return false;
        }
        st.set_status("Saved " + st.prefab_edit_path);
        st.asset_inspector.Refresh();   // size and timestamp changed
    }
    st.prefab_dirty = false;
    st.prefab_not_saved_why.clear();
    return true;
}

// Load the selected .prefab into its own scene, once. Re-selecting the same
// prefab is a no-op, so the stage survives across frames and holds edits.
static bool EnsurePrefabStage(EditorState& st) {
    const std::string& path = st.asset_inspector.rel_path();
    if (path.empty()) return false;
    if (st.prefab_edit_path == path && st.prefab_stage) return st.prefab_root_id != 0;

    // Don't lose edits to the prefab being left: while it cannot be saved, it stays.
    if (!st.prefab_not_saved_why.empty() || !FlushPrefabEdits(st)) return false;
    st.prefab_stage = std::make_shared<schizo::scene::Scene>("prefab-stage");
    std::string why;
    auto root = schizo::editor::SceneSerializer::OpenPrefab(path, st.prefab_stage, &why);
    if (!root) st.set_status(path + " cannot be edited here: " + why);
    st.prefab_edit_path = path;
    st.prefab_root_id     = root ? root->GetId() : 0;
    st.prefab_selected_id = st.prefab_root_id;
    st.prefab_dirty       = false;
    return st.prefab_root_id != 0;
}

// Restores the scene's unsaved flag and writes the prefab when the gesture ends.
// RAII because ShowInspector returns from several places, and a guard that only
// ran on the last one would leave the scene falsely dirty on all the others.
struct PrefabEditGuard {
    EditorState* st = nullptr;
    bool active = false;
    bool prev_unsaved = false;

    ~PrefabEditGuard() {
        if (!active || !st || !st->editor_scene) return;
        if (st->editor_scene->HasUnsavedChanges() && !prev_unsaved) {
            st->prefab_dirty = true;
            st->editor_scene->SetUnsavedChanges(prev_unsaved);
        }
        // Written when nothing is being dragged, not every frame: a slider held
        // for two seconds would otherwise rewrite the file 120 times. And not
        // again and again when it does not work: ShowNotSaved has a button for that.
        if (st->prefab_dirty && st->prefab_not_saved_why.empty() && !ImGui::IsAnyItemActive()) FlushPrefabEdits(*st);
    }
};

// The Inspector's asset half. Facts and preview come from the snapshot the
// AssetInspector took when the selection changed, never from the disk.
static void DrawAssetInspector(EditorState& editor_state) {
    schizo::editor::AssetInspector& ai = editor_state.asset_inspector;
    const auto& p = ai.properties();

    if (!p.valid) {
        ImGui::TextDisabled("%s", ai.rel_path().c_str());
        ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f), "This file no longer exists.");
        if (ImGui::Button("Clear selection")) ai.Clear();
        return;
    }

    ImGui::TextUnformatted(p.name.c_str());
    ImGui::TextDisabled("%s", p.type.c_str());
    ImGui::Separator();

    if (ImGui::BeginTable("##asset_facts", 2, ImGuiTableFlags_SizingStretchProp)) {
        auto row = [](const char* k, const std::string& v) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextDisabled("%s", k);
            ImGui::TableSetColumnIndex(1); ImGui::TextWrapped("%s", v.c_str());
        };
        row("Path", ai.rel_path());
        if (p.is_dir) {
            row("Contents", std::to_string(p.file_count) + " files, " +
                            std::to_string(p.dir_count) + " folders");
        }
        row("Size", schizo::editor::assetops::human_size(p.size_bytes));
        row("Modified", p.modified.empty() ? "unknown" : p.modified);
        if (p.read_only) row("Attributes", "Read-only");
        ImGui::EndTable();
    }

    // A MATERIAL gets the real editor rather than a text dump. This is the
    // whole point of selecting one: every control existed already, but reaching
    // them meant selecting an object that already had this material assigned --
    // impossible for a material not yet on anything, and impossible forever for
    // a terrain layer, since terrain carries no MeshRenderer.
    if (p.type == "Material" && editor_state.material_editor && editor_state.material_assets) {
        ImGui::Separator();
        editor_state.material_editor->RenderForPath(ai.rel_path(), editor_state.material_assets);
        ImGui::Separator();
        if (ImGui::Button("Reveal")) schizo::editor::AssetBrowserPanel::OsReveal(ai.abs_path());
        ImGui::SameLine();
        if (ImGui::Button("Copy Path")) ImGui::SetClipboardText(ai.rel_path().c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("Drag this onto an object or a terrain layer to use it.");
        return;
    }

    ImGui::Separator();

    // Actions. A .scene is the one asset type the editor can act on directly;
    // everything else hands off to the OS, which is honest about what exists.
    if (p.type == "Scene") {
        if (ImGui::Button("Open Scene") && editor_state.editor_scene) OpenScene(editor_state, ai.rel_path());
        ImGui::SameLine();
    }
    if (!p.is_dir) {
        if (ImGui::Button("Open Externally")) schizo::editor::AssetBrowserPanel::OsOpen(ai.abs_path());
        ImGui::SameLine();
    }
    if (ImGui::Button("Reveal")) schizo::editor::AssetBrowserPanel::OsReveal(ai.abs_path());
    ImGui::SameLine();
    if (ImGui::Button("Copy Path")) ImGui::SetClipboardText(ai.rel_path().c_str());

    // Text preview. Text assets are the ones where the whole point is the
    // content -- a .mat or a .vfx is a handful of lines, and showing them saves
    // a round trip through an external editor just to check a value.
    if (ai.previewable()) {
        ImGui::Separator();
        ImGui::TextDisabled("Contents%s", ai.preview_truncated() ? " (first 8 KB)" : "");
        ImGui::InputTextMultiline("##asset_preview",
                                  const_cast<char*>(ai.preview().c_str()),
                                  ai.preview().size() + 1,
                                  ImVec2(-1.0f, ImGui::GetTextLineHeight() * 14.0f),
                                  ImGuiInputTextFlags_ReadOnly);
    } else if (!p.is_dir) {
        ImGui::Separator();
        ImGui::TextDisabled("No text preview (binary file).");
    }
}

void ShowInspector(EditorState& editor_state) {
    if (!editor_state.show_inspector) return;

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove;  // Fixed position
    if (editor_state.gizmo_dragging) {
        flags |= ImGuiWindowFlags_NoInputs;  // Disable input when dragging in viewport
    }

    ImGui::Begin("Inspector", &editor_state.show_inspector, flags);  // docked window = child; End() must always run
    {
        auto scene = editor_state.editor_scene->GetScene();

        // One selection between entities and assets: whichever was picked last
        // wins. Detected rather than pushed, so the ten places that assign an
        // entity id need no knowledge of the asset browser.
        if (editor_state.selected_entity_id != editor_state.prev_selected_entity) {
            editor_state.prev_selected_entity = editor_state.selected_entity_id;
            if (editor_state.selected_entity_id != 0) editor_state.asset_inspector.Clear();
        }

        // A PREFAB is inspected as an object: the staging scene and its root
        // replace the live scene and the selection, and everything below runs
        // unchanged against them.
        uint32_t inspect_id = editor_state.selected_entity_id;
        PrefabEditGuard prefab_guard;
        if (editor_state.selected_entity_id == 0 &&
            editor_state.asset_inspector.HasSelection() &&
            editor_state.asset_inspector.properties().type == "Prefab" &&
            EnsurePrefabStage(editor_state)) {
            scene      = editor_state.prefab_stage;
            inspect_id = editor_state.prefab_root_id;

            prefab_guard.st            = &editor_state;
            prefab_guard.active        = true;
            prefab_guard.prev_unsaved  = editor_state.editor_scene->HasUnsavedChanges();

            ImGui::TextColored(ImVec4(0.55f, 0.78f, 1.0f, 1.0f), "Editing prefab");
            ImGui::TextDisabled("%s", editor_state.prefab_edit_path.c_str());
            ImGui::TextWrapped("Changes save to the asset, not to the scene. Objects already "
                               "placed from this prefab are separate copies and do not follow.");
            if (ImGui::SmallButton("Save now")) {
                editor_state.prefab_dirty = true;
                FlushPrefabEdits(editor_state);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Reload")) {
                editor_state.prefab_edit_path.clear();   // forces a fresh load
                editor_state.prefab_dirty = false;
                editor_state.prefab_not_saved_why.clear();
            }
            ImGui::SameLine();
            ImGui::TextDisabled(editor_state.prefab_dirty ? "unsaved" : "saved");

            // A prefab is a subtree, and the inspector shows one entity. Without
            // this, a prefab with children could only ever have its ROOT edited
            // -- which is the half of "all properties and children" that would
            // have been quietly missing.
            if (auto stage_root = scene->GetEntityById(editor_state.prefab_root_id)) {
                std::function<void(const std::shared_ptr<schizo::scene::Entity>&, int)> row =
                    [&](const std::shared_ptr<schizo::scene::Entity>& e, int depth) {
                        if (!e) return;
                        ImGui::PushID(static_cast<int>(e->GetId()));
                        if (depth) ImGui::Indent(12.0f * depth);
                        if (ImGui::Selectable(e->GetName().c_str(),
                                              editor_state.prefab_selected_id == e->GetId()))
                            editor_state.prefab_selected_id = e->GetId();
                        if (depth) ImGui::Unindent(12.0f * depth);
                        ImGui::PopID();
                        for (const auto& c : e->GetChildren()) row(c, depth + 1);
                    };
                if (!stage_root->GetChildren().empty()) {
                    ImGui::TextDisabled("Parts");
                    ImGui::BeginChild("##prefab_tree", ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 5.0f), true);
                    row(stage_root, 0);
                    ImGui::EndChild();
                }
            }
            if (editor_state.prefab_selected_id != 0) inspect_id = editor_state.prefab_selected_id;
            ImGui::Separator();
        }

        if (!prefab_guard.active &&
            editor_state.selected_entity_id == 0 && editor_state.asset_inspector.HasSelection()) {
            DrawAssetInspector(editor_state);
            // Return, rather than falling through to the entity lookup below --
            // which, with no entity selected, printed "Entity not found"
            // underneath every selected asset from v0.7.13 until this was found.
            ImGui::End();
            return;
        }
        if (!scene || inspect_id == 0) {
            ImGui::TextDisabled("No entity selected.");
            if (scene) {
                // ---- Scene Environment (scene-bound sky) ----
                ImGui::Separator();
                ImGui::TextUnformatted("Scene Environment");
                ImGui::TextDisabled("Each scene stores its own sky HDR.");

                char sky[260]; std::snprintf(sky, sizeof(sky), "%s", scene->GetSkyHdr().c_str());
                ImGui::SetNextItemWidth(-90);
                if (ImGui::InputText("Sky HDR", sky, sizeof(sky))) {
                    scene->SetSkyHdr(sky); editor_state.editor_scene->MarkModified();
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("TEXTURE_ASSET")) {
                        scene->SetSkyHdr(std::string(static_cast<const char*>(pl->Data)));
                        editor_state.editor_scene->MarkModified();
                    }
                    ImGui::EndDragDropTarget();
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Clear")) { scene->SetSkyHdr(""); editor_state.editor_scene->MarkModified(); }
                if (scene->GetSkyHdr().empty()) ImGui::TextDisabled("(procedural gradient sky)");
                ImGui::TextDisabled("Drag an .hdr here, or type a project-relative path.");

                float intensity = scene->GetSkyIntensity();
                ImGui::SetNextItemWidth(-90);
                if (ImGui::DragFloat("Sky Intensity", &intensity, 0.02f, 0.0f, 10.0f)) {
                    scene->SetSkyIntensity(intensity); editor_state.editor_scene->MarkModified();
                }
                bool sky_fixed = scene->GetSkyFixedExposure();
                if (ImGui::Checkbox("Sky ignores exposure", &sky_fixed)) {
                    scene->SetSkyFixedExposure(sky_fixed); editor_state.editor_scene->MarkModified();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Off: the sky brightens and darkens with the eye's adaptation, so under\n"
                                      "dark trees it can wash out to white. On: the sky keeps one exposure\n"
                                      "(set its brightness with Sky Intensity, about 1).");
                ImGui::Dummy(ImVec2(0, 4));
                ImGui::TextWrapped("The sky updates live as you change this. Save the scene to keep it.");

                // The scene's air (0.9.4): its fog, kept with the scene like the sky.
                ImGui::Separator();
                ImGui::TextUnformatted("Atmosphere");
                schizo::scene::SceneAtmosphere atm = scene->GetAtmosphere();
                bool changed = ImGui::Checkbox("Fog##atm", &atm.fog);
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Volumetric fog over the whole scene, lit by the sun, the lamps and the sky.\n"
                                      "Shown where the player's quality allows volumetric fog (Medium and up).");
                if (atm.fog) {
                    changed |= ImGui::SliderFloat("Density##atm", &atm.density, 0.0f, 0.08f, "%.4f", ImGuiSliderFlags_Logarithmic);
                    changed |= ImGui::DragFloat("Height##atm", &atm.height_base, 0.5f, -500.0f, 2000.0f, "%.1f m");
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Densest at and below this height");
                    changed |= ImGui::SliderFloat("Thins above##atm", &atm.height_falloff, 0.0f, 0.5f, "%.3f");
                    changed |= ImGui::SliderFloat("Range##atm", &atm.range, 20.0f, 400.0f, "%.0f m");
                    changed |= ImGui::ColorEdit3("Colour##atm", &atm.colour.x);
                    changed |= ImGui::ColorEdit3("Sky light##atm", &atm.ambient.x);
                    changed |= ImGui::SliderFloat("Sunlight##atm", &atm.sun_scatter, 0.0f, 3.0f);
                    changed |= ImGui::SliderFloat("Glow toward sun##atm", &atm.anisotropy, 0.0f, 0.9f);
                    changed |= ImGui::SliderFloat("Back scatter##atm", &atm.back_scatter, 0.0f, 1.0f);
                    changed |= ImGui::SliderFloat("Lamps##atm", &atm.local_lights, 0.0f, 4.0f);
                    changed |= ImGui::SliderFloat("Wisps##atm", &atm.wisps, 0.0f, 1.0f);
                    if (atm.wisps > 0.0f) {
                        changed |= ImGui::SliderFloat("Wisp size##atm", &atm.wisp_size, 1.0f, 40.0f, "%.1f m");
                        changed |= ImGui::DragFloat3("Wind##atm", &atm.wind.x, 0.05f, -20.0f, 20.0f, "%.2f");
                    }
                }
                // Wind for foliage (0.9.13): grass, bushes and trees bend the way it blows.
                ImGui::SeparatorText("Wind");
                {
                    float wd[2] = {atm.wind.x, atm.wind.z};
                    if (ImGui::DragFloat2("Direction##wind", wd, 0.05f, -20.0f, 20.0f, "%.2f")) {
                        atm.wind.x = wd[0]; atm.wind.z = wd[1]; changed = true;
                    }
                    changed |= ImGui::SliderFloat("Foliage sway##wind", &atm.foliage_wind, 0.0f, 3.0f, "%.2f");
                    changed |= ImGui::SliderFloat("Gusts##wind", &atm.gusts, 0.0f, 2.0f, "%.2f");
                    changed |= ImGui::SliderFloat("Tree stiffness##wind", &atm.tree_stiffness, 0.5f, 2.0f, "%.2f");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("How stiffly trees bend in the wind and when pushed (GPU foliage path)");
                }
                if (changed) { scene->SetAtmosphere(atm); editor_state.editor_scene->MarkModified(); }
                if (!editor_state.froxel_fog_allowed)
                    ImGui::TextDisabled("(volumetric fog is off in this quality -- Post-Processing)");
            }
            ImGui::End();
            return;
        }

        // Get selected entity by ID (the prefab root when editing a prefab)
        auto selected_entity = scene->GetEntityById(inspect_id);
        if (!selected_entity) {
            ImGui::Text("Entity not found");
            ImGui::End();
            return;
        }

        ImGui::Text("Entity: %s (ID: %u)", selected_entity->GetName().c_str(), selected_entity->GetId());
        ImGui::Separator();

        // Display current mesh model
        auto mesh_comp = selected_entity->GetMeshComponent();
        if (mesh_comp && !mesh_comp->mesh_path.empty()) {
            ImGui::Text("Model: %s", mesh_comp->mesh_path.c_str());
        } else {
            ImGui::TextDisabled("Model: [default cube]");
        }
        // Particle emitter (3.9) and NPC agent (3.5). Neither had ANY inspector
        // UI: both components existed, both were read every frame by their
        // runtime systems, and neither could be configured from the editor at
        // all -- only from a script. Drawn from reflection, so a field added to
        // either shows up here AND in the save file with no edit in either
        // place. A component you can configure but not save is worse than one
        // you cannot configure, and keeping both off one source is what stops
        // them drifting apart.
        //
        // Unlike the skinned-mesh section these are shown whether or not they
        // are enabled, because the enable toggle IS the first field -- hiding
        // the section until enabled would leave no way to enable it.
        if (auto* pec = selected_entity->GetParticleEmitterComponent()) {
            if (ImGui::CollapsingHeader("Particle Emitter")) {
                // The colour ramp (4.5), the first consumer of the gradient
                // widget. The component still stores a start and an end colour,
                // which is exactly the limitation the item describes -- but
                // showing them as two disconnected swatches hid what the effect
                // actually does. Over a checkerboard, a fade to transparent is
                // finally distinguishable from a fade to black, which the raw
                // DragFloat4s below cannot show at all.
                ImGui::TextDisabled("Colour over life");
                gws::anim::Gradient ramp =
                    gws::anim::Gradient::two_stop(pec->color_start, pec->color_end);
                static int emitter_stop = 0;
                if (schizo::editor::draw_gradient_editor("##emitramp", ramp, 22.0f,
                                                         &emitter_stop)) {
                    // Only the ends are storable today; a stop dragged into the
                    // middle is shown but cannot be saved, so it is not silently
                    // written back as if it were.
                    pec->color_start = ramp.stops().front().color;
                    pec->color_end   = ramp.stops().back().color;
                    editor_state.editor_scene->MarkModified();
                }
                if (ramp.size() > 2)
                    ImGui::TextDisabled("(middle stops are preview only — the "
                                        "component stores two colours)");
                ImGui::Separator();

                if (schizo::editor::draw_reflected_fields(
                        pec, *gws::reflect::reflect<schizo::scene::ParticleEmitterComponent>()))
                    editor_state.editor_scene->MarkModified();
                if (ImGui::SmallButton("Reset##emitter")) {
                    *pec = schizo::scene::ParticleEmitterComponent{};
                    editor_state.editor_scene->MarkModified();
                }
            }
            ImGui::Separator();
        }
        if (auto* nac = selected_entity->GetNpcAgentComponent()) {
            if (ImGui::CollapsingHeader("NPC Agent")) {
                // target_name is a std::string, which offset reflection cannot
                // carry, so it needs its own widget -- and it is the field that
                // decides who the agent hunts, so leaving it out would make the
                // rest of the section useless.
                char buf[64];
                std::snprintf(buf, sizeof buf, "%s", nac->target_name.c_str());
                if (ImGui::InputText("target_name", buf, sizeof buf)) {
                    nac->target_name = buf;
                    editor_state.editor_scene->MarkModified();
                }
                char abuf[64];
                std::snprintf(abuf, sizeof abuf, "%s", nac->ability.c_str());
                if (ImGui::InputText("ability", abuf, sizeof abuf)) {
                    nac->ability = abuf;
                    editor_state.editor_scene->MarkModified();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("The ability it attacks with: an ability block's id in the project's .items\n"
                                      "(damage, reach, cast time as its wind-up, speed for something it throws).");
                if (schizo::editor::draw_reflected_fields(
                        nac, *gws::reflect::reflect<schizo::scene::NpcAgentComponent>()))
                    editor_state.editor_scene->MarkModified();
                if (ImGui::SmallButton("Reset##npcagent")) {
                    *nac = schizo::scene::NpcAgentComponent{};
                    editor_state.editor_scene->MarkModified();
                }
            }
            ImGui::Separator();
        }

        // Rigged character (SkinnedMeshComponent, 3.8). Shown only when the
        // entity is one — an empty section on every rock and crate is noise.
        if (auto* smc = selected_entity->GetSkinnedMeshComponent(); smc && smc->active()) {
            if (ImGui::CollapsingHeader("Skinned Character", ImGuiTreeNodeFlags_DefaultOpen)) {
                ImGui::TextDisabled("%s", smc->gltf_path.c_str());
                if (ImGui::Checkbox("Playing##skinned", &smc->playing))
                    editor_state.editor_scene->MarkModified();
                if (ImGui::DragFloat("Speed##skinned", &smc->speed, 0.05f, -4.0f, 4.0f))
                    editor_state.editor_scene->MarkModified();
                if (ImGui::DragInt("Clip##skinned", &smc->clip_index, 0.2f, 0, 64))
                    editor_state.editor_scene->MarkModified();
                // Driven by gameplay: the clip follows what the character does in Play.
                if (ImGui::Checkbox("Driven by gameplay##skinned", &smc->drive_from_gameplay))
                    editor_state.editor_scene->MarkModified();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("In Play the clip follows what the character does: idle, walk, run, crouch,\n"
                                      "aim, fire, reload, hit, death -- each a clip named in Clips.");
                auto edit_text = [&](const char* label, std::string& s, const char* tip) {
                    char buf[512];
                    std::snprintf(buf, sizeof buf, "%s", s.c_str());
                    if (ImGui::InputText(label, buf, sizeof buf)) { s = buf; editor_state.editor_scene->MarkModified(); }
                    if (tip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
                };
                if (smc->drive_from_gameplay) {
                    edit_text("Clips##skinned", smc->clips, "state=clip, comma separated: idle, walk, run, crouch, crouch_walk,\n"
                                                             "aim, fire, reload, hit, death, draw (a clip name or part of one)");
                    if (ImGui::DragFloat("Run above (m/s)##skinned", &smc->run_speed, 0.05f, 0.5f, 12.0f))
                        editor_state.editor_scene->MarkModified();
                    edit_text("Upper body bone##skinned", smc->upper_body, "aim, fire and reload play on this bone and under it while the legs move");
                    edit_text("Graph##skinned", smc->graph, "an .animgraph it runs (states, blend spaces, layers, slots);\n"
                                                            "empty: the built-in humanoid graph made from its Clips");
                    if (ImGui::SmallButton("Save the graph it runs##skinned")) {
                        editor_state.save_graph_of = static_cast<int64_t>(selected_entity->GetId());
                        editor_state.set_status(editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying()
                                                    ? "Saving its graph..." : "Its graph is saved in Play (press Play)");
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Writes the graph this character runs to assets/animgraphs/<model>.animgraph\n"
                                          "(in Play): a starting point to edit in the Animation State Machine panel.");
                }
                edit_text("Held at parent bone##skinned", smc->attach_bone, "a bone of the parent's character (a gun in a hand); empty: not held");
                if (!smc->attach_bone.empty()) {
                    if (ImGui::DragFloat3("Hold offset##skinned", &smc->attach_pos.x, 0.005f)) editor_state.editor_scene->MarkModified();
                    if (ImGui::DragFloat3("Hold turn (deg)##skinned", &smc->attach_rot.x, 1.0f)) editor_state.editor_scene->MarkModified();
                }
                if (ImGui::SmallButton("Clear rig")) {
                    *smc = schizo::scene::SkinnedMeshComponent{};
                    editor_state.editor_scene->MarkModified();
                }
                ImGui::SameLine();
                ImGui::TextDisabled("(drop a rigged .gltf/.glb on the viewport to assign)");
            }
            ImGui::Separator();
        }

        ImGui::Separator();

        // Entity name editing. The field belongs to this object: typing that goes on
        // while another one gets selected must not reach that one.
        char name[256];
        std::snprintf(name, sizeof name, "%s", selected_entity->GetName().c_str());
        ImGui::PushID(static_cast<int>(selected_entity->GetId()));
        if (ImGui::InputText("Name", name, sizeof name)) {
            selected_entity->SetName(name);
            editor_state.editor_scene->MarkModified();
        }
        ImGui::PopID();

        // Active toggle
        bool is_active = selected_entity->IsActive();
        if (ImGui::Checkbox("Active", &is_active)) {
            selected_entity->SetActive(is_active);
            editor_state.editor_scene->MarkModified();
        }
        if (is_active && !selected_entity->IsActiveInHierarchy()) {
            const schizo::scene::Entity* up = selected_entity.get();
            while (up->IsActive() && up->GetParent()) up = up->GetParent().get();
            ImGui::SameLine();
            if (up->IsActive()) ImGui::TextDisabled("(but World Streaming has put it away: the camera is far from it)");
            else                ImGui::TextDisabled("(but \"%s\" above it is off)", up->GetName().c_str());
        }

        ImGui::Separator();

        // Model and Texture Preview Section
        if (ImGui::TreeNode("Model Preview")) {
            ImGui::Columns(2, "model_preview_cols", true);

            // Left column: preview area
            ImVec2 preview_size(150, 150);
            ImGui::BeginChild("ModelPreview", preview_size, true, ImGuiWindowFlags_NoScrollbar);

            // Display a simple representation of the model
            if (mesh_comp && !mesh_comp->mesh_path.empty()) {
                ImGui::Text("Model: %s", mesh_comp->mesh_path.c_str());
            } else {
                ImGui::TextDisabled("[Default Cube]");
            }

            ImGui::EndChild();
            ImGui::NextColumn();

            // Right column: controls
            ImGui::Text("Model Scale");
            static float mesh_scale = 1.0f;
            if (ImGui::SliderFloat("Mesh Scale##separate", &mesh_scale, 0.1f, 5.0f)) {
                // This scale affects only the mesh rendering, not the entity transform
                // Store in mesh component or as a separate property
                editor_state.editor_scene->MarkModified();
            }
            ImGui::TextWrapped("Adjusts model size without affecting entity transform or colliders.");

            ImGui::Columns(1);
            ImGui::TreePop();
        }

        ImGui::Separator();
        ImGui::Text("Transform");

        auto transform = selected_entity->GetTransform();
        glm::vec3 pos = transform->GetLocalPosition();
        glm::vec3 rot = glm::degrees(glm::eulerAngles(transform->GetLocalRotation()));
        glm::vec3 scale = transform->GetLocalScale();

        if (ImGui::DragFloat3("Position##local", &pos[0], 0.1f)) {
            transform->SetLocalPosition(pos);
            editor_state.editor_scene->MarkModified();
        }

        if (ImGui::DragFloat3("Rotation##local", &rot[0], 0.5f)) {
            // Convert Euler angles back to quaternion
            glm::quat new_rot = glm::quat(glm::radians(rot));
            transform->SetLocalRotation(new_rot);
            editor_state.editor_scene->MarkModified();
        }

        if (ImGui::DragFloat3("Scale##local", &scale[0], 0.1f, 0.1f)) {
            transform->SetLocalScale(scale);
            editor_state.editor_scene->MarkModified();
        }

        // World space transform (read-only)
        if (ImGui::TreeNode("World Transform")) {
            ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * 0.5f);

            glm::vec3 world_pos = transform->GetWorldPosition();
            glm::vec3 world_rot = glm::degrees(glm::eulerAngles(transform->GetWorldRotation()));
            glm::vec3 world_scale = transform->GetWorldScale();

            ImGui::DragFloat3("Position##world", &world_pos[0], 0.1f);
            ImGui::DragFloat3("Rotation##world", &world_rot[0], 0.5f);
            ImGui::DragFloat3("Scale##world", &world_scale[0], 0.1f);

            ImGui::PopStyleVar();
            ImGui::PopItemFlag();
            ImGui::TreePop();
        }

        // Hierarchy
        if (ImGui::TreeNode("Hierarchy")) {
            auto parent = selected_entity->GetParent();
            if (parent) {
                ImGui::Text("Parent: %s (ID: %u)", parent->GetName().c_str(), parent->GetId());
            } else {
                ImGui::Text("Parent: [none]");
            }

            const auto& children = selected_entity->GetChildren();
            ImGui::Text("Children: %zu", children.size());
            // BeginChild() must always be paired with EndChild() since ImGui
            // 1.89.5 — even when BeginChild returns false. Don't gate EndChild
            // on the BeginChild return value.
            if (!children.empty()) {
                ImGui::BeginChild("ChildrenList", ImVec2(0, 100), true);
                for (const auto& child : children) {
                    ImGui::Text("- %s (ID: %u)", child->GetName().c_str(), child->GetId());
                }
                ImGui::EndChild();
            }
            ImGui::TreePop();
        }

        // Components section
        ImGui::Separator();
        if (ImGui::TreeNode("Components")) {
            const auto& components = selected_entity->GetComponents();
            ImGui::Text("Total components: %zu", components.size());

            if (!components.empty()) {
                ImGui::Separator();
                ImGui::Text("Attached Components:");
                for (size_t i = 0; i < components.size(); ++i) {
                    ImGui::Text("  [%zu] %s", i, typeid(*components[i]).name());
                }
            }

            // Add component button
            ImGui::Separator();
            if (ImGui::Button("+ Add Component", ImVec2(-1, 0))) {
                ImGui::OpenPopup("AddComponentMenu");
            }

            // Add component popup menu
            if (ImGui::BeginPopupContextItem("AddComponentMenu", ImGuiPopupFlags_NoOpenOverExistingPopup)) {
                if (ImGui::MenuItem("Transform Component")) {
                    selected_entity->AddComponent<schizo::scene::TransformComponent>();
                    editor_state.editor_scene->MarkModified();
                    spdlog::info("Added TransformComponent to entity: {}", selected_entity->GetName());
                    ImGui::CloseCurrentPopup();
                }

                if (ImGui::BeginMenu("Light##add_light")) {
                    if (ImGui::MenuItem("Directional Light")) {
                        selected_entity->AddComponent<schizo::scene::LightComponent>(
                            schizo::scene::LightType::Directional,
                            "Directional Light"
                        );
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added Directional LightComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    if (ImGui::MenuItem("Point Light")) {
                        selected_entity->AddComponent<schizo::scene::LightComponent>(
                            schizo::scene::LightType::Point,
                            "Point Light"
                        );
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added Point LightComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    if (ImGui::MenuItem("Spot Light")) {
                        selected_entity->AddComponent<schizo::scene::LightComponent>(
                            schizo::scene::LightType::Spot,
                            "Spot Light"
                        );
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added Spot LightComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    if (ImGui::MenuItem("Area Light")) {
                        selected_entity->AddComponent<schizo::scene::LightComponent>(
                            schizo::scene::LightType::Area,
                            "Area Light"
                        );
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added Area LightComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndMenu();
                }

                if (ImGui::BeginMenu("Collider##add_collider")) {
                    // One collider per entity — adding a second would just sit
                    // there unused by the (single-collider) Phase 2 lookup.
                    const bool has_collider =
                        selected_entity->GetComponent<schizo::scene::ColliderComponent>() != nullptr;
                    ImGui::BeginDisabled(has_collider);
                    auto add_collider = [&](schizo::scene::ColliderShape s, const char* label) {
                        if (ImGui::MenuItem(label)) {
                            selected_entity->AddComponent<schizo::scene::ColliderComponent>(s);
                            editor_state.editor_scene->MarkModified();
                            spdlog::info("Added {} collider to entity: {}",
                                         label, selected_entity->GetName());
                            ImGui::CloseCurrentPopup();
                        }
                    };
                    add_collider(schizo::scene::ColliderShape::Box,      "Box Collider");
                    add_collider(schizo::scene::ColliderShape::Sphere,   "Sphere Collider");
                    add_collider(schizo::scene::ColliderShape::Capsule,  "Capsule Collider");
                    add_collider(schizo::scene::ColliderShape::Cylinder, "Cylinder Collider");
                    add_collider(schizo::scene::ColliderShape::Plane,    "Plane Collider");
                    add_collider(schizo::scene::ColliderShape::Mesh,     "Mesh Collider (uses MeshComponent)");
                    ImGui::EndDisabled();
                    if (has_collider) {
                        ImGui::Separator();
                        ImGui::TextDisabled("(already has a Collider)");
                    }
                    ImGui::EndMenu();
                }

                // One camera per entity — pick the active one in the
                // viewport/runtime by entity selection, not by stacking.
                {
                    const bool has_camera =
                        selected_entity->GetComponent<schizo::scene::CameraComponent>() != nullptr;
                    ImGui::BeginDisabled(has_camera);
                    if (ImGui::MenuItem("Camera")) {
                        selected_entity->AddComponent<schizo::scene::CameraComponent>();
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added CameraComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    if (has_camera) {
                        ImGui::Separator();
                        ImGui::TextDisabled("(already has a Camera)");
                    }
                }

                // Audio — one source / one listener per entity (the mixer keys
                // voices by entity; the bridge uses the first active listener).
                {
                    const bool has_src =
                        selected_entity->GetComponent<schizo::scene::AudioSourceComponent>() != nullptr;
                    ImGui::BeginDisabled(has_src);
                    if (ImGui::MenuItem("Audio Source")) {
                        selected_entity->AddComponent<schizo::scene::AudioSourceComponent>();
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added AudioSourceComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();

                    const bool has_listener =
                        selected_entity->GetComponent<schizo::scene::AudioListenerComponent>() != nullptr;
                    ImGui::BeginDisabled(has_listener);
                    if (ImGui::MenuItem("Audio Listener")) {
                        selected_entity->AddComponent<schizo::scene::AudioListenerComponent>();
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added AudioListenerComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                }

                // Terrain — one heightmap landscape per entity.
                {
                    const bool has_terrain =
                        selected_entity->GetComponent<schizo::scene::TerrainComponent>() != nullptr;
                    ImGui::BeginDisabled(has_terrain);
                    if (ImGui::MenuItem("Terrain")) {
                        selected_entity->AddComponent<schizo::scene::TerrainComponent>();
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added TerrainComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    if (has_terrain) {
                        ImGui::Separator();
                        ImGui::TextDisabled("(already has Terrain)");
                    }
                }

                // Script — a custom Python/C++/C# behavior (Stage 12).
                {
                    const bool has_script =
                        selected_entity->GetComponent<schizo::scene::ScriptComponent>() != nullptr;
                    ImGui::BeginDisabled(has_script);
                    if (ImGui::MenuItem("Script")) {
                        selected_entity->AddComponent<schizo::scene::ScriptComponent>();
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added ScriptComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                }

                // Water — an animated water surface (entity Y = water level).
                {
                    const bool has_water =
                        selected_entity->GetComponent<schizo::scene::WaterComponent>() != nullptr;
                    ImGui::BeginDisabled(has_water);
                    if (ImGui::MenuItem("Water")) {
                        selected_entity->AddComponent<schizo::scene::WaterComponent>();
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added WaterComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                }

                // Fog Volume (0.9.3) -- a box or sphere of fog of its own.
                {
                    const bool has_fog =
                        selected_entity->GetComponent<schizo::scene::FogVolumeComponent>() != nullptr;
                    ImGui::BeginDisabled(has_fog);
                    if (ImGui::MenuItem("Fog Volume")) {
                        selected_entity->AddComponent<schizo::scene::FogVolumeComponent>();
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Added FogVolumeComponent to entity: {}", selected_entity->GetName());
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                }

                // Dry Volume (W6.2) -- water stays out of it (a boat's hull, a cave).
                {
                    const bool has_dry =
                        selected_entity->GetComponent<schizo::scene::DryVolumeComponent>() != nullptr;
                    ImGui::BeginDisabled(has_dry);
                    if (ImGui::MenuItem("Dry Volume")) {
                        selected_entity->AddComponent<schizo::scene::DryVolumeComponent>();
                        editor_state.editor_scene->MarkModified();
                        ImGui::CloseCurrentPopup();
                    }
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("A box or ellipsoid the water stays out of: a boat's hull, a cave.");
                    ImGui::EndDisabled();
                }

                // Biomes -- regions of this entity's terrain.
                {
                    const bool has_terrain = selected_entity->GetComponent<schizo::scene::TerrainComponent>() != nullptr;
                    const bool has_biomes = selected_entity->GetComponent<schizo::scene::BiomeComponent>() != nullptr;
                    ImGui::BeginDisabled(!has_terrain || has_biomes);
                    if (ImGui::MenuItem("Biomes")) {
                        auto bc = selected_entity->AddComponent<schizo::scene::BiomeComponent>();
                        if (bc) {
                            // A starting set that already reads as a landscape.
                            namespace sc = schizo::scene;
                            sc::Biome low;   low.name = "Lowland";  low.max_height = 15.0f;  low.color = glm::vec3(0.55f, 0.80f, 0.35f);
                            sc::Biome wet;   wet.name = "Wetland";  wet.max_height = 15.0f;  wet.min_moisture = 0.6f; wet.weight = 2.0f;
                            wet.color = glm::vec3(0.25f, 0.55f, 0.55f);
                            sc::Biome forest; forest.name = "Forest"; forest.min_height = 10.0f; forest.max_height = 45.0f;
                            forest.color = glm::vec3(0.15f, 0.45f, 0.15f);
                            sc::Biome high;  high.name = "Highland"; high.min_height = 40.0f; high.color = glm::vec3(0.75f, 0.75f, 0.80f);
                            bc->MutableBiomes() = {low, wet, forest, high};
                        }
                        editor_state.editor_scene->MarkModified();
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    if (!has_terrain && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("Biomes divide a terrain: add them to an object that has one.");
                }

                // Foliage -- trees, grass, rocks over this entity's terrain.
                {
                    const bool has_terrain = selected_entity->GetComponent<schizo::scene::TerrainComponent>() != nullptr;
                    const bool has_foliage = selected_entity->GetComponent<schizo::scene::FoliageComponent>() != nullptr;
                    ImGui::BeginDisabled(!has_terrain || has_foliage);
                    if (ImGui::MenuItem("Foliage")) {
                        auto fc = selected_entity->AddComponent<schizo::scene::FoliageComponent>();
                        if (fc) fc->MutableLayers().push_back(schizo::scene::FoliageLayer{});
                        editor_state.editor_scene->MarkModified();
                        ImGui::CloseCurrentPopup();
                    }
                    ImGui::EndDisabled();
                    if (!has_terrain && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("Foliage grows on a terrain: add it to an object that has one.");
                }

                ImGui::EndPopup();
            }

            ImGui::TreePop();
        }

        // ── Audio Source Component ──────────────────────────────────────
        ImGui::Separator();
        auto audio_src = selected_entity->GetComponent<schizo::scene::AudioSourceComponent>();
        if (audio_src) {
            if (ImGui::TreeNode("Audio Source")) {
                // Clip: shows the path; "..." opens a file picker; the field also
                // accepts an AUDIO_ASSET drag-drop from the Asset Browser.
                char clip_buf[512];
                std::snprintf(clip_buf, sizeof(clip_buf), "%s", audio_src->GetClipPath().c_str());
                ImGui::SetNextItemWidth(-70.0f);
                if (ImGui::InputText("Clip##audiosrc", clip_buf, sizeof(clip_buf))) {
                    audio_src->SetClipPath(clip_buf);
                    audio_src->SetClipGuid(clip_buf[0] ? AudioGuidFromPath(clip_buf) : 0);
                    editor_state.editor_scene->MarkModified();
                }
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("AUDIO_ASSET")) {
                        const char* apath = static_cast<const char*>(pl->Data);
                        if (apath && apath[0]) {
                            audio_src->SetClipPath(apath);
                            audio_src->SetClipGuid(AudioGuidFromPath(apath));
                            std::snprintf(clip_buf, sizeof(clip_buf), "%s", apath);
                            editor_state.editor_scene->MarkModified();
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                ImGui::SameLine();
                if (ImGui::Button("...##audiosrc")) {
                    std::string p = OpenAudioDialogNative();
                    if (!p.empty()) {
                        audio_src->SetClipPath(p);
                        audio_src->SetClipGuid(AudioGuidFromPath(p));
                        editor_state.editor_scene->MarkModified();
                    }
                }

                float vol = audio_src->GetVolume();
                if (ImGui::SliderFloat("Volume##audiosrc", &vol, 0.0f, 2.0f)) {
                    audio_src->SetVolume(vol); editor_state.editor_scene->MarkModified();
                }
                float pitch = audio_src->GetPitch();
                if (ImGui::SliderFloat("Pitch##audiosrc", &pitch, 0.1f, 4.0f)) {
                    audio_src->SetPitch(pitch); editor_state.editor_scene->MarkModified();
                }
                float radius = audio_src->GetRadius();
                if (ImGui::SliderFloat("Radius##audiosrc", &radius, 1.0f, 100.0f)) {
                    audio_src->SetRadius(radius); editor_state.editor_scene->MarkModified();
                }
                bool loop = audio_src->IsLooping();
                if (ImGui::Checkbox("Loop##audiosrc", &loop)) {
                    audio_src->SetLooping(loop); editor_state.editor_scene->MarkModified();
                }
                ImGui::SameLine();
                bool spatial = audio_src->IsSpatial();
                if (ImGui::Checkbox("Spatial##audiosrc", &spatial)) {
                    audio_src->SetSpatial(spatial); editor_state.editor_scene->MarkModified();
                }
                ImGui::SameLine();
                bool play_start = audio_src->PlayOnStart();
                if (ImGui::Checkbox("Play on Start##audiosrc", &play_start)) {
                    audio_src->SetPlayOnStart(play_start); editor_state.editor_scene->MarkModified();
                }

                // Bus routing (4.9). Without this the mixer's faders control
                // nothing a person can assign, which is the v0.7.15 failure --
                // every control present, no route to it.
                if (editor_state.audio) {
                    const gws::audio::BusGraph& bg = editor_state.audio->mixer().buses();
                    const std::string cur = audio_src->GetBus();
                    if (ImGui::BeginCombo("Bus##audiosrc", cur.c_str())) {
                        for (size_t i = 0; i < bg.count(); ++i) {
                            const gws::audio::Bus* b = bg.bus(static_cast<gws::audio::BusId>(i));
                            if (!b) continue;
                            const bool sel = (b->name == cur);
                            if (ImGui::Selectable(b->name.c_str(), sel)) {
                                audio_src->SetBus(b->name);
                                editor_state.editor_scene->MarkModified();
                            }
                            if (sel) ImGui::SetItemDefaultFocus();
                        }
                        ImGui::EndCombo();
                    }
                    // A scene authored against a bus this project no longer has
                    // still plays -- on Master -- and says so, rather than the
                    // sound quietly moving faders nobody expects.
                    if (bg.find(cur) == gws::audio::kInvalidBus)
                        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                                           "Bus \"%s\" not in this project - playing on Master",
                                           cur.c_str());
                }

                ImGui::Separator();
                const bool playing = audio_src->IsPlaying();
                if (ImGui::Button(playing ? "Stop Preview##audiosrc"
                                          : "Preview##audiosrc", ImVec2(130, 0)))
                    audio_src->SetPlaying(!playing);   // edit-mode audition
                if (audio_src->GetClipPath().empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("(no clip assigned)");
                } else if (!audio_src->PlayOnStart() && !playing) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.3f, 1.0f),
                                       "silent in Play: 'Play on Start' is off");
                }
                ImGui::TreePop();
            }
        }

        // ── Audio Listener Component ────────────────────────────────────
        ImGui::Separator();
        auto audio_listener = selected_entity->GetComponent<schizo::scene::AudioListenerComponent>();
        if (audio_listener) {
            if (ImGui::TreeNode("Audio Listener")) {
                bool active = audio_listener->IsActive();
                if (ImGui::Checkbox("Active##audiolisten", &active)) {
                    audio_listener->SetActive(active); editor_state.editor_scene->MarkModified();
                }
                float gain = audio_listener->GetMasterGain();
                if (ImGui::SliderFloat("Master Volume##audiolisten", &gain, 0.0f, 1.0f)) {
                    audio_listener->SetMasterGain(gain); editor_state.editor_scene->MarkModified();
                }
                ImGui::TextDisabled("The active listener (usually the camera or\n"
                                    "player) sets global pan & attenuation.");
                ImGui::TreePop();
            }
        }

        // ── Terrain Component ───────────────────────────────────────────
        ImGui::Separator();
        auto terrain_comp = selected_entity->GetComponent<schizo::scene::TerrainComponent>();
        auto foliage_comp = selected_entity->GetComponent<schizo::scene::FoliageComponent>();
        auto biome_comp = selected_entity->GetComponent<schizo::scene::BiomeComponent>();
        if (terrain_comp && biome_comp && ImGui::TreeNodeEx("Biomes", ImGuiTreeNodeFlags_DefaultOpen)) {
            namespace sc = schizo::scene;
            uint64_t wkey = 0;
            const auto water = schizo::editor::biome_water_for(*editor_state.editor_scene->GetScene(), *selected_entity, wkey);
            const std::vector<float>& map = biome_comp->Map(*terrain_comp, water, wkey);
            std::vector<sc::Biome> biomes = biome_comp->Biomes();
            const int nb = static_cast<int>(biomes.size());

            // The map: each spot coloured by its biomes, blended. North is up.
            {
                const float side = std::min(ImGui::GetContentRegionAvail().x, 256.0f);
                const ImVec2 o = ImGui::GetCursorScreenPos();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                const int cells = 64, step = sc::kBiomeRes / cells;
                const float px = side / cells;
                for (int z = 0; z < cells && nb > 0 && map.size() >= static_cast<size_t>(sc::kBiomeRes) * sc::kBiomeRes * nb; ++z)
                    for (int x = 0; x < cells; ++x) {
                        const size_t tix = static_cast<size_t>(z * step) * sc::kBiomeRes + static_cast<size_t>(x * step);
                        glm::vec3 c(0.15f);
                        float sum = 0.0f;
                        glm::vec3 acc(0.0f);
                        for (int b = 0; b < nb; ++b) { const float w = map[tix * nb + b]; acc += biomes[static_cast<size_t>(b)].color * w; sum += w; }
                        if (sum > 0.0f) c = acc;
                        dl->AddRectFilled(ImVec2(o.x + x * px, o.y + z * px), ImVec2(o.x + (x + 1) * px, o.y + (z + 1) * px),
                                          ImGui::ColorConvertFloat4ToU32(ImVec4(c.r, c.g, c.b, 1.0f)));
                    }
                ImGui::Dummy(ImVec2(side, side));
                if (ImGui::IsItemHovered() && nb > 0) {
                    const ImVec2 mp = ImGui::GetIO().MousePos;
                    const float u = (mp.x - o.x) / side, v = (mp.y - o.y) / side;
                    const float half = terrain_comp->GetSize() * 0.5f;
                    float w = 0.0f;
                    const int b = biome_comp->DominantAt(*terrain_comp, -half + u * terrain_comp->GetSize(), -half + v * terrain_comp->GetSize(), &w);
                    const auto& mo = biome_comp->MoistureMap();
                    const int mx = std::clamp(static_cast<int>(u * sc::kBiomeRes), 0, sc::kBiomeRes - 1);
                    const int mz = std::clamp(static_cast<int>(v * sc::kBiomeRes), 0, sc::kBiomeRes - 1);
                    ImGui::SetTooltip("%s (%.0f%%)\nmoisture %.2f", b >= 0 ? biomes[static_cast<size_t>(b)].name.c_str() : "no biome",
                                      w * 100.0f, mo.empty() ? 0.0f : mo[static_cast<size_t>(mz) * sc::kBiomeRes + mx]);
                }
            }

            bool changed = false, committed = false;
            int remove = -1;
            for (int b = 0; b < nb; ++b) {
                sc::Biome& bi = biomes[static_cast<size_t>(b)];
                ImGui::PushID(9500 + b);
                ImGui::ColorEdit3("##bcol", &bi.color.x, ImGuiColorEditFlags_NoInputs);
                changed |= ImGui::IsItemEdited();
                ImGui::SameLine();
                if (ImGui::TreeNode((bi.name + "###biome").c_str())) {
                    char nbuf[64];
                    std::snprintf(nbuf, sizeof nbuf, "%s", bi.name.c_str());
                    if (ImGui::InputText("Name", nbuf, sizeof nbuf)) { bi.name = nbuf; changed = true; }
                    changed |= ImGui::DragFloatRange2("Height", &bi.min_height, &bi.max_height, 0.5f, -1000.0f, 1000.0f, "from %.1f", "to %.1f");
                    changed |= ImGui::SliderFloat("Height fade", &bi.height_blend, 0.0f, 50.0f);
                    changed |= ImGui::DragFloatRange2("Moisture", &bi.min_moisture, &bi.max_moisture, 0.01f, 0.0f, 1.0f, "from %.2f", "to %.2f");
                    changed |= ImGui::SliderFloat("Moisture fade", &bi.moisture_blend, 0.0f, 0.5f);
                    changed |= ImGui::SliderFloat("Weight", &bi.weight, 0.0f, 4.0f);
                    const char* gl[] = {"(leave as it is)", "texture layer 0", "texture layer 1", "texture layer 2", "texture layer 3"};
                    int g = bi.ground_layer + 1;
                    if (ImGui::Combo("Ground", &g, gl, 5)) { bi.ground_layer = g - 1; changed = true; }
                    if (foliage_comp && !foliage_comp->Layers().empty() && ImGui::TreeNode("Foliage here")) {
                        for (size_t fl = 0; fl < foliage_comp->Layers().size(); ++fl) {
                            if (bi.foliage.size() <= fl) bi.foliage.resize(fl + 1, 1.0f);
                            ImGui::PushID(static_cast<int>(fl));
                            changed |= ImGui::SliderFloat(foliage_comp->Layers()[fl].name.c_str(), &bi.foliage[fl], 0.0f, 1.0f);
                            ImGui::PopID();
                        }
                        ImGui::TreePop();
                    }
                    changed |= ImGui::Checkbox("Own atmosphere", &bi.atmosphere);
                    if (bi.atmosphere) {
                        changed |= ImGui::SliderFloat("Ambient light", &bi.ambient_scale, 0.0f, 3.0f, "x %.2f");
                        changed |= ImGui::SliderFloat("Fog", &bi.fog_scale, 0.0f, 10.0f, "x %.2f");
                        changed |= ImGui::ColorEdit3("Fog colour", &bi.fog_color.x, ImGuiColorEditFlags_NoInputs);
                        ImGui::TextDisabled("Fog shows when Volumetric Fog is on (Post-Processing).");
                    }
                    if (!bi.paint.empty() && ImGui::SmallButton("Forget painted area")) { bi.paint.clear(); committed = true; }
                    if (ImGui::SmallButton("Remove biome")) remove = b;
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (remove >= 0) { biomes.erase(biomes.begin() + remove); committed = true; }
            if (static_cast<int>(biomes.size()) < sc::kMaxBiomes && ImGui::Button("+ Biome")) {
                sc::Biome nbm;
                nbm.name = "Biome " + std::to_string(biomes.size() + 1);
                nbm.color = glm::vec3(0.6f, 0.4f, 0.7f);
                biomes.push_back(nbm);
                committed = true;
            }
            {
                sc::MoistureSettings ms = biome_comp->Moisture();
                if (ImGui::TreeNode("Moisture")) {
                    bool mc = false;
                    mc |= ImGui::SliderFloat("Reach of water", &ms.reach, 2.0f, 300.0f, "%.0f");
                    mc |= ImGui::SliderFloat("Patchiness", &ms.noise, 0.0f, 1.0f);
                    mc |= ImGui::SliderFloat("Patch size", &ms.noise_scale, 5.0f, 300.0f, "%.0f");
                    ImGui::TextDisabled("Wet near the terrain's water and any water surface over it.");
                    if (mc) { biome_comp->SetMoisture(ms); editor_state.editor_scene->MarkModified(); }
                    ImGui::TreePop();
                }
            }

            ImGui::Separator();
            if (ImGui::Button("Apply biomes##biome")) {
                // Ground textures and foliage density, as one undo step.
                const uint32_t eid = selected_entity->GetId();
                const std::vector<uint8_t> splat_before = terrain_comp->Splat();
                std::vector<sc::FoliageLayer> fol_before;
                if (foliage_comp) fol_before = foliage_comp->Layers();
                sc::apply_biomes(*terrain_comp, biome_comp->Biomes(), map, foliage_comp.get());
                const std::vector<uint8_t> splat_after = terrain_comp->Splat();
                std::vector<sc::FoliageLayer> fol_after;
                if (foliage_comp) fol_after = foliage_comp->Layers();
                auto set = [&editor_state, eid](const std::vector<uint8_t>& sp, const std::vector<sc::FoliageLayer>& fl) {
                    auto scn = editor_state.editor_scene->GetScene();
                    auto en = scn ? scn->GetEntityById(eid) : nullptr;
                    if (!en) return;
                    if (auto tcx = en->GetComponent<sc::TerrainComponent>(); tcx && tcx->Splat().size() == sp.size()) {
                        tcx->MutableSplat() = sp;
                        tcx->MarkSplatDirty();
                    }
                    if (auto fcx = en->GetComponent<sc::FoliageComponent>(); fcx && fcx->Layers().size() == fl.size()) fcx->MutableLayers() = fl;
                    editor_state.editor_scene->MarkModified();
                };
                editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                    [set, splat_after, fol_after] { set(splat_after, fol_after); },
                    [set, splat_before, fol_before] { set(splat_before, fol_before); }, "Apply biomes"));
                editor_state.editor_scene->MarkModified();
                editor_state.set_status("Biomes applied to the ground textures and the foliage");
            }
            ImGui::SameLine();
            ImGui::TextDisabled("(ground textures + foliage density)");
            if (ImGui::Checkbox("Paint Biome##biome", &editor_state.biome_paint_active) && editor_state.biome_paint_active) {
                editor_state.terrain_sculpt_active = false;
                editor_state.terrain_paint_active = false;
                editor_state.terrain_water_active = false;
                editor_state.foliage_paint_active = false;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("(drag: paint; Shift-drag: unpaint)");
            if (editor_state.biome_paint_active && !biomes.empty()) {
                editor_state.biome_paint_index = std::clamp(editor_state.biome_paint_index, 0, static_cast<int>(biomes.size()) - 1);
                if (ImGui::BeginCombo("Biome##bpaint", biomes[static_cast<size_t>(editor_state.biome_paint_index)].name.c_str())) {
                    for (int b = 0; b < static_cast<int>(biomes.size()); ++b)
                        if (ImGui::Selectable((biomes[static_cast<size_t>(b)].name + "##bp" + std::to_string(b)).c_str(), b == editor_state.biome_paint_index))
                            editor_state.biome_paint_index = b;
                    ImGui::EndCombo();
                }
                ImGui::SliderFloat("Brush radius##bpaint", &editor_state.terrain_brush_radius, 0.5f, 120.0f);
            }

            if (changed || committed) {
                static std::vector<sc::Biome> drag_before;
                static bool dragging = false;
                if (!dragging) { drag_before = biome_comp->Biomes(); dragging = true; }
                biome_comp->MutableBiomes() = biomes;
                editor_state.editor_scene->MarkModified();
                if (committed || !ImGui::IsAnyItemActive()) {
                    const uint32_t eid = selected_entity->GetId();
                    auto set = [&editor_state, eid](const std::vector<sc::Biome>& bs) {
                        auto scn = editor_state.editor_scene->GetScene();
                        auto en = scn ? scn->GetEntityById(eid) : nullptr;
                        if (auto b2 = en ? en->GetComponent<sc::BiomeComponent>() : nullptr) b2->MutableBiomes() = bs;
                        editor_state.editor_scene->MarkModified();
                    };
                    editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                        [set, after = biomes] { set(after); }, [set, before = drag_before] { set(before); }, "Edit biomes"));
                    dragging = false;
                }
            }
            ImGui::TreePop();
        }
        if (terrain_comp && foliage_comp && ImGui::TreeNodeEx("Foliage", ImGuiTreeNodeFlags_DefaultOpen)) {
            namespace sc = schizo::scene;
            // Every widget edits a copy; a change is written back once, so the
            // scatter is rebuilt for an edit and not for looking at the panel.
            std::vector<sc::FoliageLayer> layers = foliage_comp->Layers();
            bool changed = false, committed = false;
            int  remove = -1;
            size_t total = 0;
            for (const auto& s : foliage_comp->Scatter(*terrain_comp)) total += s.count;
            ImGui::TextDisabled("%zu instances over the terrain", total);
            for (int li = 0; li < static_cast<int>(layers.size()); ++li) {
                sc::FoliageLayer& l = layers[static_cast<size_t>(li)];
                ImGui::PushID(9000 + li);
                const std::string head = l.name + "###folayer";
                if (ImGui::TreeNodeEx(head.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
                    char nb[64];
                    std::snprintf(nb, sizeof nb, "%s", l.name.c_str());
                    if (ImGui::InputText("Name", nb, sizeof nb)) { l.name = nb; changed = true; }
                    int kind = static_cast<int>(l.kind);
                    if (ImGui::Combo("Kind", &kind, sc::kFoliageKindNames, sc::kFoliageKindCount)) {
                        l.kind = static_cast<sc::FoliageKind>(kind);
                        // Sensible starting points when the kind changes.
                        switch (l.kind) {
                            case sc::FoliageKind::Grass:
                                l.size = 0.6f; l.density = 120.0f; l.draw_distance = 70.0f; l.align_to_slope = true;
                                l.color_a = glm::vec3(0.25f, 0.45f, 0.15f); break;
                            case sc::FoliageKind::Rock:
                                l.size = 1.0f; l.density = 0.5f; l.align_to_slope = true; l.sink = 0.3f;
                                l.color_a = glm::vec3(0.42f, 0.40f, 0.37f); break;
                            case sc::FoliageKind::Bush:
                                l.size = 1.4f; l.density = 3.0f; l.draw_distance = 150.0f;
                                l.color_a = glm::vec3(0.20f, 0.36f, 0.14f); break;
                            default:
                                l.size = 6.0f; l.density = 2.0f; l.draw_distance = 300.0f; l.align_to_slope = false; break;
                        }
                        changed = true;
                    }
                    if (l.kind == sc::FoliageKind::Model) {
                        char mb[260];
                        std::snprintf(mb, sizeof mb, "%s", l.model_path.c_str());
                        if (ImGui::InputTextWithHint("Model", "a .glb / .gltf / .obj path", mb, sizeof mb)) l.model_path = mb;
                        if (ImGui::IsItemDeactivatedAfterEdit()) committed = true;
                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("MESH_ASSET")) {
                                l.model_path = static_cast<const char*>(pl->Data);
                                committed = true;
                            }
                            ImGui::EndDragDropTarget();
                        }
                        ImGui::TextDisabled("A model 1 unit tall is drawn Size units tall.");
                    } else {
                        // 0.9.4: a material for the surface instead of a flat colour.
                        char fm[260];
                        std::snprintf(fm, sizeof fm, "%s", l.material_path.c_str());
                        if (ImGui::InputTextWithHint("Material##foliage", "optional .mat: stone, leaves, blades", fm, sizeof fm))
                            l.material_path = fm;
                        if (ImGui::IsItemDeactivatedAfterEdit()) committed = true;
                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(schizo::editor::AssetBrowserPanel::kPayloadMaterial)) {
                                l.material_path = static_cast<const char*>(pl->Data);
                                committed = true;
                            }
                            ImGui::EndDragDropTarget();
                        }
                        if (l.kind == sc::FoliageKind::Conifer || l.kind == sc::FoliageKind::Broadleaf ||
                            l.kind == sc::FoliageKind::Bush) {
                            // 0.9.20: the wood's own material, textured bark.
                            char fb[260];
                            std::snprintf(fb, sizeof fb, "%s", l.bark_material_path.c_str());
                            if (ImGui::InputTextWithHint("Bark material##foliage", "optional .mat: trunk and branches", fb, sizeof fb))
                                l.bark_material_path = fb;
                            if (ImGui::IsItemDeactivatedAfterEdit()) committed = true;
                            if (ImGui::BeginDragDropTarget()) {
                                if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(schizo::editor::AssetBrowserPanel::kPayloadMaterial)) {
                                    l.bark_material_path = static_cast<const char*>(pl->Data);
                                    committed = true;
                                }
                                ImGui::EndDragDropTarget();
                            }
                        }
                        changed |= ImGui::ColorEdit3(l.kind == sc::FoliageKind::Grass ? "Blades" : l.kind == sc::FoliageKind::Rock ? "Stone" : "Leaves",
                                                     &l.color_a.x, ImGuiColorEditFlags_NoInputs);
                        if (l.kind == sc::FoliageKind::Conifer || l.kind == sc::FoliageKind::Broadleaf) {
                            ImGui::SameLine();
                            changed |= ImGui::ColorEdit3("Trunk", &l.color_b.x, ImGuiColorEditFlags_NoInputs);
                        }
                    }
                    changed |= ImGui::SliderFloat("Per 100 m2", &l.density, 0.01f, 400.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
                    changed |= ImGui::SliderFloat("Size", &l.size, 0.1f, 40.0f);
                    changed |= ImGui::DragFloatRange2("Scale", &l.min_scale, &l.max_scale, 0.01f, 0.1f, 4.0f);
                    changed |= ImGui::Checkbox("Lean with the slope", &l.align_to_slope);
                    ImGui::SameLine();
                    changed |= ImGui::Checkbox("Casts shadow", &l.casts_shadow);
                    {
                        // Solid in Play: stops the player, rounds and creatures.
                        const char* solid_names[] = {"Solid: by kind (trees, rocks)", "Solid: no", "Solid: yes"};
                        int s = l.solid + 1;
                        if (ImGui::Combo("##solid", &s, solid_names, 3)) { l.solid = s - 1; changed = true; }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("In Play, solid foliage stops the player, rounds, grenades and creatures.\n"
                                              "By kind: trees, rocks and model files are solid; grass and bushes are not.");
                    }
                    changed |= ImGui::SliderFloat("Draw distance", &l.draw_distance, 10.0f, 2000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
                    int seed = static_cast<int>(l.seed);
                    if (ImGui::InputInt("Seed", &seed)) { l.seed = static_cast<uint32_t>(std::max(0, seed)); changed = true; }
                    if (ImGui::TreeNode("Where it grows")) {
                        changed |= ImGui::Checkbox("Only by rule", &l.rule.enabled);
                        ImGui::BeginDisabled(!l.rule.enabled);
                        changed |= ImGui::DragFloatRange2("Height", &l.rule.min_height, &l.rule.max_height, 0.5f, -1000.0f, 1000.0f,
                                                          "from %.1f", "to %.1f");
                        changed |= ImGui::DragFloatRange2("Slope", &l.rule.min_slope, &l.rule.max_slope, 0.5f, 0.0f, 90.0f,
                                                          "from %.0f deg", "to %.0f deg");
                        changed |= ImGui::SliderFloat("Break up", &l.rule.noise, 0.0f, 1.0f);
                        changed |= ImGui::SliderFloat("Patch size", &l.rule.noise_scale, 1.0f, 100.0f);
                        ImGui::EndDisabled();
                        const char* tex[] = {"anywhere", "texture layer 0", "texture layer 1", "texture layer 2", "texture layer 3"};
                        int on = l.on_texture_layer + 1;
                        if (ImGui::Combo("On", &on, tex, 5)) { l.on_texture_layer = on - 1; changed = true; }
                        if (l.on_texture_layer >= 0) changed |= ImGui::SliderFloat("Layer at least", &l.min_texture_weight, 0.05f, 1.0f);
                        if (!l.mask.empty() && ImGui::SmallButton("Forget painted density")) { l.mask.clear(); committed = true; }
                        ImGui::TreePop();
                    }
                    if (ImGui::TreeNode("How it grows")) {
                        changed |= ImGui::SliderFloat("Groves", &l.clump, -1.0f, 1.0f, "%.2f");
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("Above 0: gathers into groves with open ground between them.\n"
                                              "Below 0: grows in those gaps instead. Layers with the same\n"
                                              "grove seed share one pattern (a meadow in a forest's clearings).");
                        ImGui::BeginDisabled(l.clump == 0.0f);
                        changed |= ImGui::SliderFloat("Grove size", &l.clump_size, 4.0f, 300.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
                        int gseed = static_cast<int>(l.clump_seed);
                        if (ImGui::InputInt("Grove seed", &gseed)) { l.clump_seed = static_cast<uint32_t>(std::max(0, gseed)); changed = true; }
                        changed |= ImGui::SliderFloat("Old in the middle", &l.clump_scale, 0.0f, 1.0f);
                        ImGui::EndDisabled();
                        changed |= ImGui::SliderFloat("Lean", &l.lean, 0.0f, 45.0f, "%.0f deg");
                        changed |= ImGui::SliderFloat("Width", &l.width, 0.3f, 2.5f, "%.2f");
                        changed |= ImGui::SliderFloat("Width varies", &l.width_jitter, 0.0f, 0.9f, "%.2f");
                        if (l.kind == schizo::scene::FoliageKind::Conifer || l.kind == schizo::scene::FoliageKind::Broadleaf) {
                            ImGui::SeparatorText("Crown");
                            // Taken when the slider is let go: every crown is grown and
                            // baked once, so dragging must not grow one per step.
                            auto crown_slider = [&](const char* label, float& field, float lo, float hi) {
                                static ImGuiID held = 0;
                                static float held_v = 0.0f;
                                const ImGuiID id = ImGui::GetID(label);
                                float v = held == id ? held_v : field;
                                if (ImGui::SliderFloat(label, &v, lo, hi, "%.2f")) { held = id; held_v = v; }
                                if (held == id && ImGui::IsItemDeactivated()) {
                                    if (field != held_v) { field = held_v; changed = true; }
                                    held = 0;
                                }
                            };
                            crown_slider("Branch angle", l.branch_spread, 0.2f, 2.0f);
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip("Below 1: branches reach up, a narrow columnar crown.\n"
                                                  "Above 1: they reach out, a wide spreading crown.");
                            crown_slider("Droop", l.branch_droop, 0.0f, 1.0f);
                            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Branches bend down; at 1 the tree weeps.");
                            crown_slider("Crown starts", l.crown_start, 0.3f, 2.5f);
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip("How high the crown begins: above 1 a longer bare trunk.\n"
                                                  "Each distinct crown is grown and baked once, when the slider\n"
                                                  "is let go (at most 32 per session).");
                            crown_slider("Leaves", l.leafiness, 0.5f, 2.0f);
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip("Leaves per twig (and a little their size): below 1 sparse,\n"
                                                  "above 1 a lush, full crown. More leaves cost drawing time.");
                            if (ImGui::SmallButton("Kind's own crown")) {
                                l.branch_spread = 1.0f; l.branch_droop = 0.0f; l.crown_start = 1.0f; l.leafiness = 1.0f;
                                changed = true;
                            }
                        }
                        ImGui::TreePop();
                    }
                    if (ImGui::SmallButton("Remove layer")) remove = li;
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
            if (remove >= 0) { layers.erase(layers.begin() + remove); committed = true; }
            if (ImGui::Button("+ Trees")) { layers.push_back(sc::FoliageLayer{}); committed = true; }
            ImGui::SameLine();
            if (ImGui::Button("+ Grass")) {
                sc::FoliageLayer g;
                g.name = "Grass"; g.kind = sc::FoliageKind::Grass; g.size = 0.6f; g.density = 120.0f; g.draw_distance = 70.0f;
                g.align_to_slope = true; g.color_a = glm::vec3(0.25f, 0.45f, 0.15f); g.seed = static_cast<uint32_t>(layers.size() + 1);
                layers.push_back(g);
                committed = true;
            }
            ImGui::SameLine();
            if (ImGui::Button("+ Rocks")) {
                sc::FoliageLayer r;
                r.name = "Rocks"; r.kind = sc::FoliageKind::Rock; r.size = 1.0f; r.density = 0.5f; r.sink = 0.3f;
                r.align_to_slope = true; r.color_a = glm::vec3(0.42f, 0.40f, 0.37f); r.seed = static_cast<uint32_t>(layers.size() + 7);
                layers.push_back(r);
                committed = true;
            }

            ImGui::Separator();
            if (ImGui::Checkbox("Paint Foliage##fol", &editor_state.foliage_paint_active) && editor_state.foliage_paint_active) {
                editor_state.terrain_sculpt_active = false;
                editor_state.terrain_paint_active = false;
                editor_state.terrain_water_active = false;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("(drag: more; Shift-drag: clear)");
            if (editor_state.foliage_paint_active && !layers.empty()) {
                editor_state.foliage_paint_layer = std::clamp(editor_state.foliage_paint_layer, 0, static_cast<int>(layers.size()) - 1);
                if (ImGui::BeginCombo("Layer##folpaint", layers[static_cast<size_t>(editor_state.foliage_paint_layer)].name.c_str())) {
                    for (int li = 0; li < static_cast<int>(layers.size()); ++li)
                        if (ImGui::Selectable((layers[static_cast<size_t>(li)].name + "##fp" + std::to_string(li)).c_str(),
                                              li == editor_state.foliage_paint_layer))
                            editor_state.foliage_paint_layer = li;
                    ImGui::EndCombo();
                }
                ImGui::SliderFloat("Brush radius##folpaint", &editor_state.terrain_brush_radius, 0.5f, 80.0f);
                ImGui::SliderFloat("Strength##folpaint", &editor_state.foliage_paint_strength, 0.05f, 1.0f);
            }

            // Write back. A drag (colour, slider) changes the forest live but is
            // one undo step, recorded when the widget is let go.
            if (changed || committed) {
                static std::vector<sc::FoliageLayer> drag_before;
                static bool dragging = false;
                if (!dragging) { drag_before = foliage_comp->Layers(); dragging = true; }
                foliage_comp->MutableLayers() = layers;
                editor_state.editor_scene->MarkModified();
                if (committed || !ImGui::IsAnyItemActive()) {
                    const uint32_t eid = selected_entity->GetId();
                    auto set = [&editor_state, eid](const std::vector<sc::FoliageLayer>& ls) {
                        auto scn = editor_state.editor_scene->GetScene();
                        auto en = scn ? scn->GetEntityById(eid) : nullptr;
                        if (auto f = en ? en->GetComponent<sc::FoliageComponent>() : nullptr) f->MutableLayers() = ls;
                        editor_state.editor_scene->MarkModified();
                    };
                    editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                        [set, after = layers] { set(after); }, [set, before = drag_before] { set(before); }, "Edit foliage"));
                    dragging = false;
                }
            } else if (!ImGui::IsAnyItemActive()) {
                // A drag that ended this frame without a further change.
                static bool* none = nullptr; (void)none;
            }
            ImGui::TreePop();
        }
        if (terrain_comp) {
            if (ImGui::TreeNodeEx("Terrain", ImGuiTreeNodeFlags_DefaultOpen)) {
                // These three sliders APPLY ON RELEASE, not on every tick.
                //
                // Each of them dirties the whole terrain, and a full rebuild
                // re-meshes every chunk: regenerating LODs and meshlets and
                // allocating two GPU buffers per chunk. Measured on an RTX 3060,
                // one full rebuild costs roughly 0.1 s at resolution 128, 0.6 s
                // at 320, 1.5 s at 512 and 5.7 s at 1024.
                //
                // Applying per tick meant a drag paid that on EVERY FRAME of the
                // gesture, so past about resolution 300 the editor stopped
                // responding for as long as the mouse was down — reported as
                // "terrain above resolution 300 generates extreme lag". Now a
                // drag costs exactly one rebuild, on release.
                //
                // Resolution and Size are also DESTRUCTIVE (Resize flattens the
                // heightmap), so per-tick application wiped the user's sculpt
                // once per frame while dragging. Deferring fixes that too: the
                // heightmap is cleared once, when the value is actually chosen.
                static uint32_t terr_dim_synced_id = 0xFFFFFFFFu;
                static int      terr_pending_res   = 64;
                static float    terr_pending_size  = 100.0f;
                static float    terr_pending_hs    = 1.0f;
                const uint32_t  terr_dim_eid = selected_entity->GetId();
                if (terr_dim_synced_id != terr_dim_eid) {
                    terr_pending_res  = terrain_comp->GetResolution();
                    terr_pending_size = terrain_comp->GetSize();
                    terr_pending_hs   = terrain_comp->GetHeightScale();
                    terr_dim_synced_id = terr_dim_eid;
                }

                ImGui::Text("Grid: %d x %d cells over %.0f m",
                            terrain_comp->GetResolution(), terrain_comp->GetResolution(),
                            terrain_comp->GetSize());

                ImGui::SliderInt("Resolution##terrain", &terr_pending_res, 8, 1024);
                const bool res_commit = ImGui::IsItemDeactivatedAfterEdit();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Applied when you release the slider — a full re-mesh of a\n"
                                      "large terrain takes seconds, so it must not run every frame\n"
                                      "of a drag.\n\n"
                                      "Changing resolution or size RESETS the heightmap to flat.\n"
                                      "Sculpting only rebuilds the chunks the brush touches.");

                ImGui::SliderFloat("Size (m)##terrain", &terr_pending_size, 4.0f, 8000.0f,
                                   "%.0f", ImGuiSliderFlags_Logarithmic);
                const bool size_commit = ImGui::IsItemDeactivatedAfterEdit();

                if (res_commit || size_commit) {
                    // Resize is destructive and expensive; skip it entirely when
                    // the released value matches what the terrain already has
                    // (clicking a slider without moving it should not flatten a
                    // sculpted terrain).
                    if (terr_pending_res != terrain_comp->GetResolution() ||
                        std::abs(terr_pending_size - terrain_comp->GetSize()) > 1e-3f) {
                        terrain_comp->Resize(terr_pending_res, terr_pending_size);
                        editor_state.editor_scene->MarkModified();
                    }
                }

                ImGui::SliderFloat("Height Scale##terrain", &terr_pending_hs, 0.1f, 10.0f);
                if (ImGui::IsItemDeactivatedAfterEdit() &&
                    std::abs(terr_pending_hs - terrain_comp->GetHeightScale()) > 1e-4f) {
                    terrain_comp->SetHeightScale(terr_pending_hs);
                    editor_state.editor_scene->MarkModified();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Applied on release. Height scale is baked into the mesh\n"
                                      "vertices, so changing it re-meshes the whole terrain.");

                // Say so when a pending value differs from what is on screen, so
                // "I moved the slider and nothing happened" has an answer.
                if (terr_pending_res != terrain_comp->GetResolution() ||
                    std::abs(terr_pending_size - terrain_comp->GetSize()) > 1e-3f ||
                    std::abs(terr_pending_hs - terrain_comp->GetHeightScale()) > 1e-4f) {
                    ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.35f, 1.0f),
                                       "Pending — release the slider to apply.");
                }
                if (ImGui::Button("Flatten##terrain")) {
                    terrain_comp->Flatten(0.0f);
                    editor_state.editor_scene->MarkModified();
                }

                ImGui::Separator();
                if (ImGui::Checkbox("Sculpt Mode##terrain", &editor_state.terrain_sculpt_active)) {
                    if (editor_state.terrain_sculpt_active) {
                        editor_state.terrain_paint_active = false;
                        editor_state.terrain_water_active = false;
                    }
                }
                ImGui::SameLine();
                ImGui::TextDisabled("(Left-drag over terrain)");
                ImGui::Combo("Brush##terrain", &editor_state.terrain_brush_mode,
                             schizo::scene::kTerrainBrushNames, schizo::scene::kTerrainBrushCount);
                switch (static_cast<schizo::scene::TerrainBrush>(editor_state.terrain_brush_mode)) {
                    case schizo::scene::TerrainBrush::DigHole:
                    case schizo::scene::TerrainBrush::FillHole:
                        ImGui::TextDisabled("Holes carve the surface + collision —\n"
                                            "build caves (or underwater entrances) through them.");
                        break;
                    case schizo::scene::TerrainBrush::Flatten:
                        ImGui::TextDisabled("Levels to the height where the stroke began.");
                        break;
                    case schizo::scene::TerrainBrush::Noise:
                        ImGui::SliderFloat("Bump size##terrain", &editor_state.terrain_brush_noise, 0.5f, 40.0f);
                        break;
                    case schizo::scene::TerrainBrush::Terrace:
                        ImGui::SliderFloat("Step height##terrain", &editor_state.terrain_brush_step, 0.25f, 20.0f);
                        break;
                    case schizo::scene::TerrainBrush::Ramp:
                        ImGui::TextDisabled("Press where the slope starts, drag to where it ends.\n"
                                            "Radius is the ramp's half-width.");
                        break;
                    case schizo::scene::TerrainBrush::Erode:
                        ImGui::SliderFloat("Slope that holds##terrain", &editor_state.terrain_brush_talus, 0.1f, 3.0f);
                        ImGui::TextDisabled("Steeper ground slides down until it is this steep.");
                        break;
                    default: break;
                }
                ImGui::SliderFloat("Radius##terrain",   &editor_state.terrain_brush_radius,   0.5f, 50.0f);
                ImGui::SliderFloat("Strength##terrain", &editor_state.terrain_brush_strength, 0.01f, 5.0f);
                ImGui::SliderFloat("Falloff##terrain",  &editor_state.terrain_brush_falloff,  0.0f, 1.0f);

                // ── Water: let it out at a spring and see where it goes ──
                ImGui::Separator();
                if (ImGui::Checkbox("Water Source Mode##terrain", &editor_state.terrain_water_active)) {
                    if (editor_state.terrain_water_active) {
                        editor_state.terrain_sculpt_active = false;
                        editor_state.terrain_paint_active = false;
                    }
                }
                ImGui::SameLine();
                ImGui::TextDisabled("(click a spot on the terrain)");
                if (editor_state.terrain_water_active) {
                    ImGui::TextDisabled("The water runs downhill, fills hollows into lakes up to\n"
                                        "their rim, and runs on to the sea or the edge of the land.");
                    ImGui::SliderFloat("River width##terrainwater", &editor_state.terrain_river_width, 0.5f, 20.0f);
                    ImGui::SliderFloat("Bed depth##terrainwater", &editor_state.terrain_river_depth, 0.1f, 10.0f);
                    ImGui::Combo("Bed shape##terrainwater", &editor_state.terrain_river_bed, kRiverBedItems);
                    ImGui::Checkbox("Cut the bed into the terrain##terrainwater", &editor_state.terrain_river_carve);
                }

                // ── Whole-terrain tools: each is one undo step ──
                if (ImGui::TreeNode("Whole terrain##terraintools")) {
                    // Run `edit` on the terrain and record it as one undoable step.
                    auto whole = [&](const char* what, const std::function<void()>& edit) {
                        const std::vector<float> before = terrain_comp->Heights();
                        const int hres = terrain_comp->GetResolution();
                        std::vector<uint8_t> holes(static_cast<size_t>(hres) * hres, 0);
                        for (int hz = 0; hz < hres; ++hz)
                            for (int hx = 0; hx < hres; ++hx)
                                holes[static_cast<size_t>(hz) * hres + hx] = terrain_comp->HasHole(hx, hz) ? 1u : 0u;
                        edit();
                        PushTerrainStrokeCommand(editor_state, editor_state.editor_scene->GetScene(),
                                                 selected_entity->GetId(), before, holes);
                        editor_state.editor_scene->MarkModified();
                        editor_state.set_status(what);
                    };
                    ImGui::SliderFloat("Height##terraingen", &editor_state.terrain_gen_height, 1.0f, 300.0f);
                    ImGui::SliderFloat("Hill size##terraingen", &editor_state.terrain_gen_feature, 5.0f, 500.0f);
                    ImGui::InputInt("Seed##terraingen", &editor_state.terrain_gen_seed);
                    if (ImGui::Button("Generate hills##terraingen"))
                        whole("Generated hills", [&] {
                            schizo::scene::generate_terrain_noise(*terrain_comp, editor_state.terrain_gen_height,
                                                                  editor_state.terrain_gen_feature,
                                                                  static_cast<uint32_t>(editor_state.terrain_gen_seed));
                        });
                    ImGui::SameLine();
                    if (ImGui::Button("Erode##terraingen"))
                        whole("Eroded the terrain", [&] {
                            schizo::scene::erode_terrain(*terrain_comp, 60, editor_state.terrain_brush_talus);
                        });
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Wears every slope steeper than the Erode brush's\n\"slope that holds\" down toward it. Press again for more.");
                    ImGui::Separator();
                    ImGui::InputText("Heightmap file##terrainhm", editor_state.terrain_heightmap_path,
                                     sizeof editor_state.terrain_heightmap_path);
                    ImGui::TextDisabled("16-bit greyscale: .pgm, or raw (.r16 / .raw), square.");
                    if (ImGui::Button("Export##terrainhm")) {
                        float lo = 0.0f, hi = 0.0f;
                        if (schizo::scene::save_terrain_heightmap(*terrain_comp, editor_state.terrain_heightmap_path, &lo, &hi)) {
                            editor_state.terrain_import_lo = lo;
                            editor_state.terrain_import_hi = hi;
                            char msg[320];
                            std::snprintf(msg, sizeof msg, "Exported heightmap (black = %.2f, white = %.2f)", lo, hi);
                            editor_state.set_status(msg);
                        } else {
                            editor_state.set_status("Could not write the heightmap file");
                        }
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Import##terrainhm")) {
                        std::string why;
                        bool ok = false;
                        whole("Imported heightmap", [&] {
                            ok = schizo::scene::load_terrain_heightmap(*terrain_comp, editor_state.terrain_heightmap_path,
                                                                       editor_state.terrain_import_lo,
                                                                       editor_state.terrain_import_hi, &why);
                        });
                        if (!ok) editor_state.set_status("Heightmap not imported: " + why);
                    }
                    ImGui::DragFloatRange2("Black / white height##terrainhm", &editor_state.terrain_import_lo,
                                           &editor_state.terrain_import_hi, 0.5f);
                    ImGui::TreePop();
                }

                // ── Stamps and splines (0.9.24): shapes and paths that stay editable ──
                if (editor_state.test_open_stack_panel) {
                    ImGui::SetNextItemOpen(true);
                    ImGui::SetScrollHereY(0.0f);
                }
                if (ImGui::TreeNode("Stamps and splines##terrainstack")) {
                    using schizo::scene::TerrainStamp;
                    using schizo::scene::TerrainSpline;
                    auto& stamps  = terrain_comp->MutableStamps();
                    auto& splines = terrain_comp->MutableSplines();
                    const auto st0 = stamps;
                    const auto sp0 = splines;
                    const uint32_t stack_eid = selected_entity->GetId();
                    // One undo step: the stack before -> as it is now.
                    auto push_stack = [&](const char* what, std::vector<TerrainStamp> bs, std::vector<TerrainSpline> bp) {
                        PushTerrainStackCommand(editor_state, editor_state.editor_scene->GetScene(), stack_eid,
                                                std::move(bs), std::move(bp), what);
                    };
                    auto changed_now = [&](const char* what) {   // buttons, checkboxes, combos
                        terrain_comp->MarkStackDirty();
                        push_stack(what, st0, sp0);
                    };
                    auto track_drag = [&](bool changed, const char* what) {   // drags: one step per drag
                        if (ImGui::IsItemActivated()) {
                            editor_state.stack_before_stamps = st0;
                            editor_state.stack_before_splines = sp0;
                        }
                        if (changed) { terrain_comp->MarkStackDirty(); editor_state.editor_scene->MarkModified(); }
                        if (ImGui::IsItemDeactivatedAfterEdit())
                            push_stack(what, editor_state.stack_before_stamps, editor_state.stack_before_splines);
                    };
                    // New things go where the camera looks at the ground, else the middle.
                    glm::vec2 drop(0.0f);
                    {
                        const glm::vec3 tb = selected_entity->GetTransform()->GetWorldPosition();
                        const glm::vec3 ro = editor_state.viewport_camera.GetPosition();
                        const glm::vec3 rd = -glm::vec3(glm::inverse(editor_state.viewport_camera.GetViewMatrix())[2]);
                        const float half = terrain_comp->GetSize() * 0.5f;
                        for (float t = 1.0f; t < 4000.0f; t += std::max(0.5f, terrain_comp->CellSize())) {
                            const glm::vec3 lp = ro + rd * t - tb;
                            if (lp.x < -half || lp.x > half || lp.z < -half || lp.z > half) continue;
                            if (lp.y <= terrain_comp->SampleHeightLocal(lp.x, lp.z)) { drop = glm::vec2(lp.x, lp.z); break; }
                        }
                    }
                    ImGui::TextDisabled("Shapes and paths kept apart from the ground: move, resize or delete\n"
                                        "them any time and the ground beneath comes back, with your sculpting.");
                    static const char* kShapes[] = {"Hill", "Mountain", "Crater", "Plateau", "Flatten"};
                    static const char* kBlends[] = {"Add", "Raise only (max)", "Lower only (min)"};
                    static const char* kKinds[]  = {"Road", "Ridge / valley"};
                    for (int k = 0; k < TerrainStamp::kShapeCount; ++k) {
                        if (k) ImGui::SameLine();
                        char lbl[48];
                        std::snprintf(lbl, sizeof lbl, "+ %s##stampadd%d", kShapes[k], k);
                        if (ImGui::SmallButton(lbl)) {
                            TerrainStamp ns;
                            ns.shape = k;
                            ns.x = drop.x; ns.z = drop.y;
                            const float sz = terrain_comp->GetSize();
                            ns.radius = std::clamp(sz * 0.08f, 4.0f, 200.0f);
                            ns.height = k == TerrainStamp::Mountain ? ns.radius * 0.9f
                                      : k == TerrainStamp::Crater   ? ns.radius * 0.25f
                                      : k == TerrainStamp::Flatten  ? terrain_comp->SampleHeightLocal(drop.x, drop.y)
                                                                    : ns.radius * 0.35f;
                            ns.seed = static_cast<uint32_t>(stamps.size() * 7919u + 13u);
                            ns.name = std::string(kShapes[k]) + " " + std::to_string(stamps.size() + 1);
                            stamps.push_back(ns);
                            editor_state.stack_sel_stamp = static_cast<int>(stamps.size()) - 1;
                            editor_state.stack_sel_spline = -1;
                            changed_now("Add a stamp");
                        }
                    }
                    for (int k = 0; k < TerrainSpline::kKindCount; ++k) {
                        if (k) ImGui::SameLine();
                        char lbl[48];
                        std::snprintf(lbl, sizeof lbl, "+ %s##splineadd%d", k == 0 ? "Road" : "Ridge", k);
                        if (ImGui::SmallButton(lbl)) {
                            TerrainSpline ns;
                            ns.kind = k;
                            const float len = std::clamp(terrain_comp->GetSize() * 0.15f, 10.0f, 300.0f);
                            const float hw  = k == 0 ? 3.0f : len * 0.08f;
                            for (int q = 0; q < 3; ++q) {
                                const float px = drop.x + (q - 1) * len * 0.5f;
                                const float y = k == 0 ? terrain_comp->SampleHeightLocal(px, drop.y)
                                                       : len * 0.08f;
                                ns.points.emplace_back(px, drop.y, y, hw);
                            }
                            ns.shoulder = k == 0 ? 4.0f : len * 0.1f;
                            ns.name = std::string(k == 0 ? "Road " : "Ridge ") + std::to_string(splines.size() + 1);
                            splines.push_back(ns);
                            editor_state.stack_sel_spline = static_cast<int>(splines.size()) - 1;
                            editor_state.stack_sel_stamp = -1;
                            changed_now("Add a spline");
                        }
                    }
                    ImGui::Checkbox("Handles in the viewport##stack", &editor_state.stack_handles);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Drag a stamp's centre or a spline's point to move it.\n"
                                          "Ctrl+click a spline to add a point there; Alt+click a point to remove it.");
                    int del_stamp = -1, del_spline = -1;
                    for (int i = 0; i < static_cast<int>(stamps.size()); ++i) {
                        TerrainStamp& s = stamps[static_cast<size_t>(i)];
                        ImGui::PushID(i);
                        const bool open = ImGui::TreeNodeEx("##stamp", editor_state.stack_sel_stamp == i ? ImGuiTreeNodeFlags_Selected : 0,
                                                            "%s  (%s)", s.name.c_str(), kShapes[std::clamp(s.shape, 0, 4)]);
                        if (ImGui::IsItemClicked()) { editor_state.stack_sel_stamp = i; editor_state.stack_sel_spline = -1; }
                        if (open) {
                            char nb[64];
                            std::snprintf(nb, sizeof nb, "%s", s.name.c_str());
                            if (ImGui::InputText("Name", nb, sizeof nb)) s.name = nb;
                            if (ImGui::IsItemDeactivatedAfterEdit()) push_stack("Rename a stamp", st0, sp0);
                            if (ImGui::Checkbox("On", &s.enabled)) changed_now("Turn a stamp on/off");
                            ImGui::SameLine();
                            if (ImGui::Combo("Shape", &s.shape, kShapes, TerrainStamp::kShapeCount)) changed_now("Change a stamp's shape");
                            if (s.shape != TerrainStamp::Flatten && ImGui::Combo("Meets the ground", &s.blend, kBlends, TerrainStamp::kBlendCount))
                                changed_now("Change how a stamp meets the ground");
                            float xz[2] = {s.x, s.z};
                            track_drag(ImGui::DragFloat2("Position", xz, 0.25f) && ((s.x = xz[0]), (s.z = xz[1]), true), "Move a stamp");
                            track_drag(ImGui::DragFloat("Radius", &s.radius, 0.1f, 0.5f, 5000.0f), "Resize a stamp");
                            track_drag(ImGui::DragFloat(s.shape == TerrainStamp::Flatten ? "Level" : s.shape == TerrainStamp::Crater ? "Depth" : "Height",
                                                        &s.height, 0.1f), "Change a stamp's height");
                            track_drag(ImGui::SliderFloat("Soft edge", &s.falloff, 0.0f, 1.0f), "Change a stamp's edge");
                            track_drag(ImGui::DragFloat("Turn", &s.rotation, 0.5f, -360.0f, 360.0f, "%.0f deg"), "Turn a stamp");
                            track_drag(ImGui::DragFloat("Stretch", &s.stretch, 0.01f, 0.2f, 8.0f), "Stretch a stamp");
                            if (s.shape == TerrainStamp::Mountain) {
                                track_drag(ImGui::SliderFloat("Roughness", &s.roughness, 0.0f, 1.0f), "Change a mountain's roughness");
                                int seed = static_cast<int>(s.seed);
                                if (ImGui::InputInt("Seed", &seed)) { s.seed = static_cast<uint32_t>(seed); changed_now("Change a mountain's seed"); }
                            }
                            int pl = s.paint_layer + 1;
                            if (ImGui::SliderInt("Paints layer", &pl, 0, schizo::scene::kTerrainLayers, pl == 0 ? "none" : "%d")) {
                                s.paint_layer = pl - 1;
                                terrain_comp->MarkStackDirty();
                            }
                            if (ImGui::IsItemActivated()) { editor_state.stack_before_stamps = st0; editor_state.stack_before_splines = sp0; }
                            if (ImGui::IsItemDeactivatedAfterEdit())
                                push_stack("Change what a stamp paints", editor_state.stack_before_stamps, editor_state.stack_before_splines);
                            if (ImGui::SmallButton("Delete")) del_stamp = i;
                            ImGui::SameLine();
                            if (ImGui::SmallButton("Copy")) {
                                TerrainStamp c = s;
                                c.x += s.radius; c.name += " copy";
                                stamps.push_back(c);
                                ImGui::TreePop(); ImGui::PopID();
                                changed_now("Copy a stamp");
                                break;
                            }
                            ImGui::TreePop();
                        }
                        ImGui::PopID();
                    }
                    for (int i = 0; i < static_cast<int>(splines.size()); ++i) {
                        TerrainSpline& sp = splines[static_cast<size_t>(i)];
                        ImGui::PushID(1000 + i);
                        const bool open = ImGui::TreeNodeEx("##spline", editor_state.stack_sel_spline == i ? ImGuiTreeNodeFlags_Selected : 0,
                                                            "%s  (%s, %d points)", sp.name.c_str(), kKinds[std::clamp(sp.kind, 0, 1)],
                                                            static_cast<int>(sp.points.size()));
                        if (ImGui::IsItemClicked()) { editor_state.stack_sel_spline = i; editor_state.stack_sel_stamp = -1; }
                        if (open) {
                            char nb[64];
                            std::snprintf(nb, sizeof nb, "%s", sp.name.c_str());
                            if (ImGui::InputText("Name", nb, sizeof nb)) sp.name = nb;
                            if (ImGui::IsItemDeactivatedAfterEdit()) push_stack("Rename a spline", st0, sp0);
                            if (ImGui::Checkbox("On", &sp.enabled)) changed_now("Turn a spline on/off");
                            ImGui::SameLine();
                            if (ImGui::Combo("Kind", &sp.kind, kKinds, TerrainSpline::kKindCount)) changed_now("Change a spline's kind");
                            track_drag(ImGui::DragFloat("Shoulder", &sp.shoulder, 0.05f, 0.1f, 500.0f, "%.1f m"), "Change a spline's shoulder");
                            // Width and height for the whole path at once (each point keeps its own).
                            float hw = 0.0f, hy = 0.0f;
                            for (const auto& q : sp.points) { hw += q.w; hy += q.z; }
                            const float np = static_cast<float>(std::max<size_t>(1, sp.points.size()));
                            hw /= np; hy /= np;
                            float nhw = hw * 2.0f;
                            if (ImGui::DragFloat("Width", &nhw, 0.05f, 0.2f, 1000.0f, "%.1f m")) {
                                const float f = (nhw * 0.5f) / std::max(hw, 0.01f);
                                for (auto& q : sp.points) q.w = std::max(0.1f, q.w * f);
                                track_drag(true, "Widen a spline");
                            } else track_drag(false, "Widen a spline");
                            float nhy = hy;
                            if (ImGui::DragFloat(sp.kind == TerrainSpline::Road ? "Height (all points)" : "Raise (all points; < 0 cuts)", &nhy, 0.05f)) {
                                for (auto& q : sp.points) q.z += nhy - hy;
                                track_drag(true, "Raise a spline");
                            } else track_drag(false, "Raise a spline");
                            int pl = sp.paint_layer + 1;
                            if (ImGui::SliderInt("Paints layer", &pl, 0, schizo::scene::kTerrainLayers, pl == 0 ? "none" : "%d")) {
                                sp.paint_layer = pl - 1;
                                terrain_comp->MarkStackDirty();
                            }
                            if (ImGui::IsItemActivated()) { editor_state.stack_before_stamps = st0; editor_state.stack_before_splines = sp0; }
                            if (ImGui::IsItemDeactivatedAfterEdit())
                                push_stack("Change what a spline paints", editor_state.stack_before_stamps, editor_state.stack_before_splines);
                            if (ImGui::TreeNode("Points")) {
                                for (size_t q = 0; q < sp.points.size(); ++q) {
                                    ImGui::PushID(static_cast<int>(q));
                                    glm::vec4& pt = sp.points[q];
                                    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
                                    float v2[2] = {pt.x, pt.y};
                                    track_drag(ImGui::DragFloat2("##xz", v2, 0.25f) && ((pt.x = v2[0]), (pt.y = v2[1]), true), "Move a spline point");
                                    ImGui::SameLine();
                                    ImGui::SetNextItemWidth(60.0f);
                                    track_drag(ImGui::DragFloat("##y", &pt.z, 0.05f, 0.0f, 0.0f, "y %.1f"), "Raise a spline point");
                                    ImGui::SameLine();
                                    ImGui::SetNextItemWidth(60.0f);
                                    track_drag(ImGui::DragFloat("##w", &pt.w, 0.05f, 0.1f, 500.0f, "w %.1f"), "Widen a spline point");
                                    ImGui::PopID();
                                }
                                if (ImGui::SmallButton("+ Point at the end") && !sp.points.empty()) {
                                    glm::vec4 e = sp.points.back();
                                    if (sp.points.size() >= 2) {
                                        const glm::vec4 d = e - sp.points[sp.points.size() - 2];
                                        e.x += d.x; e.y += d.y;
                                    } else e.x += 10.0f;
                                    sp.points.push_back(e);
                                    changed_now("Add a spline point");
                                }
                                ImGui::TreePop();
                            }
                            if (ImGui::SmallButton("Delete")) del_spline = i;
                            ImGui::TreePop();
                        }
                        ImGui::PopID();
                    }
                    if (del_stamp >= 0 && del_stamp < static_cast<int>(stamps.size())) {
                        stamps.erase(stamps.begin() + del_stamp);
                        editor_state.stack_sel_stamp = -1;
                        changed_now("Delete a stamp");
                    }
                    if (del_spline >= 0 && del_spline < static_cast<int>(splines.size())) {
                        splines.erase(splines.begin() + del_spline);
                        editor_state.stack_sel_spline = -1;
                        changed_now("Delete a spline");
                    }
                    if (!terrain_comp->HasStack() && !terrain_comp->StackBaseHeights().empty())
                        terrain_comp->MarkStackDirty();   // the last one went: the ground beneath is freed on rebuild
                    if (terrain_comp->HasStack()) {
                        if (ImGui::Button("Bake into the ground##stack")) {
                            // Keep the ground as it is now and forget the stamps. Undo
                            // brings them back with the ground that was beneath them.
                            struct Kept { std::vector<TerrainStamp> s; std::vector<TerrainSpline> p;
                                          std::vector<float> base, last; std::vector<uint8_t> sbase, slast; };
                            auto kept = std::make_shared<Kept>(Kept{stamps, splines, terrain_comp->StackBaseHeights(),
                                                                    terrain_comp->StackLastHeights(), terrain_comp->StackBaseSplat(),
                                                                    terrain_comp->StackLastSplat()});
                            std::weak_ptr<schizo::scene::Scene> wsc = editor_state.editor_scene->GetScene();
                            auto bake = [wsc, stack_eid](bool on, const std::shared_ptr<Kept>& k) {
                                auto e = FindEntityById(wsc.lock(), stack_eid);
                                auto t = e ? e->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                                if (!t) return;
                                t->MutableStamps()  = on ? std::vector<TerrainStamp>{}  : k->s;
                                t->MutableSplines() = on ? std::vector<TerrainSpline>{} : k->p;
                                t->StackBaseHeights() = on ? std::vector<float>{} : k->base;
                                t->StackLastHeights() = on ? std::vector<float>{} : k->last;
                                t->StackBaseSplat()   = on ? std::vector<uint8_t>{} : k->sbase;
                                t->StackLastSplat()   = on ? std::vector<uint8_t>{} : k->slast;
                                t->MarkStackDirty();
                                t->SetStackBuiltVersion(t->StackVersion());   // the ground itself is unchanged
                            };
                            bake(true, kept);
                            editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                                [bake, kept] { bake(true, kept); }, [bake, kept] { bake(false, kept); },
                                "Bake stamps into the ground"));
                            editor_state.editor_scene->MarkModified();
                        }
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("The ground stays as it is; the stamps and splines can no longer be moved.");
                    }
                    schizo::scene::rebuild_terrain_stack(*terrain_comp);
                    ImGui::TreePop();
                }

                // ── Texture splat painting (Phase C) ──
                ImGui::Separator();
                if (ImGui::Checkbox("Paint Mode##terrain", &editor_state.terrain_paint_active)) {
                    if (editor_state.terrain_paint_active) editor_state.terrain_water_active = false;
                    if (editor_state.terrain_paint_active) editor_state.terrain_sculpt_active = false;
                }
                ImGui::SameLine();
                ImGui::TextDisabled("(Left-drag paints active layer)");

                ImGui::Text("Active layer:");
                ImGui::SameLine();
                for (int i = 0; i < schizo::scene::kTerrainLayers; ++i) {
                    char rb[16]; std::snprintf(rb, sizeof rb, "%d##tpl", i);
                    if (i) ImGui::SameLine();
                    ImGui::RadioButton(rb, &editor_state.terrain_paint_layer, i);
                }
                ImGui::SliderFloat("Paint Strength##terrain", &editor_state.terrain_paint_strength, 0.01f, 1.0f);
                ImGui::SliderFloat("Paint Radius##terrain",   &editor_state.terrain_brush_radius,   0.5f, 50.0f);

                // Layers by rule: rewrite the splatmap from each layer's rule
                // (set under the layer). One undo step; paint on top after.
                {
                    bool any_rule = false;
                    for (int ri = 0; ri < schizo::scene::kTerrainLayers; ++ri)
                        any_rule = any_rule || terrain_comp->GetLayerRule(ri).enabled;
                    ImGui::BeginDisabled(!any_rule);
                    if (ImGui::Button("Apply layer rules##terrain")) {
                        const uint32_t eid = selected_entity->GetId();
                        const std::vector<uint8_t> before = terrain_comp->Splat();
                        schizo::scene::apply_terrain_layer_rules(*terrain_comp);
                        const std::vector<uint8_t> after = terrain_comp->Splat();
                        auto set = [&editor_state, eid](const std::vector<uint8_t>& px) {
                            auto sc = editor_state.editor_scene->GetScene();
                            auto en = sc ? sc->GetEntityById(eid) : nullptr;
                            auto tcx = en ? en->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                            if (!tcx || tcx->Splat().size() != px.size()) return;   // resized since: leave it
                            tcx->MutableSplat() = px;
                            tcx->MarkSplatDirty();
                            editor_state.editor_scene->MarkModified();
                        };
                        editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                            [set, after] { set(after); }, [set, before] { set(before); }, "Apply terrain layer rules"));
                        editor_state.editor_scene->MarkModified();
                        editor_state.set_status("Layers placed by rule");
                    }
                    ImGui::EndDisabled();
                    ImGui::SameLine();
                    ImGui::TextDisabled(any_rule ? "(replaces what was painted)" : "(give a layer a rule first)");
                }

                // Triplanar. Sits above the per-layer list because it is a
                // property of the terrain surface, not of any one layer.
                {
                    bool tri = terrain_comp->GetTriplanar();
                    if (ImGui::Checkbox("Triplanar projection##terr", &tri)) {
                        terrain_comp->SetTriplanar(tri);
                        editor_state.editor_scene->MarkModified();
                    }
                    if (ImGui::IsItemHovered()) {
                        ImGui::BeginTooltip();
                        ImGui::TextUnformatted("A heightfield is textured from directly above, so the");
                        ImGui::TextUnformatted("steeper a slope the more its texture is stretched -");
                        ImGui::TextUnformatted("cliffs become smears. This samples down all three");
                        ImGui::TextUnformatted("world axes and blends by the normal.");
                        ImGui::Separator();
                        ImGui::TextUnformatted("Costs three texture fetches where the blend is active.");
                        ImGui::EndTooltip();
                    }
                    if (tri) {
                        float sh = terrain_comp->GetTriplanarSharpness();
                        ImGui::SetNextItemWidth(-70.0f);
                        if (ImGui::SliderFloat("##trisharp", &sh, 1.0f, 16.0f, "%.1f")) {
                            terrain_comp->SetTriplanarSharpness(sh);
                            editor_state.editor_scene->MarkModified();
                        }
                        ImGui::SameLine();
                        ImGui::TextDisabled("blend sharpness");
                    }
                    // 0.9.4: break up the textures' repeat.
                    float var = terrain_comp->GetTilingVariation();
                    ImGui::SetNextItemWidth(-70.0f);
                    if (ImGui::SliderFloat("##tilevar", &var, 0.0f, 1.0f, "%.2f")) {
                        terrain_comp->SetTilingVariation(var);
                        editor_state.editor_scene->MarkModified();
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("tiling variation");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Breaks up the textures' repeat: each texture shifted differently region\n"
                                          "by region, the distance sampled coarser, a slow change of brightness.\n"
                                          "0: the plain tiling.");
                    ImGui::Separator();
                }

                // Per-layer surface + tiling.
                //
                // Two ways to give a layer a surface, and the panel says which
                // one is in effect rather than leaving it to be inferred:
                //   - a MATERIAL (.mat) — albedo, normal and metal/rough maps
                //     plus tint and PBR factors, shared with objects;
                //   - a single TEXTURE — the fast blockout path, and what every
                //     terrain painted before materials existed already uses.
                // A material wins when both are set, exactly as it does on a
                // MeshRendererComponent.
                //
                // Tiling stays on the terrain, not in the material: one rock has
                // to repeat 8 times across a 100 m terrain and 300 across a 4 km
                // one, so putting it in the .mat would make a shared rock
                // unusable on two terrains of different sizes.
                ImGui::TextDisabled("Drop a .mat for full PBR, or a texture for a quick blockout.");
                static uint32_t terr_synced_id = 0xFFFFFFFFu;
                static char     terr_layer_buf[schizo::scene::kTerrainLayers][260];
                static char     terr_mat_buf[schizo::scene::kTerrainLayers][260];
                const uint32_t  terr_eid = selected_entity->GetId();
                if (terr_synced_id != terr_eid) {
                    for (int i = 0; i < schizo::scene::kTerrainLayers; ++i) {
                        std::snprintf(terr_layer_buf[i], sizeof terr_layer_buf[i],
                                      "%s", terrain_comp->GetLayerPath(i).c_str());
                        std::snprintf(terr_mat_buf[i], sizeof terr_mat_buf[i],
                                      "%s", terrain_comp->GetLayerMaterial(i).c_str());
                    }
                    terr_synced_id = terr_eid;
                }
                for (int i = 0; i < schizo::scene::kTerrainLayers; ++i) {
                    ImGui::PushID(i);
                    ImGui::Separator();
                    ImGui::Text("Layer %d%s", i,
                                i == editor_state.terrain_paint_layer ? "  (painting)" : "");

                    // Material slot.
                    ImGui::SetNextItemWidth(-70.0f);
                    ImGui::InputTextWithHint("##mat", "no material — using the texture below",
                                             terr_mat_buf[i], sizeof terr_mat_buf[i]);
                    if (ImGui::IsItemDeactivatedAfterEdit()) {
                        terrain_comp->SetLayerMaterial(i, terr_mat_buf[i]);
                        editor_state.editor_scene->MarkModified();
                    }
                    if (ImGui::BeginDragDropTarget()) {
                        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(
                                schizo::editor::AssetBrowserPanel::kPayloadMaterial)) {
                            const char* mp = static_cast<const char*>(pl->Data);
                            if (mp && mp[0]) {
                                terrain_comp->SetLayerMaterial(i, mp);
                                std::snprintf(terr_mat_buf[i], sizeof terr_mat_buf[i], "%s", mp);
                                editor_state.editor_scene->MarkModified();
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("material");
                    if (terrain_comp->HasLayerMaterial(i)) {
                        ImGui::SameLine();
                        if (ImGui::SmallButton("x##clearmat")) {
                            // Detach only. The .mat stays on disk; other layers
                            // and other objects may still be using it.
                            terrain_comp->SetLayerMaterial(i, "");
                            terr_mat_buf[i][0] = '\0';
                            editor_state.editor_scene->MarkModified();
                        }
                    }

                    // Legacy single-texture slot. Disabled while a material is
                    // assigned, because it would not be doing anything — a field
                    // that silently has no effect is worse than one that says so.
                    const bool has_mat = terrain_comp->HasLayerMaterial(i);
                    ImGui::BeginDisabled(has_mat);
                    ImGui::SetNextItemWidth(-70.0f);
                    ImGui::InputTextWithHint("##path", "albedo texture",
                                             terr_layer_buf[i], sizeof terr_layer_buf[i]);
                    if (!has_mat && ImGui::IsItemDeactivatedAfterEdit()) {
                        terrain_comp->SetLayerPath(i, terr_layer_buf[i]);
                        editor_state.editor_scene->MarkModified();
                    }
                    if (!has_mat && ImGui::BeginDragDropTarget()) {
                        if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload(
                                schizo::editor::AssetBrowserPanel::kPayloadTexture)) {
                            const char* tp = static_cast<const char*>(pl->Data);
                            if (tp && tp[0]) {
                                terrain_comp->SetLayerPath(i, tp);
                                std::snprintf(terr_layer_buf[i], sizeof terr_layer_buf[i], "%s", tp);
                                editor_state.editor_scene->MarkModified();
                            }
                        }
                        ImGui::EndDragDropTarget();
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("texture");
                    ImGui::EndDisabled();
                    if (has_mat && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        ImGui::SetTooltip("The material above supplies this layer's surface.\n"
                                          "Clear it to go back to a single texture.");

                    {
                        // Where this layer belongs by itself. Applied with the
                        // button under the layers, not while dragging: the
                        // rules REPLACE what was painted.
                        schizo::scene::TerrainLayerRule lr = terrain_comp->GetLayerRule(i);
                        bool rule_changed = false;
                        if (ImGui::TreeNode(i == 0 ? "Placed by rule (base layer: also fills the rest)##rule"
                                                   : "Placed by rule##rule")) {
                            rule_changed |= ImGui::Checkbox("Use a rule##rule", &lr.enabled);
                            ImGui::BeginDisabled(!lr.enabled);
                            rule_changed |= ImGui::DragFloatRange2("Height##rule", &lr.min_height, &lr.max_height, 0.5f,
                                                                   -1000.0f, 1000.0f, "from %.1f", "to %.1f");
                            rule_changed |= ImGui::SliderFloat("Height fade##rule", &lr.height_blend, 0.0f, 50.0f);
                            rule_changed |= ImGui::DragFloatRange2("Slope##rule", &lr.min_slope, &lr.max_slope, 0.5f,
                                                                   0.0f, 90.0f, "from %.0f deg", "to %.0f deg");
                            rule_changed |= ImGui::SliderFloat("Slope fade##rule", &lr.slope_blend, 0.0f, 30.0f);
                            rule_changed |= ImGui::SliderFloat("Break up##rule", &lr.noise, 0.0f, 1.0f);
                            rule_changed |= ImGui::SliderFloat("Patch size##rule", &lr.noise_scale, 1.0f, 100.0f);
                            rule_changed |= ImGui::SliderFloat("Weight##rule", &lr.weight, 0.0f, 4.0f);
                            ImGui::EndDisabled();
                            ImGui::TreePop();
                        }
                        if (rule_changed) {
                            terrain_comp->SetLayerRule(i, lr);
                            editor_state.editor_scene->MarkModified();
                        }
                    }

                    float t = terrain_comp->GetTiling(i);
                    ImGui::SetNextItemWidth(-70.0f);
                    if (ImGui::SliderFloat("##tiling", &t, 1.0f, 512.0f, "%.0f",
                                           ImGuiSliderFlags_Logarithmic)) {
                        terrain_comp->SetTiling(i, t);
                        editor_state.editor_scene->MarkModified();
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("tiling");
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("How many times this layer repeats across the whole\n"
                                          "terrain. Lives here, not in the material, so one rock\n"
                                          "can be reused on terrains of different sizes.");

                    // Per-layer surface. Disabled when the layer has a material
                    // asset, because an asset wins entirely -- showing live
                    // sliders that silently do nothing is worse than showing
                    // them greyed with the reason.
                    if (has_mat) {
                        ImGui::BeginDisabled();
                        float dummy_m = 0.0f, dummy_r = 0.0f;
                        ImGui::SetNextItemWidth(-70.0f);
                        ImGui::SliderFloat("##metal_d", &dummy_m, 0.0f, 1.0f, "from material");
                        ImGui::SameLine(); ImGui::TextDisabled("metallic");
                        ImGui::SetNextItemWidth(-70.0f);
                        ImGui::SliderFloat("##rough_d", &dummy_r, 0.0f, 1.0f, "from material");
                        ImGui::SameLine(); ImGui::TextDisabled("roughness");
                        ImGui::EndDisabled();
                    } else {
                        float me = terrain_comp->GetLayerMetallic(i);
                        ImGui::SetNextItemWidth(-70.0f);
                        if (ImGui::SliderFloat("##metal", &me, 0.0f, 1.0f, "%.2f")) {
                            terrain_comp->SetLayerMetallic(i, me);
                            editor_state.editor_scene->MarkModified();
                        }
                        ImGui::SameLine(); ImGui::TextDisabled("metallic");
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("0 = ordinary ground, 1 = bare metal.\n"
                                              "A metal reflects its own colour, so this is what\n"
                                              "makes terrain reflect anything at all.");

                        float ro = terrain_comp->GetLayerRoughness(i);
                        ImGui::SetNextItemWidth(-70.0f);
                        if (ImGui::SliderFloat("##rough", &ro, 0.02f, 1.0f, "%.2f")) {
                            terrain_comp->SetLayerRoughness(i, ro);
                            editor_state.editor_scene->MarkModified();
                        }
                        ImGui::SameLine(); ImGui::TextDisabled("roughness");
                        if (ImGui::IsItemHovered())
                            ImGui::SetTooltip("1 = dry and matte (the old fixed value), lower is\n"
                                              "glossier. Wet ground and polished stone live near 0.2.");

                        float ns = terrain_comp->GetLayerNormalScale(i);
                        ImGui::SetNextItemWidth(-70.0f);
                        if (ImGui::SliderFloat("##nscale", &ns, 0.0f, 4.0f, "%.2f")) {
                            terrain_comp->SetLayerNormalScale(i, ns);
                            editor_state.editor_scene->MarkModified();
                        }
                        ImGui::SameLine(); ImGui::TextDisabled("normal scale");
                    }
                    ImGui::PopID();
                }
                ImGui::Separator();
                if (ImGui::Button("Clear Painting##terrain")) {
                    terrain_comp->ResizeSplat(terrain_comp->SplatResolution());
                    editor_state.editor_scene->MarkModified();
                }
                ImGui::SameLine();
                ImGui::TextDisabled("(resets to Layer 0)");

                // ── Integrated water (Unreal-style: part of the terrain) ──
                ImGui::Separator();
                bool twater = terrain_comp->IsWaterEnabled();
                if (ImGui::Checkbox("Water##terrain", &twater)) {
                    terrain_comp->SetWaterEnabled(twater);
                    editor_state.editor_scene->MarkModified();
                }
                if (twater) {
                    ImGui::SameLine();
                    bool tphys = terrain_comp->IsWaterPhysical();
                    if (ImGui::Checkbox("Physical##terrainwater", &tphys)) {
                        terrain_comp->SetWaterPhysical(tphys);
                        editor_state.editor_scene->MarkModified();
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Physical: buoyancy + swimming in Play mode.\n"
                                          "Unchecked: visual only.");
                    float tlvl = terrain_comp->GetWaterLevel();
                    if (ImGui::SliderFloat("Water Level##terrain", &tlvl, -50.0f, 100.0f)) {
                        terrain_comp->SetWaterLevel(tlvl);
                        editor_state.editor_scene->MarkModified();
                    }
                    glm::vec3 tdc = terrain_comp->GetWaterDeepColor();
                    if (ImGui::ColorEdit3("Deep##terrainwater", &tdc.x)) {
                        terrain_comp->SetWaterDeepColor(tdc);
                        editor_state.editor_scene->MarkModified();
                    }
                    glm::vec3 tsc = terrain_comp->GetWaterShallowColor();
                    if (ImGui::ColorEdit3("Shallow##terrainwater", &tsc.x)) {
                        terrain_comp->SetWaterShallowColor(tsc);
                        editor_state.editor_scene->MarkModified();
                    }
                    float twh = terrain_comp->GetWaterWaveHeight();
                    if (ImGui::SliderFloat("Wave Height##terrainwater", &twh, 0.0f, 2.0f)) {
                        terrain_comp->SetWaterWaveHeight(twh);
                        editor_state.editor_scene->MarkModified();
                    }
                    float tws = terrain_comp->GetWaterWaveSpeed();
                    if (ImGui::SliderFloat("Wave Speed##terrainwater", &tws, 0.0f, 5.0f)) {
                        terrain_comp->SetWaterWaveSpeed(tws);
                        editor_state.editor_scene->MarkModified();
                    }
                    float twsc = terrain_comp->GetWaterWaveScale();
                    if (ImGui::SliderFloat("Wave Length##terrainwater", &twsc, 0.5f, 100.0f)) {
                        terrain_comp->SetWaterWaveScale(twsc);
                        editor_state.editor_scene->MarkModified();
                    }
                    float tcl = terrain_comp->GetWaterClarity();
                    if (ImGui::SliderFloat("Clarity (m)##terrainwater", &tcl, 0.05f, 20.0f)) {
                        terrain_comp->SetWaterClarity(tcl);
                        editor_state.editor_scene->MarkModified();
                    }
                    float trf = terrain_comp->GetWaterReflectivity();
                    if (ImGui::SliderFloat("Reflectivity##terrainwater", &trf, 0.0f, 1.0f)) {
                        terrain_comp->SetWaterReflectivity(trf);
                        editor_state.editor_scene->MarkModified();
                    }
                    bool thz = terrain_comp->IsWaterToHorizon();
                    if (ImGui::Checkbox("Sea to the horizon##terrainwater", &thz)) {
                        terrain_comp->SetWaterToHorizon(thz);
                        editor_state.editor_scene->MarkModified();
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("The sea goes on past the terrain's edge as far as the eye can see\n(an island in an ocean); off, it stops at the terrain's square.");
                }
                ImGui::TreePop();
            }
        }

        // ── Script Component (Stage 12: custom scripts) ────────────────
        ImGui::Separator();
        auto script_comp = selected_entity->GetComponent<schizo::scene::ScriptComponent>();
        if (script_comp) {
            if (ImGui::TreeNodeEx("Script", ImGuiTreeNodeFlags_DefaultOpen)) {
                // Path field — synced per selected entity, committed on defocus.
                static uint32_t scr_synced_id = 0xFFFFFFFFu;
                static char     scr_path_buf[260];
                if (scr_synced_id != selected_entity->GetId()) {
                    std::snprintf(scr_path_buf, sizeof scr_path_buf, "%s",
                                  script_comp->GetScriptPath().c_str());
                    scr_synced_id = selected_entity->GetId();
                }
                ImGui::InputText("Script File##script", scr_path_buf, sizeof scr_path_buf);
                if (ImGui::IsItemDeactivatedAfterEdit()) {
                    script_comp->SetScriptPath(scr_path_buf);
                    editor_state.script_system.force_reload(selected_entity->GetId());
                    editor_state.editor_scene->MarkModified();
                }
                // Drag a script file from the Asset Browser onto the field.
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("SCRIPT_ASSET")) {
                        const char* sp = static_cast<const char*>(pl->Data);
                        if (sp && sp[0]) {
                            script_comp->SetScriptPath(sp);
                            std::snprintf(scr_path_buf, sizeof scr_path_buf, "%s", sp);
                            editor_state.script_system.force_reload(selected_entity->GetId());
                            editor_state.editor_scene->MarkModified();
                        }
                    }
                    ImGui::EndDragDropTarget();
                }
                {
                    // A logic graph is edited in the engine, so the way into
                    // its editor is here, next to the file it names.
                    const std::string sp_now = script_comp->GetScriptPath();
                    const bool is_graph = sp_now.size() > 7 && sp_now.compare(sp_now.size() - 7, 7, ".lgraph") == 0;
                    if (is_graph) {
                        if (ImGui::Button("Edit Graph##script"))
                            schizo::editor::open_logic_script(sp_now, &editor_state.show_logic_script);
                    } else if (sp_now.empty()) {
                        if (ImGui::Button("New Logic Graph##script")) {
                            // assets/scripts/<object name>.lgraph, numbered if taken.
                            namespace fs = std::filesystem;
                            std::string stem;
                            for (char c : selected_entity->GetName())
                                stem += (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') ? c : '_';
                            if (stem.empty()) stem = "logic";
                            std::error_code fec;
                            fs::create_directories("assets/scripts", fec);
                            std::string made = "assets/scripts/" + stem + ".lgraph";
                            for (int n = 2; fs::exists(made, fec) && n < 1000; ++n)
                                made = "assets/scripts/" + stem + "_" + std::to_string(n) + ".lgraph";
                            std::ofstream nf(made, std::ios::binary | std::ios::trunc);
                            if (nf) {
                                nf << schizo::editor::new_logic_script_text(stem);
                                nf.close();
                                script_comp->SetScriptPath(made);
                                std::snprintf(scr_path_buf, sizeof scr_path_buf, "%s", made.c_str());
                                editor_state.script_system.force_reload(selected_entity->GetId());
                                editor_state.editor_scene->MarkModified();
                                schizo::editor::open_logic_script(made, &editor_state.show_logic_script);
                            } else {
                                editor_state.set_status("Could not create " + made);
                            }
                        }
                        ImGui::SameLine();
                        ImGui::TextDisabled("a visual script, no code");
                    }
                }
                ImGui::TextDisabled(".lgraph = Logic Graph (visual), .py = Python,\n"
                                    ".cpp = C++ (g++), .cs = C# (.NET)");

                bool s_enabled = script_comp->IsEnabled();
                if (ImGui::Checkbox("Enabled##script", &s_enabled)) {
                    script_comp->SetEnabled(s_enabled);
                    editor_state.editor_scene->MarkModified();
                }
                ImGui::SameLine();
                if (ImGui::Button("Reload##script")) {
                    editor_state.script_system.force_reload(selected_entity->GetId());
                    script_comp->SetStatus("");
                }

                // Runtime status from the ScriptSystem (errors in red).
                const std::string& st = script_comp->GetStatus();
                if (!st.empty()) {
                    const bool ok = (st == "running");
                    ImGui::TextColored(ok ? ImVec4(0.4f, 0.9f, 0.4f, 1.0f)
                                          : ImVec4(0.95f, 0.4f, 0.35f, 1.0f),
                                       "%s", st.c_str());
                } else {
                    ImGui::TextDisabled("(runs in Play mode; edits hot-reload live)");
                }

                // ── Public fields ──────────────────────────────────────────
                // Auto-discovered from module-level variables (e.g. `speed = 5.0`
                // in a .py) AND `# @param name type default` comments. Edited
                // here; the values are pushed into the running Python script's
                // globals on start (and readable in any language via
                // engine.get_param_*). Always shown so there's feedback even when
                // there are no fields. Widgets commit on change (re-seeded from
                // the stored override each frame — same pattern as the Sky HDR).
                ImGui::SeparatorText("Fields");
                {
                    namespace fs = std::filesystem;
                    const std::string spath = script_comp->GetScriptPath();
                    std::error_code pec;
                    const bool file_ok = !spath.empty() && fs::exists(spath, pec);
                    std::vector<schizo::editor::ScriptParam> params;
                    if (file_ok) params = schizo::editor::scan_script_params(spath);

                    if (spath.empty()) {
                        ImGui::TextDisabled("Assign a script file to expose its fields.");
                    } else if (!file_ok) {
                        ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.35f, 1.0f),
                                           "Script not found (relative to project):\n  %s", spath.c_str());
                    } else if (params.empty()) {
                        if (spath.size() > 7 && spath.compare(spath.size() - 7, 7, ".lgraph") == 0)
                            ImGui::TextDisabled("No fields. In the graph editor, tick\n"
                                                "\"show in Inspector\" on a variable.");
                        else
                            ImGui::TextDisabled("No public fields. Add a top-level variable\n"
                                                "(e.g.  speed = 5.0 ), or  # @param name type default.");
                    } else {
                        for (const auto& pr : params) {
                            const std::string* ov = script_comp->FindParam(pr.name);
                            const std::string cur = ov ? *ov : pr.def;
                            const std::string label =
                                (pr.label.empty() ? pr.name : pr.label) + "##fld_" + pr.name;
                            if (pr.type == "float") {
                                float v = std::strtof(cur.c_str(), nullptr);
                                if (ImGui::DragFloat(label.c_str(), &v, 0.1f)) {
                                    script_comp->SetParam(pr.name, gws::assets::float_text(v));
                                    editor_state.editor_scene->MarkModified();
                                }
                            } else if (pr.type == "int") {
                                int v = std::atoi(cur.c_str());
                                if (ImGui::DragInt(label.c_str(), &v)) {
                                    script_comp->SetParam(pr.name, std::to_string(v));
                                    editor_state.editor_scene->MarkModified();
                                }
                            } else if (pr.type == "bool") {
                                bool v = (cur == "1" || cur == "true" || cur == "True");
                                if (ImGui::Checkbox(label.c_str(), &v)) {
                                    script_comp->SetParam(pr.name, v ? "1" : "0");
                                    editor_state.editor_scene->MarkModified();
                                }
                            } else if (pr.type == "vec2" || pr.type == "vec3" || pr.type == "vec4" ||
                                       pr.type == "color") {
                                // A logic graph's vector variables. Stored as
                                // the graph format's own literal ("1,2,3").
                                namespace vs = schizo::vs;
                                const vs::Type vt = pr.type == "vec2" ? vs::kVec2 : pr.type == "vec3" ? vs::kVec3
                                                  : pr.type == "vec4" ? vs::kVec4 : vs::kColor;
                                vs::Value val;
                                if (!vs::parse_literal(vt, cur, val)) val = vs::Value::default_of(vt);
                                bool ch = false;
                                if (pr.type == "vec2")      ch = ImGui::DragFloat2(label.c_str(), val.u.v, 0.05f);
                                else if (pr.type == "vec3") ch = ImGui::DragFloat3(label.c_str(), val.u.v, 0.05f);
                                else if (pr.type == "vec4") ch = ImGui::DragFloat4(label.c_str(), val.u.v, 0.05f);
                                else                        ch = ImGui::ColorEdit4(label.c_str(), val.u.v);
                                if (ch) {
                                    script_comp->SetParam(pr.name, vs::literal_text(val));
                                    editor_state.editor_scene->MarkModified();
                                }
                            } else if (pr.type == "enum") {
                                // A logic graph's enum variable: one of its choices,
                                // stored as the choice's index.
                                int v = std::atoi(cur.c_str());
                                const int n = static_cast<int>(pr.options.size());
                                const char* shown = v >= 0 && v < n ? pr.options[static_cast<size_t>(v)].c_str() : "?";
                                if (ImGui::BeginCombo(label.c_str(), shown)) {
                                    for (int k = 0; k < n; ++k)
                                        if (ImGui::Selectable(pr.options[static_cast<size_t>(k)].c_str(), k == v)) {
                                            script_comp->SetParam(pr.name, std::to_string(k));
                                            editor_state.editor_scene->MarkModified();
                                        }
                                    ImGui::EndCombo();
                                }
                            } else if (pr.type == "entity") {
                                // A reference to another object, kept by NAME so
                                // it survives save and load. Type it, or drag the
                                // object here from the Hierarchy.
                                char b[256]; std::snprintf(b, sizeof b, "%s", cur.c_str());
                                if (ImGui::InputTextWithHint(label.c_str(), "object name (or drag one here)", b, sizeof b)) {
                                    script_comp->SetParam(pr.name, b);
                                    editor_state.editor_scene->MarkModified();
                                }
                                if (ImGui::BeginDragDropTarget()) {
                                    if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("ENTITY_NODE")) {
                                        const uint32_t dropped = *static_cast<const uint32_t*>(pl->Data);
                                        if (auto de = editor_state.editor_scene->GetScene()->GetEntityById(dropped)) {
                                            script_comp->SetParam(pr.name, de->GetName());
                                            editor_state.editor_scene->MarkModified();
                                        }
                                    }
                                    ImGui::EndDragDropTarget();
                                }
                            } else {  // string
                                char b[256]; std::snprintf(b, sizeof b, "%s", cur.c_str());
                                if (ImGui::InputText(label.c_str(), b, sizeof b)) {
                                    script_comp->SetParam(pr.name, b);
                                    editor_state.editor_scene->MarkModified();
                                }
                            }
                        }
                        if (ImGui::SmallButton("Reset to defaults##scriptfields")) {
                            script_comp->ClearParams();
                            editor_state.editor_scene->MarkModified();
                        }
                    }
                }
                ImGui::TreePop();
            }
        }

        // ── Water Component ─────────────────────────────────────────────
        ImGui::Separator();
        auto water_comp = selected_entity->GetComponent<schizo::scene::WaterComponent>();
        if (water_comp) {
            if (ImGui::TreeNodeEx("Water", ImGuiTreeNodeFlags_DefaultOpen)) {
                if (water_comp->IsRiver()) {
                    float len = 0.0f;
                    const auto& wpath = water_comp->GetPath();
                    for (size_t i = 1; i < wpath.size(); ++i)
                        len += glm::length(glm::vec2(wpath[i].x - wpath[i - 1].x, wpath[i].y - wpath[i - 1].y));
                    ImGui::Text("River: %zu points, %.0f m long, falls %.1f m", wpath.size(), len,
                                wpath.front().z - wpath.back().z);
                    ImGui::TextDisabled("One surface along its path; Wave Speed is how fast it flows");
                    ImGui::TextDisabled("Drag the round handles in the viewport to move it");
                    ImGui::Checkbox("Cut the bed where it moves##water", &editor_state.river_carve_on_edit);
                    const int hp = editor_state.river_edit_point;
                    if (hp >= 0 && hp < static_cast<int>(wpath.size())) {
                        float wdt = wpath[static_cast<size_t>(hp)].w * 2.0f;
                        if (ImGui::DragFloat("Width at handle (m)##water", &wdt, 0.1f, 0.5f, 60.0f, "%.1f")) {
                            // Around the handle, fading out over the same reach as a drag.
                            std::vector<glm::vec4> np = wpath;
                            const float f = (wdt * 0.5f) / std::max(np[static_cast<size_t>(hp)].w, 0.05f);
                            float s_c = 0.0f, s = 0.0f;
                            std::vector<float> al(np.size(), 0.0f);
                            for (size_t i = 1; i < np.size(); ++i)
                                al[i] = al[i - 1] + glm::length(glm::vec2(np[i].x - np[i - 1].x, np[i].y - np[i - 1].y));
                            s_c = al[static_cast<size_t>(hp)];
                            const float reach = std::max(18.0f, wdt * 4.0f);
                            for (size_t i = 0; i < np.size(); ++i) {
                                s = std::abs(al[i] - s_c) / reach;
                                if (s >= 1.0f) continue;
                                const float k = (1.0f - s * s) * (1.0f - s * s);
                                np[i].w *= 1.0f + (f - 1.0f) * k;
                            }
                            water_comp->SetPath(std::move(np));
                            editor_state.editor_scene->MarkModified();
                        }
                    }
                    // Path edits (W4.2): each one undo step.
                    namespace swn = schizo::scene::water;
                    auto rscene = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr;
                    const uint32_t rid = selected_entity->GetId();
                    if (rscene && FindEntityById(rscene, rid)) {
                        ImGui::TextDisabled("Shift+click the ground: the river goes on to there");
                        auto set_path = [rscene, &editor_state](uint32_t id, const std::vector<glm::vec4>& p) {
                            if (auto e = FindEntityById(rscene, id))
                                if (auto w = e->GetComponent<schizo::scene::WaterComponent>()) w->SetPath(p);
                            editor_state.editor_scene->MarkModified();
                        };
                        if (ImGui::Button("Flip direction##water")) {
                            float drop = 0.0f;
                            const std::vector<glm::vec4> before = wpath, after = swn::flip_river(wpath, &drop);
                            set_path(rid, after);
                            editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                                [set_path, rid, after] { set_path(rid, after); }, [set_path, rid, before] { set_path(rid, before); },
                                "Flip a river"));
                            char msg[160];
                            std::snprintf(msg, sizeof msg, drop < 0.05f && before.front().z - before.back().z > 0.5f
                                                               ? "Flipped: it now runs uphill, so it stands level at %.1f m"
                                                               : "Flipped: it falls %.1f m the other way",
                                          drop < 0.05f ? after.back().z : drop);
                            editor_state.set_status(msg);
                        }
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The water runs the other way (it never runs uphill:\non a slope it stands level at its lowest point)");
                        ImGui::SameLine();
                        const bool can_split = hp > 0 && hp + 1 < static_cast<int>(wpath.size());
                        ImGui::BeginDisabled(!can_split);
                        if (ImGui::Button("Split at handle##water")) {
                            auto parts = swn::split_river(wpath, static_cast<size_t>(hp));
                            const std::vector<glm::vec4> before = wpath;
                            WaterSnapshot second = SnapshotWater(*selected_entity);
                            second.water->SetPath(parts.second);
                            const auto par = selected_entity->GetParent();
                            second.name = par ? par->GetName() + " water " + std::to_string(par->GetChildren().size() + 1)
                                              : selected_entity->GetName() + " 2";
                            auto made = std::make_shared<uint32_t>(0);
                            auto first = parts.first;
                            auto redo = [rscene, set_path, rid, first, second, made, &editor_state] {
                                set_path(rid, first);
                                *made = RestoreWater(rscene, second);
                                editor_state.editor_scene->MarkModified();
                            };
                            auto undo = [rscene, set_path, rid, before, made, &editor_state] {
                                if (auto e = *made ? FindEntityById(rscene, *made) : nullptr) rscene->RemoveEntity(e);
                                *made = 0;
                                set_path(rid, before);
                            };
                            redo();
                            editor_state.undo_redo_manager.PushExecuted(
                                std::make_unique<schizo::editor::FunctionCommand>(redo, undo, "Split a river"));
                            editor_state.river_edit_point = -1;
                            editor_state.set_status("Split in two: " + second.name + " runs on from the handle");
                        }
                        ImGui::EndDisabled();
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                            ImGui::SetTooltip(can_split ? "Two rivers, cut at the chosen handle" : "Click a handle in the viewport first (not an end)");
                        // Merge: this one ends where another starts, or the other way round.
                        const glm::vec3 mypos = selected_entity->GetTransform()->GetWorldPosition();
                        for (const auto& oe : rscene->EntitiesWithAny<schizo::scene::WaterComponent>()) {
                            auto owc = oe ? oe->GetComponent<schizo::scene::WaterComponent>() : nullptr;
                            if (!owc || !owc->IsRiver() || oe->GetId() == rid || !oe->IsActiveInHierarchy()) continue;
                            const glm::vec3 d = oe->GetTransform()->GetWorldPosition() - mypos;
                            std::vector<glm::vec4> other;   // in this river's coordinates
                            for (const glm::vec4& q : owc->GetPath()) other.push_back(q + glm::vec4(d.x, d.z, d.y, 0.0f));
                            const bool into = swn::runs_into_start(wpath, other), from = swn::runs_into_start(other, wpath);
                            if (!into && !from) continue;
                            const std::string label = "Merge with " + oe->GetName() + "##merge" + std::to_string(oe->GetId());
                            if (ImGui::Button(label.c_str())) {
                                const std::vector<glm::vec4> before = wpath;
                                const std::vector<glm::vec4> after = into ? swn::merge_rivers(wpath, other) : swn::merge_rivers(other, wpath);
                                const WaterSnapshot gone = SnapshotWater(*oe);
                                auto gone_id = std::make_shared<uint32_t>(oe->GetId());
                                auto redo = [rscene, set_path, rid, after, gone_id, &editor_state] {
                                    if (auto e = FindEntityById(rscene, *gone_id)) rscene->RemoveEntity(e);
                                    set_path(rid, after);
                                    editor_state.editor_scene->MarkModified();
                                };
                                auto undo = [rscene, set_path, rid, before, gone, gone_id] {
                                    *gone_id = RestoreWater(rscene, gone);
                                    set_path(rid, before);
                                };
                                redo();
                                editor_state.undo_redo_manager.PushExecuted(
                                    std::make_unique<schizo::editor::FunctionCommand>(redo, undo, "Merge two rivers"));
                                editor_state.set_status("Merged: " + gone.name + " is now part of " + selected_entity->GetName());
                                break;   // the scene's list changed
                            }
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip(into ? "This river runs on into it: one river" : "It runs on into this river: one river");
                        }
                    }
                } else {
                    ImGui::TextDisabled("Entity Y position = water level");
                    // A lake's level (W4.3): the basin re-fills from where it was
                    // filled -- higher spreads it over the land, lower shrinks it.
                    auto lscene = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr;
                    const uint32_t lid = selected_entity->GetId();
                    if (lscene && FindEntityById(lscene, lid) && water_comp->HasMask()) {
                        // The terrain under it, and (lakes from before 0.9.30) its deepest water as the seed.
                        const glm::vec3 lp = selected_entity->GetTransform()->GetWorldPosition();
                        std::shared_ptr<schizo::scene::Entity> lte;
                        for (const auto& te : lscene->EntitiesWithAny<schizo::scene::TerrainComponent>()) {
                            if (!te || !te->IsActiveInHierarchy()) continue;
                            const glm::vec3 tb = te->GetTransform()->GetWorldPosition();
                            const float th = te->GetComponent<schizo::scene::TerrainComponent>()->GetSize() * 0.5f;
                            if (std::abs(lp.x - tb.x) <= th && std::abs(lp.z - tb.z) <= th) { lte = te; break; }
                        }
                        auto ltc = lte ? lte->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                        if (ltc) {
                            const glm::vec3 tb = lte->GetTransform()->GetWorldPosition();
                            float lv = lp.y;
                            ImGui::SetNextItemWidth(160.0f);
                            const bool moved = ImGui::DragFloat("Level (m)##lake", &lv, 0.02f, -1000.0f, 10000.0f, "%.2f");
                            static float s_before = 0.0f;
                            if (ImGui::IsItemActivated()) {
                                s_before = lp.y;
                                if (!water_comp->HasSeed()) {
                                    const glm::vec2 sz = water_comp->GetSize();
                                    const int nx = water_comp->GetMaskNx(), nz = water_comp->GetMaskNz();
                                    float low = 1e30f;
                                    glm::vec2 seed(lp.x, lp.z);
                                    for (int z = 0; z < nz; ++z)
                                        for (int x = 0; x < nx; ++x) {
                                            if (!water_comp->GetMask()[static_cast<size_t>(z) * nx + x]) continue;
                                            const float wx = lp.x - sz.x * 0.5f + (x + 0.5f) * sz.x / nx;
                                            const float wz = lp.z - sz.y * 0.5f + (z + 0.5f) * sz.y / nz;
                                            const float g = ltc->SampleHeightLocal(wx - tb.x, wz - tb.z);
                                            if (g < low) { low = g; seed = glm::vec2(wx, wz); }
                                        }
                                    water_comp->SetSeed(seed);
                                }
                            }
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip("Its surface: the hollow it fills re-fills to the new level");
                            const uint32_t ltid = lte->GetId();
                            auto set_level = [lscene, lid, ltid, &editor_state](float level, bool* spilled) {
                                auto te = FindEntityById(lscene, ltid);
                                auto t2 = te ? te->GetComponent<schizo::scene::TerrainComponent>() : nullptr;
                                auto we = FindEntityById(lscene, lid);
                                auto w2 = we ? we->GetComponent<schizo::scene::WaterComponent>() : nullptr;
                                if (!t2 || !w2 || !w2->HasSeed()) return false;
                                const glm::vec3 b = te->GetTransform()->GetWorldPosition();
                                const glm::vec2 sd = w2->GetSeed();
                                const auto lk = schizo::scene::lake_at(*t2, sd.x - b.x, sd.y - b.z, level - b.y, spilled, 400000);
                                if (lk.cells < 8 || !ApplyLakeShape(*we, *t2, b, lk)) return false;
                                editor_state.editor_scene->MarkModified();
                                return true;
                            };
                            static bool s_spilled = false;
                            if (moved && !set_level(lv, &s_spilled)) s_spilled = false;
                            if (ImGui::IsItemDeactivatedAfterEdit()) {
                                const float from = s_before, to = selected_entity->GetTransform()->GetWorldPosition().y;
                                if (from != to)
                                    editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                                        [set_level, to] { set_level(to, nullptr); }, [set_level, from] { set_level(from, nullptr); },
                                        "Change a lake's level"));
                            }
                            ImGui::SameLine();
                            ImGui::TextDisabled(s_spilled ? "(spills: reaches the edge)" : "");
                        }
                    }
                }
                bool wphys = water_comp->IsPhysical();
                if (ImGui::Checkbox("Physical##water", &wphys)) {
                    water_comp->SetPhysical(wphys);
                    editor_state.editor_scene->MarkModified();
                }
                ImGui::SameLine();
                ImGui::TextDisabled(wphys ? "(buoyancy + swimming in Play)"
                                          : "(visual only)");
                glm::vec2 wsz = water_comp->GetSize();
                if (!water_comp->IsRiver() && ImGui::DragFloat2("Size (m)##water", &wsz.x, 1.0f, 1.0f, 4000.0f)) {
                    water_comp->SetSize(wsz); editor_state.editor_scene->MarkModified();
                }
                // Look presets, and a river taking the look of what it runs into (W4.4).
                {
                    auto pscene = editor_state.editor_scene ? editor_state.editor_scene->GetScene() : nullptr;
                    const uint32_t pid = selected_entity->GetId();
                    auto apply_look = [pscene, pid, &editor_state](const schizo::scene::WaterComponent& look) {
                        if (auto e = FindEntityById(pscene, pid))
                            if (auto w = e->GetComponent<schizo::scene::WaterComponent>()) CopyWaterLookOnly(look, *w);
                        editor_state.editor_scene->MarkModified();
                    };
                    auto push_look = [&](const std::shared_ptr<schizo::scene::WaterComponent>& after, const char* what) {
                        auto before = std::make_shared<schizo::scene::WaterComponent>();
                        CopyWaterLookOnly(*water_comp, *before);
                        apply_look(*after);
                        editor_state.undo_redo_manager.PushExecuted(std::make_unique<schizo::editor::FunctionCommand>(
                            [apply_look, after] { apply_look(*after); }, [apply_look, before] { apply_look(*before); }, what));
                    };
                    ImGui::SetNextItemWidth(150.0f);
                    if (pscene && FindEntityById(pscene, pid) && ImGui::BeginCombo("##waterpreset", "Look like...")) {
                        for (const WaterPreset& wp : kWaterPresets)
                            if (ImGui::Selectable(wp.name)) {
                                auto after = std::make_shared<schizo::scene::WaterComponent>();
                                after->SetDeepColor(wp.deep);
                                after->SetShallowColor(wp.shallow);
                                after->SetWaveHeight(wp.height);
                                after->SetWaveSpeed(water_comp->IsRiver() ? wp.speed : water_comp->GetWaveSpeed());
                                after->SetWaveScale(wp.length);
                                after->SetClarity(wp.clarity);
                                after->SetReflectivity(wp.reflect);
                                push_look(after, "Water look preset");
                                editor_state.set_status(std::string("Looks like: ") + wp.name);
                            }
                        ImGui::EndCombo();
                    }
                    if (water_comp->IsRiver() && pscene && FindEntityById(pscene, pid)) {
                        // What its end runs into: the still water or river there.
                        const glm::vec3 rp = selected_entity->GetTransform()->GetWorldPosition();
                        const glm::vec4 e = water_comp->GetPath().back();
                        const SnapWater sw = CollectSnapWater(pscene, pid);
                        const auto sh = schizo::scene::water::snap_to_water(sw.set, sw.rivers, glm::vec2(rp.x + e.x, rp.z + e.y),
                                                                            std::max(1.0f, e.w), 0.0f, 0.5f);
                        // The look of the water behind it: an entity's, or a terrain's sea.
                        std::shared_ptr<schizo::scene::WaterComponent> target;
                        if (sh.hit) {
                            const size_t k = static_cast<size_t>(sh.still >= 0 ? sh.still : sh.river);
                            const uint32_t tid = sh.still >= 0 ? sw.still_ids[k] : sw.river_ids[k];
                            const uint32_t sea = sh.still >= 0 ? sw.still_terrain[k] : 0;
                            if (auto te = tid ? FindEntityById(pscene, tid) : nullptr) {
                                target = std::make_shared<schizo::scene::WaterComponent>();
                                CopyWaterLookOnly(*te->GetComponent<schizo::scene::WaterComponent>(), *target);
                            } else if (auto se = sea ? FindEntityById(pscene, sea) : nullptr) {
                                const auto st = se->GetComponent<schizo::scene::TerrainComponent>();
                                target = std::make_shared<schizo::scene::WaterComponent>();
                                target->SetDeepColor(st->GetWaterDeepColor());
                                target->SetShallowColor(st->GetWaterShallowColor());
                                target->SetWaveScale(st->GetWaterWaveScale());
                                target->SetClarity(st->GetWaterClarity());
                                target->SetReflectivity(st->GetWaterReflectivity());
                            }
                        }
                        ImGui::SameLine();
                        ImGui::BeginDisabled(!target);
                        if (ImGui::Button("Match what it joins##water") && target) {
                            auto after = std::make_shared<schizo::scene::WaterComponent>();
                            CopyWaterLookOnly(*target, *after);
                            after->SetWaveSpeed(water_comp->GetWaveSpeed());   // its own flow
                            after->SetWaveHeight(water_comp->GetWaveHeight());
                            push_look(after, "Match the water a river joins");
                            editor_state.set_status("Looks like " + sw.name(sh) + " now");
                        }
                        ImGui::EndDisabled();
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                            ImGui::SetTooltip(target ? ("Colours and clarity of " + sw.name(sh) + ", its own flow kept").c_str()
                                                     : "Its end is not in other water");
                    }
                }
                glm::vec3 dc = water_comp->GetDeepColor();
                if (ImGui::ColorEdit3("Deep Color##water", &dc.x)) {
                    water_comp->SetDeepColor(dc); editor_state.editor_scene->MarkModified();
                }
                glm::vec3 shc = water_comp->GetShallowColor();
                if (ImGui::ColorEdit3("Shallow Color##water", &shc.x)) {
                    water_comp->SetShallowColor(shc); editor_state.editor_scene->MarkModified();
                }
                float wh = water_comp->GetWaveHeight();
                if (ImGui::SliderFloat("Wave Height##water", &wh, 0.0f, 2.0f)) {
                    water_comp->SetWaveHeight(wh); editor_state.editor_scene->MarkModified();
                }
                float ws = water_comp->GetWaveSpeed();
                if (ImGui::SliderFloat("Wave Speed##water", &ws, 0.0f, 5.0f)) {
                    water_comp->SetWaveSpeed(ws); editor_state.editor_scene->MarkModified();
                }
                float wsc = water_comp->GetWaveScale();
                if (ImGui::SliderFloat("Wave Length##water", &wsc, 0.5f, 100.0f)) {
                    water_comp->SetWaveScale(wsc); editor_state.editor_scene->MarkModified();
                }
                float cl = water_comp->GetClarity();
                if (ImGui::SliderFloat("Clarity (m)##water", &cl, 0.05f, 20.0f)) {
                    water_comp->SetClarity(cl); editor_state.editor_scene->MarkModified();
                }
                float rf = water_comp->GetReflectivity();
                if (ImGui::SliderFloat("Reflectivity##water", &rf, 0.0f, 1.0f)) {
                    water_comp->SetReflectivity(rf); editor_state.editor_scene->MarkModified();
                }
                if (water_comp->IsRiver()) {
                    int bed = water_comp->GetRiverBed();
                    if (ImGui::Combo("Bed shape##water", &bed, kRiverBedItems)) {
                        water_comp->SetRiverBed(bed); editor_state.editor_scene->MarkModified();
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("The shape of the bed across the river (W6.3), used wherever its bed\n"
                                          "is cut from now on: dragging its handles, extending it.");
                }
                if (!water_comp->IsRiver()) {
                    int pr = water_comp->GetPriority();
                    if (ImGui::SliderInt("Priority##water", &pr, -10, 10)) {
                        water_comp->SetPriority(pr); editor_state.editor_scene->MarkModified();
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("Where this water overlaps other still water (a lake, the sea),\n"
                                          "the higher priority is the water there. Equal: the higher surface.");
                }
                ImGui::TreePop();
            }
        }

        // ── Fog Volume (0.9.3) ───────────────────────────────────────────
        if (auto fog_comp = selected_entity->GetComponent<schizo::scene::FogVolumeComponent>()) {
            ImGui::Separator();
            if (ImGui::TreeNodeEx("Fog Volume", ImGuiTreeNodeFlags_DefaultOpen)) {
                using FogShape = schizo::scene::FogVolumeComponent::Shape;
                if (!editor_state.froxel_fog_allowed)
                    ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f),
                                       "Volumetric fog is off in this quality (Post-Processing).");
                int shape = static_cast<int>(fog_comp->GetShape());
                if (ImGui::Combo("Shape##fogvol", &shape, "Box\0Sphere\0")) {
                    fog_comp->SetShape(static_cast<FogShape>(shape)); editor_state.editor_scene->MarkModified();
                }
                glm::vec3 sz = fog_comp->GetSize();
                if (ImGui::DragFloat3(shape == 1 ? "Diameter##fogvol" : "Size##fogvol", &sz.x, 0.05f, 0.05f, 1000.0f, "%.2f")) {
                    fog_comp->SetSize(sz); editor_state.editor_scene->MarkModified();
                }
                float dens = fog_comp->GetDensity();
                if (ImGui::SliderFloat("Density##fogvol", &dens, 0.0f, 2.0f, "%.3f", ImGuiSliderFlags_Logarithmic)) {
                    fog_comp->SetDensity(dens); editor_state.editor_scene->MarkModified();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Extinction per metre: 0.05 a haze, 0.3 a mist, 1+ thick smoke");
                glm::vec3 col = fog_comp->GetColor();
                if (ImGui::ColorEdit3("Colour##fogvol", &col.x)) {
                    fog_comp->SetColor(col); editor_state.editor_scene->MarkModified();
                }
                glm::vec3 glow = fog_comp->GetGlow();
                if (ImGui::ColorEdit3("Glow##fogvol", &glow.x, ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float)) {
                    fog_comp->SetGlow(glow); editor_state.editor_scene->MarkModified();
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Light of its own (black: none). Values above 1 glow brighter.");
                float edge = fog_comp->GetEdge();
                if (ImGui::SliderFloat("Soft edge##fogvol", &edge, 0.0f, 1.0f)) {
                    fog_comp->SetEdge(edge); editor_state.editor_scene->MarkModified();
                }
                if (ImGui::Button("Remove Fog Volume##fogvol")) {
                    selected_entity->RemoveComponent(fog_comp);
                    editor_state.editor_scene->MarkModified();
                }
                ImGui::TreePop();
            }
        }

        if (auto dry_comp = selected_entity->GetComponent<schizo::scene::DryVolumeComponent>()) {
            ImGui::Separator();
            if (ImGui::TreeNodeEx("Dry Volume", ImGuiTreeNodeFlags_DefaultOpen)) {
                using DryShape = schizo::scene::DryVolumeComponent::Shape;
                ImGui::TextDisabled("Water stays out of it: no surface drawn inside,\nno swimming or floating inside in Play.");
                int shape = static_cast<int>(dry_comp->GetShape());
                if (ImGui::Combo("Shape##dryvol", &shape, "Box\0Ellipsoid\0")) {
                    dry_comp->SetShape(static_cast<DryShape>(shape)); editor_state.editor_scene->MarkModified();
                }
                glm::vec3 sz = dry_comp->GetSize();
                if (ImGui::DragFloat3(shape == 1 ? "Diameter##dryvol" : "Size##dryvol", &sz.x, 0.05f, 0.05f, 1000.0f, "%.2f")) {
                    dry_comp->SetSize(sz); editor_state.editor_scene->MarkModified();
                }
                if (ImGui::Button("Remove Dry Volume##dryvol")) {
                    selected_entity->RemoveComponent(dry_comp);
                    editor_state.editor_scene->MarkModified();
                }
                ImGui::TreePop();
            }
        }

        // Light Component Properties
        ImGui::Separator();
        auto light_comp = selected_entity->GetComponent<schizo::scene::LightComponent>();
        if (light_comp) {
            if (ImGui::TreeNode("Light")) {
                // Light type display
                const char* light_type_str;
                switch (light_comp->GetType()) {
                    case schizo::scene::LightType::Directional: light_type_str = "Directional (Sun)"; break;
                    case schizo::scene::LightType::Point:       light_type_str = "Point Light";       break;
                    case schizo::scene::LightType::Spot:        light_type_str = "Spot Light";        break;
                    case schizo::scene::LightType::Area:        light_type_str = "Area Light (rect)"; break;
                    default:                                    light_type_str = "Light";             break;
                }
                ImGui::Text("Type: %s", light_type_str);

                // Enable/Disable
                bool enabled = light_comp->IsEnabled();
                if (ImGui::Checkbox("Enabled##light", &enabled)) {
                    light_comp->SetEnabled(enabled);
                    editor_state.editor_scene->MarkModified();
                }

                    ImGui::Separator();
                    ImGui::Text("Color & Intensity");

                    // Color picker
                    glm::vec3 color = light_comp->GetColor();
                    float color_arr[3] = {color.r, color.g, color.b};
                    if (ImGui::ColorEdit3("Color##light", color_arr)) {
                        light_comp->SetColor(color_arr[0], color_arr[1], color_arr[2]);
                        editor_state.editor_scene->MarkModified();
                    }

                    // Intensity
                    float intensity = light_comp->GetIntensity();
                    if (ImGui::SliderFloat("Intensity##light", &intensity, 0.0f, 5.0f)) {
                        light_comp->SetIntensity(intensity);
                        editor_state.editor_scene->MarkModified();
                    }

                    // Temperature
                    float temperature = light_comp->GetTemperature();
                    if (ImGui::SliderFloat("Temperature (K)##light", &temperature, 1000.0f, 10000.0f)) {
                        light_comp->SetTemperature(temperature);
                        editor_state.editor_scene->MarkModified();
                    }
                    ImGui::SameLine();
                    ImGui::TextDisabled("(?)");
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("Color temperature in Kelvin\n1000K=Fire | 3000K=Warm | 6500K=Daylight | 9000K=Cool");
                    }

                    // Light-specific properties
                    if (light_comp->GetType() != schizo::scene::LightType::Directional) {
                        ImGui::Separator();
                        ImGui::Text("Range");

                        float range = light_comp->GetRange();
                        if (ImGui::SliderFloat("Range##light", &range, 0.1f, 100.0f)) {
                            light_comp->SetRange(range);
                            editor_state.editor_scene->MarkModified();
                        }
                    }

                    if (light_comp->GetType() == schizo::scene::LightType::Spot) {
                        ImGui::Separator();
                        ImGui::Text("Spot Light");

                        glm::vec2 angles = light_comp->GetSpotAngles();
                        if (ImGui::SliderFloat("Inner Angle##spot", &angles.x, 0.0f, 90.0f)) {
                            light_comp->SetSpotAngles(angles.x, angles.y);
                            editor_state.editor_scene->MarkModified();
                        }
                        if (ImGui::SliderFloat("Outer Angle##spot", &angles.y, 0.0f, 90.0f)) {
                            light_comp->SetSpotAngles(angles.x, angles.y);
                            editor_state.editor_scene->MarkModified();
                        }

                        float falloff = light_comp->GetSpotFalloff();
                        if (ImGui::SliderFloat("Falloff##spot", &falloff, 0.1f, 10.0f)) {
                            light_comp->SetSpotFalloff(falloff);
                            editor_state.editor_scene->MarkModified();
                        }

                        // Cookie / gobo — a texture projected through the cone.
                        char ck_buf[512];
                        std::snprintf(ck_buf, sizeof(ck_buf), "%s",
                                      light_comp->GetCookiePath().c_str());
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::InputTextWithHint("Cookie##spot", "texture path (drag from Asset Browser)",
                                                     ck_buf, sizeof(ck_buf))) {
                            light_comp->SetCookiePath(ck_buf);
                            editor_state.editor_scene->MarkModified();
                        }
                        if (ImGui::BeginDragDropTarget()) {
                            if (const ImGuiPayload* pl = ImGui::AcceptDragDropPayload("TEXTURE_ASSET")) {
                                const char* tpath = static_cast<const char*>(pl->Data);
                                if (tpath && tpath[0]) {
                                    light_comp->SetCookiePath(tpath);
                                    editor_state.editor_scene->MarkModified();
                                }
                            }
                            ImGui::EndDragDropTarget();
                        }
                        if (!light_comp->GetCookiePath().empty() &&
                            ImGui::SmallButton("Clear Cookie##spot")) {
                            light_comp->SetCookiePath("");
                            editor_state.editor_scene->MarkModified();
                        }
                    }

                    if (light_comp->GetType() == schizo::scene::LightType::Area) {
                        ImGui::Separator();
                        ImGui::Text("Area Light (rectangle)");
                        glm::vec2 sz = light_comp->GetAreaSize();
                        if (ImGui::SliderFloat2("Size W,H##area", &sz.x, 0.1f, 20.0f)) {
                            light_comp->SetAreaSize(sz);
                            editor_state.editor_scene->MarkModified();
                        }
                        bool two = light_comp->IsTwoSided();
                        if (ImGui::Checkbox("Two-sided##area", &two)) {
                            light_comp->SetTwoSided(two);
                            editor_state.editor_scene->MarkModified();
                        }
                        ImGui::TextDisabled("Emits along the entity's forward (-Z);\norient it with the Transform rotation.");
                    }

                    // Shadows section
                    ImGui::Separator();
                    if (ImGui::TreeNode("Shadows##light")) {
                        bool cast_shadow = light_comp->GetCastShadow();
                        if (ImGui::Checkbox("Cast Shadows##light", &cast_shadow)) {
                            light_comp->SetCastShadow(cast_shadow);
                            editor_state.editor_scene->MarkModified();
                        }

                        if (cast_shadow) {
                            // Shadow quality
                            static const char* shadow_quality_names[] = {
                                "None", "Low (512x512)", "Medium (1024x1024)", "High (2048x2048)", "Ultra (4096x4096)"
                            };
                            static int shadow_quality_idx = 2;  // Default: Medium

                        if (light_comp->GetShadowQuality() == schizo::scene::ShadowQuality::None) {
                            shadow_quality_idx = 0;
                        } else if (light_comp->GetShadowQuality() == schizo::scene::ShadowQuality::Low) {
                            shadow_quality_idx = 1;
                        } else if (light_comp->GetShadowQuality() == schizo::scene::ShadowQuality::Medium) {
                            shadow_quality_idx = 2;
                        } else if (light_comp->GetShadowQuality() == schizo::scene::ShadowQuality::High) {
                            shadow_quality_idx = 3;
                        } else if (light_comp->GetShadowQuality() == schizo::scene::ShadowQuality::Ultra) {
                            shadow_quality_idx = 4;
                        }

                        if (ImGui::Combo("Resolution##shadow_quality", &shadow_quality_idx, shadow_quality_names, IM_ARRAYSIZE(shadow_quality_names))) {
                            schizo::scene::ShadowQuality qualities[] = {
                                schizo::scene::ShadowQuality::None,
                                schizo::scene::ShadowQuality::Low,
                                schizo::scene::ShadowQuality::Medium,
                                schizo::scene::ShadowQuality::High,
                                schizo::scene::ShadowQuality::Ultra
                            };
                            light_comp->SetShadowQuality(qualities[shadow_quality_idx]);
                            editor_state.editor_scene->MarkModified();
                        }

                        ImGui::Separator();
                        ImGui::Text("Shadow Parameters");

                            // Shadow bias
                            glm::vec2 shadow_bias = light_comp->GetShadowBias();
                            if (ImGui::SliderFloat("Bias##shadow", &shadow_bias.x, 0.0f, 0.1f)) {
                                light_comp->SetShadowBias(shadow_bias.x, shadow_bias.y);
                                editor_state.editor_scene->MarkModified();
                            }
                            ImGui::SameLine();
                            ImGui::TextDisabled("(?)");
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("Reduces shadow acne artifacts");
                            }

                            // Shadow filter radius
                            float filter_radius = light_comp->GetShadowFilterRadius();
                            if (ImGui::SliderFloat("Filter Radius##shadow", &filter_radius, 0.5f, 4.0f)) {
                                light_comp->SetShadowFilterRadius(filter_radius);
                                editor_state.editor_scene->MarkModified();
                            }
                            ImGui::SameLine();
                            ImGui::TextDisabled("(?)");
                            if (ImGui::IsItemHovered()) {
                                ImGui::SetTooltip("Softness of shadow edges (PCF)");
                            }

                            // Shadow planes
                            glm::vec2 shadow_planes = light_comp->GetShadowPlanes();
                            if (ImGui::SliderFloat("Near Plane##shadow", &shadow_planes.x, 0.01f, 10.0f)) {
                                light_comp->SetShadowPlanes(shadow_planes.x, shadow_planes.y);
                                editor_state.editor_scene->MarkModified();
                            }
                            if (ImGui::SliderFloat("Far Plane##shadow", &shadow_planes.y, 10.0f, 1000.0f)) {
                                light_comp->SetShadowPlanes(shadow_planes.x, shadow_planes.y);
                                editor_state.editor_scene->MarkModified();
                            }

                            // Cascade count for directional lights
                            if (light_comp->GetType() == schizo::scene::LightType::Directional) {
                                uint32_t cascade_count = light_comp->GetCascadeCount();
                                int cascade_idx = static_cast<int>(cascade_count);
                                if (ImGui::SliderInt("Cascades##shadow", &cascade_idx, 1, 4)) {
                                    light_comp->SetCascadeCount(static_cast<uint32_t>(cascade_idx));
                                    editor_state.editor_scene->MarkModified();
                                }
                            }
                        }

                        ImGui::TreePop();
                    }

                    // Advanced features
                    ImGui::Separator();
                    if (ImGui::TreeNode("Advanced##light")) {
                        float volumetric = light_comp->GetVolumetricIntensity();
                        if (ImGui::SliderFloat("Volumetric Intensity##light", &volumetric, 0.0f, 1.0f)) {
                            light_comp->SetVolumetricIntensity(volumetric);
                            editor_state.editor_scene->MarkModified();
                        }
                        ImGui::SameLine();
                        ImGui::TextDisabled("(?)");
                        if (ImGui::IsItemHovered()) {
                            ImGui::SetTooltip("God rays / Light shafts intensity");
                        }

                        ImGui::TreePop();
                    }

                ImGui::TreePop();
            }
        }

        // Collider Component Properties (Phase 1 data layer — physics not
        // simulated yet; editing this just records authoring data that the
        // Phase 2 PhysicsWorld lifecycle will consume on StartPlayback).
        ImGui::Separator();
        if (auto collider = selected_entity->GetComponent<schizo::scene::ColliderComponent>()) {
            if (ImGui::TreeNode("Collider")) {
                using schizo::scene::ColliderShape;
                const char* shape_names[] = { "Box", "Sphere", "Plane", "Capsule", "Cylinder", "Mesh" };
                int shape_idx = static_cast<int>(collider->GetShape());
                if (ImGui::Combo("Shape##collider", &shape_idx, shape_names,
                                 IM_ARRAYSIZE(shape_names))) {
                    collider->SetShape(static_cast<ColliderShape>(shape_idx));
                    editor_state.editor_scene->MarkModified();
                }

                // Per-shape fields. Hide ones that don't apply to the
                // selected shape so the inspector stays uncluttered.
                ColliderShape shape = collider->GetShape();
                if (shape == ColliderShape::Box) {
                    glm::vec3 he = collider->GetHalfExtents();
                    if (ImGui::DragFloat3("Half Extents##collider", &he.x, 0.05f, 0.01f, 1000.0f)) {
                        collider->SetHalfExtents(he);
                        editor_state.editor_scene->MarkModified();
                    }
                } else if (shape == ColliderShape::Sphere) {
                    float r = collider->GetRadius();
                    if (ImGui::DragFloat("Radius##collider", &r, 0.05f, 0.01f, 1000.0f)) {
                        collider->SetRadius(r);
                        editor_state.editor_scene->MarkModified();
                    }
                } else if (shape == ColliderShape::Capsule ||
                           shape == ColliderShape::Cylinder) {
                    float r = collider->GetRadius();
                    if (ImGui::DragFloat("Radius##collider", &r, 0.05f, 0.01f, 1000.0f)) {
                        collider->SetRadius(r);
                        editor_state.editor_scene->MarkModified();
                    }
                    float h = collider->GetHeight();
                    if (ImGui::DragFloat("Height##collider", &h, 0.05f, 0.0f, 1000.0f)) {
                        collider->SetHeight(h);
                        editor_state.editor_scene->MarkModified();
                    }
                } else if (shape == ColliderShape::Plane) {
                    glm::vec3 n = collider->GetPlaneNormal();
                    if (ImGui::DragFloat3("Normal##collider", &n.x, 0.05f, -1.0f, 1.0f)) {
                        collider->SetPlaneNormal(n);
                        editor_state.editor_scene->MarkModified();
                    }
                } else if (shape == ColliderShape::Mesh) {
                    // Geometry comes from the entity's MeshComponent rather
                    // than from collider fields — show the source path so
                    // the user knows whether play mode will find anything
                    // to test against.
                    auto* mc = selected_entity->GetMeshComponent();
                    if (mc && !mc->mesh_path.empty()) {
                        ImGui::TextWrapped("Source: %s", mc->mesh_path.c_str());
                    } else {
                        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
                            "No MeshComponent path set — assign a glTF/OBJ via drag-drop\n"
                            "or this collider will be skipped on Play.");
                    }
                }

                glm::vec3 offset = collider->GetOffset();
                if (ImGui::DragFloat3("Offset##collider", &offset.x, 0.05f)) {
                    collider->SetOffset(offset);
                    editor_state.editor_scene->MarkModified();
                }

                ImGui::Separator();
                bool dynamic = collider->IsDynamic();
                if (ImGui::Checkbox("Dynamic (responds to gravity)##collider", &dynamic)) {
                    collider->SetDynamic(dynamic);
                    editor_state.editor_scene->MarkModified();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Off  = Static: never moves, acts as immovable level geometry.\n"
                                      "On   = Dynamic: falls under gravity, bounces, gets pushed.\n"
                                      "The Player is special-cased to Kinematic regardless.");
                }
                if (dynamic) {
                    float mass = collider->GetMass();
                    if (ImGui::DragFloat("Mass (kg)##collider", &mass, 0.1f, 0.001f, 10000.0f)) {
                        collider->SetMass(mass);
                        editor_state.editor_scene->MarkModified();
                    }
                }

                bool is_trigger = collider->IsTrigger();
                if (ImGui::Checkbox("Trigger (overlap, no resolve)##collider", &is_trigger)) {
                    collider->SetTrigger(is_trigger);
                    editor_state.editor_scene->MarkModified();
                }
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("Triggers still register contacts (game code can read them via\n"
                                      "PhysicsWorld::GetBodyContacts) but bodies pass through them\n"
                                      "instead of being pushed apart. Use for damage volumes, pickups,\n"
                                      "checkpoints, etc.");
                }

                if (ImGui::TreeNode("Collision Filtering##collider")) {
                    int layer = static_cast<int>(collider->GetLayer());
                    if (ImGui::DragInt("Layer (0-31)##collider", &layer, 0.1f, 0, 31)) {
                        collider->SetLayer(static_cast<uint8_t>(layer));
                        editor_state.editor_scene->MarkModified();
                    }
                    uint32_t mask = collider->GetMask();
                    bool changed = false;
                    if (ImGui::SmallButton("All##mask"))   { mask = 0xFFFFFFFFu; changed = true; }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("None##mask"))  { mask = 0u;          changed = true; }
                    // 8 columns × 4 rows of layer-bit toggles.
                    for (int row = 0; row < 4; ++row) {
                        for (int col = 0; col < 8; ++col) {
                            int bit = row * 8 + col;
                            bool on = (mask >> bit) & 1u;
                            char label[16];
                            std::snprintf(label, sizeof(label), "L%d##m", bit);
                            if (ImGui::Checkbox(label, &on)) {
                                mask = on ? (mask | (1u << bit)) : (mask & ~(1u << bit));
                                changed = true;
                            }
                            if (col < 7) ImGui::SameLine();
                        }
                    }
                    if (changed) {
                        collider->SetMask(mask);
                        editor_state.editor_scene->MarkModified();
                    }
                    ImGui::TreePop();
                }

                ImGui::Separator();
                if (ImGui::Button("Remove Collider##collider")) {
                    selected_entity->RemoveComponent(collider);
                    editor_state.editor_scene->MarkModified();
                }
                ImGui::TreePop();
            }
        }

        // Gameplay Components: everything registered as authorable (Movement,
        // Health, Inventory, Save Id, …), drawn by component_inspector.cpp with
        // no code here per component. This call went missing once, unnoticed for
        // four months, when the block next to it was rewritten (issue #211);
        // componentinspector_check looks for it.
        static const bool test_gameplay_section = [] {   // test: GWS_TEST_SELECT shows this section, not Material
            const char* s = std::getenv("GWS_TEST_SECTION");
            return s && std::string(s) == "gameplay";
        }();
        ImGui::Separator();
        if (ImGui::TreeNodeEx("Gameplay Components", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (test_gameplay_section) ImGui::SetScrollHereY(0.0f);
            if (prefab_guard.active) {
                ImGui::TextDisabled("(a prefab file does not hold them)");
            } else if (editor_state.ecs_bridge) {
                // Not undoable during Play: Stop gives every value back, and an
                // undo after it would write one from Play into the scene.
                const bool playing = editor_state.scene_playback_manager && editor_state.scene_playback_manager->IsPlaying();
                if (schizo::editor::draw_ecs_component_inspector(
                        *editor_state.ecs_bridge, *selected_entity, playing,
                        playing ? nullptr : &editor_state.field_edits,
                        [&editor_state](const schizo::editor::CoalescedEdit& edit) {
                            PushComponentEditCommand(editor_state, edit);
                        }))
                    editor_state.editor_scene->MarkModified();

                // For Create > From Prefab (F4): these components, without the object.
                if (ImGui::Button("Save as Prefab")) {
                    std::error_code ec;
                    std::filesystem::create_directories("prefabs", ec);
                    const std::string path = "prefabs/" + selected_entity->GetName() + ".prefab";
                    editor_state.set_status(editor_state.ecs_bridge->save_entity_prefab(*selected_entity, path)
                                                ? "Saved prefab: " + path
                                                : "Not saved — add a gameplay component first");
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Saves these components for Create > From Prefab (a new cube that has them)");
            }
            ImGui::TreePop();
        }

        // Material Editor Section. One UI: the panel edits what the renderer
        // reads. There used to be a second "Mesh Renderer (live)" block right
        // here, because the panel above it was decorative and its Apply button
        // was a TODO — two material UIs, one of which lied about doing anything.
        ImGui::Separator();
        if (ImGui::TreeNodeEx("Material##inspector", ImGuiTreeNodeFlags_DefaultOpen)) {
            if (std::getenv("GWS_TEST_SELECT") && !test_gameplay_section) ImGui::SetScrollHereY(0.0f);   // test: show this section
            if (editor_state.material_editor) {
                if (editor_state.material_editor->Render(
                        selected_entity, editor_state.material_assets,
                        editor_state.editor_scene->GetScene()))
                    editor_state.editor_scene->MarkModified();
            } else {
                ImGui::TextDisabled("Material editor not initialized");
            }
            ImGui::TreePop();
        }

        // Camera Component (intrinsic camera attached to this entity)
        if (auto cam = selected_entity->GetComponent<schizo::scene::CameraComponent>()) {
            ImGui::Separator();
            if (ImGui::TreeNode("Camera")) {
                // Projection type radios — same pattern as the AlphaMode
                // control: all options always visible, no hidden popup.
                ImGui::Text("Projection:");
                int proj = static_cast<int>(cam->GetProjection());
                bool changed = false;
                ImGui::SameLine();
                changed |= ImGui::RadioButton("Perspective##cam_proj",  &proj, 0);
                ImGui::SameLine();
                changed |= ImGui::RadioButton("Orthographic##cam_proj", &proj, 1);
                if (changed) {
                    cam->SetProjection(static_cast<schizo::scene::CameraProjection>(proj));
                    editor_state.editor_scene->MarkModified();
                }

                if (cam->GetProjection() == schizo::scene::CameraProjection::Perspective) {
                    float fov = cam->GetFOV();
                    if (ImGui::SliderFloat("FOV (deg)##cam", &fov, 10.0f, 120.0f)) {
                        cam->SetFOV(fov);
                        editor_state.editor_scene->MarkModified();
                    }
                } else {
                    float ortho = cam->GetOrthographicSize();
                    if (ImGui::DragFloat("Ortho Size##cam", &ortho, 0.1f, 0.1f, 1000.0f)) {
                        cam->SetOrthographicSize(ortho);
                        editor_state.editor_scene->MarkModified();
                    }
                }

                float np = cam->GetNearPlane();
                if (ImGui::DragFloat("Near##cam", &np, 0.01f, 0.001f, 1000.0f)) {
                    cam->SetNearPlane(np);
                    editor_state.editor_scene->MarkModified();
                }
                float fp = cam->GetFarPlane();
                if (ImGui::DragFloat("Far##cam",  &fp, 1.0f, np + 0.01f, 100000.0f)) {
                    cam->SetFarPlane(fp);
                    editor_state.editor_scene->MarkModified();
                }

                glm::vec4 cc = cam->GetClearColor();
                if (ImGui::ColorEdit4("Clear Color##cam", &cc.r,
                                      ImGuiColorEditFlags_AlphaBar |
                                      ImGuiColorEditFlags_AlphaPreview)) {
                    cam->SetClearColor(cc);
                    editor_state.editor_scene->MarkModified();
                }
                ImGui::TreePop();
            }
        }

        // Physics Section
        ImGui::Separator();
        if (ImGui::TreeNode("Physics")) {
            static bool use_physics = false;
            if (ImGui::Checkbox("Enable Physics##phys", &use_physics)) {
                editor_state.editor_scene->MarkModified();
            }

            if (use_physics) {
                ImGui::Separator();
                ImGui::Text("Rigidbody:");
                static float mass = 1.0f;
                static bool gravity = true;

                if (ImGui::DragFloat("Mass##phys", &mass, 0.1f, 0.01f, 100.0f)) {
                    editor_state.editor_scene->MarkModified();
                }

                if (ImGui::Checkbox("Use Gravity##phys", &gravity)) {
                    editor_state.editor_scene->MarkModified();
                }

                ImGui::Separator();
                ImGui::Text("Collider:");
                static int collider_type = 0;
                const char* collider_types[] = { "None", "Box", "Sphere", "Capsule", "Mesh" };

                if (ImGui::Combo("Collider Type##phys", &collider_type, collider_types, IM_ARRAYSIZE(collider_types))) {
                    editor_state.editor_scene->MarkModified();
                    spdlog::info("Set collider type to: {}", collider_types[collider_type]);
                }

                if (collider_type > 0) {
                    static glm::vec3 collider_scale(1.0f, 1.0f, 1.0f);
                    static bool is_trigger = false;

                    ImGui::DragFloat3("Collider Scale##phys", &collider_scale[0], 0.1f);
                    ImGui::Checkbox("Is Trigger##phys", &is_trigger);
                }
            }

            ImGui::TreePop();
        }

        // Gizmo Controls Section
        ImGui::Separator();
        if (ImGui::TreeNode("Gizmo")) {
            const char* gizmo_modes[] = { "None", "Translate", "Rotate", "Scale" };
            int current_mode = static_cast<int>(editor_state.transform_gizmo.GetMode());

            if (ImGui::Combo("Gizmo Mode##insp", &current_mode, gizmo_modes, IM_ARRAYSIZE(gizmo_modes))) {
                editor_state.transform_gizmo.SetMode(static_cast<schizo::editor::GizmoMode>(current_mode));
            }

            ImGui::Text("Hint: Use T/R/S keys in viewport to toggle modes");
            ImGui::Text("Drag to transform, right-click to cancel");
            ImGui::TreePop();
        }

        ImGui::Separator();

        if (ImGui::Button("Delete Entity", ImVec2(-1, 0))) {
            PushDeleteEntityCommand(editor_state, scene, selected_entity);
        }

        ImGui::End();
    }
}
