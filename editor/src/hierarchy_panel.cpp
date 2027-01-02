#include "editor_windows.h"

#include "asset_browser_panel.h"
#include "dry_volume_component.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity_factory.h"
#include "fog_volume_component.h"
#include "light_component.h"
#include "player_templates.h"
#include "prefabs.h"
#include "scene.h"
#include "transform_component.h"
#include "undo_commands.h"
#include "undo_redo_manager.h"
#include "water_component.h"
#include "world_preset.h"

#include <imgui.h>
#include <imgui_internal.h>   // the drop target in the gaps between the rows
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// An object with this component on it, at the origin, this high.
template <typename T>
static void MakeWith(schizo::scene::Scene& scene, const char* name, float y) {
    auto o = scene.CreateEntity(name);
    o->AddComponent<T>();
    o->GetTransform()->SetLocalPosition(glm::vec3(0.0f, y, 0.0f));
}

// What is under + Add Entity. Every entry goes through AddObjects, so it is one
// undo step and the new object is selected.
static void AddEntityMenu(EditorState& editor_state, const std::shared_ptr<schizo::scene::Scene>& scene) {
    using schizo::scene::EntityFactory;
    using schizo::scene::LightType;
    const auto add = [&](const std::string& what, const std::function<void()>& make) {
        return !AddObjects(editor_state, scene, "Create " + what, make).empty();
    };
    const auto entry = [&](const char* what, const std::function<void()>& make) {
        return ImGui::MenuItem(what) && add(what, make);
    };
    const bool terrain = editor_state.feature_on(schizo::project::Feature::Terrain);
    auto* bridge = editor_state.ecs_bridge;

    entry("Cube", [&] { EntityFactory::CreateCube(scene); });

    if (ImGui::BeginMenu("From Prefab")) {
        static std::vector<schizo::editor::PrefabFile> prefabs;     // read when the menu opens
        if (ImGui::IsWindowAppearing()) prefabs = schizo::editor::find_prefabs(".");
        for (const auto& p : prefabs)
            if (ImGui::MenuItem(p.label.c_str()) && PlacePrefab(editor_state, p.path))
                editor_state.set_status("Placed " + p.label);
        if (prefabs.empty()) ImGui::TextDisabled("(none yet: right-click an object > Save as Prefab)");
        ImGui::EndMenu();
    }

    // Spawn a cube pre-loaded with every G0–G4 gameplay system (attributes,
    // progression, skill tree, state machine, combat, ability, inventory)
    // so they can be exercised live from the Inspector. Great for testing.
    if (bridge && entry("Gameplay Test Dummy", [&] {
            auto o = EntityFactory::CreateCube(scene);
            bridge->sync_and_run(scene);
            bridge->make_gameplay_dummy(o->GetTransform());
        }))
        editor_state.set_status("Spawned Gameplay Test Dummy — see Inspector > Gameplay Components");

    if (terrain) entry("Water", [&] { MakeWith<schizo::scene::WaterComponent>(*scene, "Water", 0.5f); });
    if (entry("Fog Volume", [&] { MakeWith<schizo::scene::FogVolumeComponent>(*scene, "Fog Volume", 1.5f); }) &&
        !editor_state.froxel_fog_allowed)
        editor_state.set_status("Fog Volume created -- volumetric fog is off in this quality (Post-Processing)");
    if (entry("Dry Volume", [&] { MakeWith<schizo::scene::DryVolumeComponent>(*scene, "Dry Volume", 0.0f); }))
        editor_state.set_status("Dry Volume created: water stays out of it (a hull, a cave). Parent it to a boat to move with it.");

    if (terrain && ImGui::BeginMenu("World from a preset")) {
        // A whole landscape in one step: ground, rivers, biomes,
        // textures, foliage. One undo removes all of it.
        static int  preset = 0;
        static int  seed = 1;
        const auto  presets = schizo::scene::world_presets();
        for (int pi = 0; pi < static_cast<int>(presets.size()); ++pi) {
            if (ImGui::RadioButton(presets[static_cast<size_t>(pi)].name.c_str(), preset == pi)) preset = pi;
            ImGui::SameLine();
            ImGui::TextDisabled("%s", presets[static_cast<size_t>(pi)].description.c_str());
        }
        ImGui::SetNextItemWidth(120.0f);
        ImGui::InputInt("Seed##world", &seed);
        ImGui::SameLine();
        if (ImGui::SmallButton("Random##world")) seed = static_cast<int>(std::rand() % 100000);
        ImGui::TextDisabled("Ground colours are saved as materials in assets/materials/world.");
        if (ImGui::Button("Create##world")) {
            const schizo::scene::WorldPreset p = presets[static_cast<size_t>(std::clamp(preset, 0, static_cast<int>(presets.size()) - 1))];
            schizo::scene::BuiltWorld w;
            add("world", [&] {
                w = schizo::scene::build_world(*scene, p, static_cast<uint32_t>(std::max(0, seed)), "assets/materials/world");
            });
            if (w.terrain) {
                editor_state.selected_entity_id = w.terrain->GetId();
                // Look at it from above, a little to the side.
                editor_state.viewport_camera.FollowTarget(w.terrain->GetTransform()->GetWorldPosition() + glm::vec3(0, p.height * 0.3f, 0),
                                                          glm::vec3(p.size * 0.15f, p.size * 0.45f, p.size * 0.45f));
            }
            editor_state.set_status("Created \"" + p.name + "\": " + std::to_string(w.rivers) + " river(s), " +
                                    std::to_string(w.lakes) + " lake(s)");
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndMenu();
    }
    if (terrain) entry("Terrain", [&] { MakeWith<schizo::scene::TerrainComponent>(*scene, "Terrain", 0.0f); });

    entry("Sphere", [&] { EntityFactory::CreateSphere(scene); });
    entry("Capsule", [&] { EntityFactory::CreateCapsule(scene); });
    entry("Cylinder", [&] { EntityFactory::CreateCylinder(scene); });
    entry("Plane", [&] { EntityFactory::CreatePlane(scene); });

    ImGui::Separator();
    if (ImGui::BeginMenu("Player")) {
        using schizo::editor::PlayerTemplate;
        for (PlayerTemplate pt : {PlayerTemplate::FirstPerson, PlayerTemplate::ThirdPerson, PlayerTemplate::Shooter,
                                  PlayerTemplate::ActionRpg, PlayerTemplate::Bare})
            if (ImGui::MenuItem(schizo::editor::player_template_name(pt)))
                add("Player", [&] {
                    auto o = EntityFactory::CreatePlayer(scene);
                    if (!bridge) return;
                    bridge->sync_and_run(scene);
                    schizo::editor::apply_player_template(*bridge, o->GetTransform(), pt);
                });
        ImGui::EndMenu();
    }
    entry("Camera", [&] { EntityFactory::CreateCamera(scene); });

    ImGui::Separator();
    entry("Directional Light", [&] { EntityFactory::CreateDirectionalLight(scene); });
    entry("Point Light", [&] { EntityFactory::CreateLight(scene, LightType::Point); });
    entry("Spot Light", [&] { EntityFactory::CreateLight(scene, LightType::Spot); });
    entry("Area Light", [&] { EntityFactory::CreateLight(scene, LightType::Area); });

    ImGui::Separator();
    entry("Empty Entity", [&] { scene->CreateEntity("Entity_" + std::to_string(scene->GetEntityCount())); });
}

void ShowSceneHierarchy(EditorState& editor_state) {
    if (!editor_state.show_scene_hierarchy) return;

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoMove;  // Fixed position
    if (editor_state.gizmo_dragging) {
        flags |= ImGuiWindowFlags_NoInputs;  // Disable input when dragging in viewport
    }

    ImGui::Begin("Scene Hierarchy", &editor_state.show_scene_hierarchy, flags);  // docked window = child; End() must always run
    {
        auto scene = editor_state.editor_scene->GetScene();
        if (!scene) {
            ImGui::Text("No scene loaded");
            ImGui::End();
            return;
        }

        ImGui::Text("Scene: %s", scene->GetName().c_str());
        ImGui::Separator();

        // Create entity button dropdown
        if (ImGui::Button("+ Add Entity")) {
            ImGui::OpenPopup("AddEntityPopup");
        }

        if (ImGui::BeginPopup("AddEntityPopup")) {
            AddEntityMenu(editor_state, scene);
            ImGui::EndPopup();
        }

        ImGui::SameLine();
        ImGui::Text("(%u entities)", scene->GetEntityCount());
        ImGui::Separator();

        static char find[96] = "";
        ImGui::SetNextItemWidth(find[0] ? -ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x : -1.0f);
        const bool take_found = ImGui::InputTextWithHint("##find", "Find by name", find, sizeof find, ImGuiInputTextFlags_EnterReturnsTrue);
        if (find[0]) {
            ImGui::SameLine();
            if (ImGui::Button("x##nofind", ImVec2(ImGui::GetFrameHeight(), 0))) find[0] = 0;
        }

        ImGui::BeginChild("EntityList", ImVec2(0, 0), true);

        // Rows outside the visible part of the list are not built.
        //
        // Every row used to be: a label string assembled from the name and id,
        // a tree node, a drag source, a drop target and a context-menu check --
        // for every entity in the scene, every frame, while a couple of dozen
        // are on screen. At 20k entities that was ~7 ms a frame for a panel.
        // ImGuiListClipper needs a flat list and this is a tree whose open
        // state lives in ImGui, so it is clipped by hand: an off-screen row
        // only adds its height to `skip`, which is emitted as one spacer when
        // the next visible row comes (or the list ends), so the scrollbar
        // still describes the whole tree. An off-screen OPEN node still pushes
        // its id, so its children get the same ids -- and the same stored
        // open/closed state -- as when it is drawn.
        static float hier_row_h = 0.0f;       // measured from a drawn row
        float hier_skip = 0.0f;
        const ImRect hier_clip = ImGui::GetCurrentWindow()->ClipRect;
        const float  hier_spacing = ImGui::GetStyle().ItemSpacing.y;
        auto flush_hier_skip = [&] {
            if (hier_skip > 0.0f) {
                ImGui::Dummy(ImVec2(0.0f, std::max(0.0f, hier_skip - hier_spacing)));
                hier_skip = 0.0f;
            }
        };

        // In the menu of a row, and in the one of the empty part below the rows.
        const auto paste_entry = [&] {
            if (ImGui::IsWindowAppearing()) LookAtClipboard(editor_state);
            const auto& copied = editor_state.clipboard.copied();
            if (ImGui::MenuItem(copied.empty() ? "Paste" : ("Paste " + copied.what).c_str(), "Ctrl+V", false, !copied.empty()))
                PasteObjects(editor_state, scene);
        };

        uint32_t range_to = 0;      // Shift and a click: from the last one that was clicked to this one
        static uint32_t range_from = 0;
        // What is done to a row that is selected is done to all that are.
        const auto meant = [&](const std::shared_ptr<schizo::scene::Entity>& entity) {
            return editor_state.selected_entity_id.has(entity->GetId()) ? schizo::editor::top_objects(*scene, editor_state.selected_entity_id)
                                                                        : std::vector<std::shared_ptr<schizo::scene::Entity>>{entity};
        };

        // One row: the tree node and everything a row does (select, drag,
        // drop, context menu). Returns TreeNodeEx's result -- true means it
        // pushed, and the caller pops. Children are NOT drawn here; the row
        // list below already holds them in order.
        auto draw_entity_row =
            [&](const std::shared_ptr<schizo::scene::Entity>& entity, bool has_children) -> bool {
                // A click on the name selects and nothing else: it used to fold the
                // children away as well.
                ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow |
                                           ImGuiTreeNodeFlags_OpenOnDoubleClick;
                if (!has_children) {
                    flags |= ImGuiTreeNodeFlags_Leaf;
                }
                if (editor_state.selected_entity_id.has(entity->GetId())) {
                    flags |= ImGuiTreeNodeFlags_Selected;
                }

                // Build display string with name, ID, and active status
                std::string label = entity->GetName() + " (ID: " + std::to_string(entity->GetId()) + ")";
                if (!entity->IsActive()) {
                    label += " [inactive]";
                }

                const float row_y0 = ImGui::GetCursorPosY();
                const bool off = !entity->IsActiveInHierarchy();   // itself or something above it
                const bool copy = !off && entity->GetPrefabPart() != nullptr;      // of a prefab
                if (off) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                if (copy) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.62f, 0.80f, 1.0f, 1.0f));
                bool node_open = ImGui::TreeNodeEx((void*)(intptr_t)entity->GetId(), flags, "%s", label.c_str());
                if (off || copy) ImGui::PopStyleColor();
                hier_row_h = ImGui::GetCursorPosY() - row_y0;

                // Handle selection on click
                // (with the right button too: its menu names the keys, and they are for the selected one)
                auto& selected = editor_state.selected_entity_id;
                const uint32_t own_id = entity->GetId();
                const ImGuiIO& io = ImGui::GetIO();
                if (ImGui::IsItemClicked()) {
                    if (io.KeyShift) {
                        range_to = own_id;
                    } else {
                        if (io.KeyCtrl) selected.toggle(own_id);
                        else if (!selected.has(own_id)) selected = own_id;     // one of several: they may be dragged now
                        range_from = own_id;
                    }
                } else if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !selected.has(own_id)) {
                    selected = range_from = own_id;
                }
                if (ImGui::IsItemDeactivated() && selected.size() > 1 && !io.KeyCtrl && !io.KeyShift && ImGui::IsItemHovered() &&
                    !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen())
                    selected = own_id;                                         // they were not: only this one

                // DRAG SOURCE - Entity can be dragged to reparent
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
                    // Store entity ID as payload
                    uint32_t entity_id = entity->GetId();
                    ImGui::SetDragDropPayload("ENTITY_NODE", &entity_id, sizeof(uint32_t));
                    if (const auto n = meant(entity).size(); n > 1) ImGui::Text("Reparenting: %zu objects", n);
                    else ImGui::Text("Reparenting: %s", entity->GetName().c_str());
                    ImGui::EndDragDropSource();
                }

                // DROP TARGET - Entity can receive other entities as children
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ENTITY_NODE")) {
                        IM_ASSERT(payload->DataSize == sizeof(uint32_t));
                        uint32_t dragged_entity_id = *(const uint32_t*)payload->Data;

                        // Find and reparent the dragged entity
                        auto dragged = scene->GetEntityById(dragged_entity_id);
                        if (dragged) HangUnder(editor_state, scene, meant(dragged), entity);
                    }

                    // ANY asset dropped on an entity. What each kind means is
                    // decided in asset_drop.h, shared with the viewport target
                    // below so the two cannot disagree about a texture.
                    if (const std::string dropped = accept_any_asset_payload(); !dropped.empty())
                        apply_asset_drop(editor_state, entity, dropped);

                    ImGui::EndDragDropTarget();
                }

                // Right-click context menu
                if (ImGui::BeginPopupContextItem()) {
                    if (ImGui::MenuItem("Rename", nullptr, false)) {
                        editor_state.show_rename_dialog = true;
                        editor_state.rename_entity_id = entity->GetId();
                        std::snprintf(editor_state.rename_buffer,
                          sizeof(editor_state.rename_buffer),
                          "%s",
                          entity->GetName().c_str());
                    }

                    if (ImGui::MenuItem("Duplicate", "Ctrl+D")) DuplicateObjects(editor_state, scene, meant(entity));

                    if (ImGui::MenuItem("Move to the Top Level", nullptr, false, entity->GetParent() != nullptr))
                        HangUnder(editor_state, scene, meant(entity), nullptr);

                    if (ImGui::MenuItem("Create Child"))
                        AddObjects(editor_state, scene, "Create child of " + entity->GetName(), [&] {
                            scene->CreateEntity("Child_" + std::to_string(scene->GetEntityCount()))->SetParent(entity);
                        });

                    ImGui::Separator();

                    if (ImGui::MenuItem("Cut", "Ctrl+X")) CutObjects(editor_state, scene, meant(entity));
                    if (ImGui::MenuItem("Copy", "Ctrl+C")) CopyObjects(editor_state, scene, meant(entity));
                    paste_entry();
                    if (ImGui::MenuItem("Paste as Child", nullptr, false, !editor_state.clipboard.copied().empty()))
                        PasteObjects(editor_state, scene, entity);
                    if (ImGui::MenuItem("Save as Prefab")) SaveAsPrefab(editor_state, entity);

                    ImGui::Separator();

                    if (ImGui::MenuItem("Why can I not see this?")) {
                        if (!selected.has(own_id)) selected = own_id;
                        else if (selected != own_id) selected.add(own_id);
                        editor_state.show_why_unseen = true;
                    }
                    bool is_active = entity->IsActive();
                    if (ImGui::MenuItem(is_active ? "Deactivate" : "Activate"))
                        EditObjects(editor_state, meant(entity), [&](schizo::scene::Entity& o) { o.SetActive(!is_active); }, {});

                    ImGui::Separator();

                    if (ImGui::MenuItem("Delete", "Delete", false)) DeleteObjects(editor_state, scene, meant(entity));

                    ImGui::EndPopup();
                }

                return node_open;
            };

        // The tree, flattened into the rows it shows -- every entity whose
        // ancestors are all open, in draw order, with its depth -- and CACHED.
        // It used to be walked in full every frame to find the two dozen rows
        // on screen: 1.6 ms at 20k entities, for a panel. The row list only
        // changes when the tree's shape does (detail::hierarchy_generation:
        // add, remove, clear, re-parent) or a node opens or closes, which the
        // draw loop below notices as a node whose open state disagrees with
        // the list. Names and flags are read live from the entities.
        struct HierRow {
            std::shared_ptr<schizo::scene::Entity> entity;   // kept alive for this frame
            int  depth;
            bool has_children;
        };
        static std::vector<HierRow> hier_rows;
        static uint64_t    hier_gen   = ~0ull;
        static const void* hier_scene = nullptr;
        static bool        hier_stale = true;
        const uint64_t gen = schizo::scene::detail::hierarchy_generation();
        if (hier_stale || gen != hier_gen || hier_scene != scene.get()) {
            hier_rows.clear();
            // Mirror the ID stack the draw builds (TreePush per open node), so
            // the open state read here is the same entry TreeNodeEx reads.
            std::function<void(const std::shared_ptr<schizo::scene::Entity>&, int)> flatten =
                [&](const std::shared_ptr<schizo::scene::Entity>& e, int depth) {
                    if (!e) return;
                    const auto& kids = e->GetChildren();
                    hier_rows.push_back({e, depth, !kids.empty()});
                    const void* pid = (void*)(intptr_t)e->GetId();
                    // DefaultOpen: an absent entry means open, as TreeNodeEx reads it.
                    if (!kids.empty() && ImGui::GetStateStorage()->GetInt(ImGui::GetID(pid), 1) != 0) {
                        ImGui::TreePush(pid);
                        for (const auto& k : kids) flatten(k, depth + 1);
                        ImGui::TreePop();
                    }
                };
            for (const auto& e : scene->GetEntities())
                if (e && !e->GetParent()) flatten(e, 0);
            hier_gen = gen;
            hier_scene = scene.get();
            hier_stale = false;
        }

        // Something is being looked for: those that have it in their name, one below the other.
        static std::vector<HierRow> found;
        if (find[0]) {
            const auto low = [](std::string s) {
                for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                return s;
            };
            const std::string wanted = low(find);
            static std::string found_for;
            static uint64_t    found_gen = ~0ull;
            static const void* found_in  = nullptr;
            static int         found_at  = 0;      // (a name changes without the tree changing)
            if (found_for != wanted || found_gen != gen || found_in != scene.get() || ImGui::GetFrameCount() - found_at > 30) {
                found.clear();
                for (const auto& o : scene->GetEntities())
                    if (o && low(o->GetName()).find(wanted) != std::string::npos) found.push_back({o, 0, false});
                found_for = wanted;
                found_gen = gen;
                found_in  = scene.get();
                found_at  = ImGui::GetFrameCount();
            }
            if (take_found && !found.empty()) {
                std::vector<uint32_t> ids;
                for (const auto& r : found) ids.push_back(r.entity->GetId());
                editor_state.selected_entity_id.set(ids);
            }
            ImGui::TextDisabled(found.empty() ? "Nothing has this in its name" : "%zu found. Enter selects all of them.", found.size());
        } else if (!found.empty()) {
            found.clear();
        }
        const std::vector<HierRow>& rows = find[0] ? found : hier_rows;

        // Draw only the rows that intersect the panel. Before a row height
        // has been measured, draw the first screenful and measure.
        const size_t n_rows = rows.size();
        size_t first = 0, last = std::min<size_t>(n_rows, 64);
        if (hier_row_h > 0.0f && n_rows > 0) {
            const float top = ImGui::GetCursorScreenPos().y;
            const float a = (hier_clip.Min.y - top) / hier_row_h;
            const float b = (hier_clip.Max.y - top) / hier_row_h;
            first = static_cast<size_t>(std::clamp(a, 0.0f, float(n_rows)));
            last  = static_cast<size_t>(std::clamp(b + 1.0f, 0.0f, float(n_rows)));
            if (last < first) last = first;
        }
        hier_skip = float(first) * hier_row_h;
        // The first drawn row sits under its ancestors' tree nodes: push their
        // ids exactly as those nodes would have, so this row's id -- and the
        // open state stored under it -- is the one the nested draw produced.
        int pushed = 0;
        if (first < last && !find[0]) {
            std::vector<const schizo::scene::Entity*> chain;
            for (auto* a = rows[first].entity->GetParent().get(); a; a = a->GetParent().get())
                chain.push_back(a);
            for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                ImGui::TreePush((void*)(intptr_t)(*it)->GetId());
                ++pushed;
            }
        }
        size_t drawn_to = first;
        for (size_t i = first; i < last; ++i) {
            const HierRow& row = rows[i];
            while (pushed > row.depth) { ImGui::TreePop(); --pushed; }
            flush_hier_skip();
            const bool open = draw_entity_row(row.entity, row.has_children);
            drawn_to = i + 1;
            if (!row.has_children) {             // a Leaf node always reports open
                if (open) ImGui::TreePop();
                if (const auto up = find[0] ? row.entity->GetParent() : nullptr; up && ImGui::IsItemHovered())
                    ImGui::SetTooltip("In %s", up->GetName().c_str());
                continue;
            }
            const bool expect_open = i + 1 < n_rows && rows[i + 1].depth > row.depth;
            if (open) ++pushed;
            if (open != expect_open) {           // toggled: the list below is wrong
                hier_stale = true;
                break;
            }
        }
        while (pushed > 0) { ImGui::TreePop(); --pushed; }
        // Rows below the visible area still size the scrollbar.
        hier_skip += float(n_rows - drawn_to) * hier_row_h;
        flush_hier_skip();

        if (range_to != 0) {
            std::size_t a = rows.size(), b = a;
            for (std::size_t i = 0; i < rows.size(); ++i) {
                if (rows[i].entity->GetId() == range_from) a = i;
                if (rows[i].entity->GetId() == range_to)   b = i;
            }
            if (a == rows.size()) a = b;
            std::vector<uint32_t> ids = ImGui::GetIO().KeyCtrl ? editor_state.selected_entity_id.all() : std::vector<uint32_t>{};
            for (std::size_t i = a;; i += b > a ? 1 : -1) {
                if (i < rows.size()) ids.push_back(rows[i].entity->GetId());
                if (i == b) break;
            }
            editor_state.selected_entity_id.set(ids);
        }

        // A prefab dropped on the LIST rather than on an entity instantiates at
        // the scene root. Without this the only way to place one is onto an
        // existing entity, which silently makes every prefab a child of
        // something -- and an empty scene would have nowhere to drop at all.
        // Dropped on the LIST rather than on a row: no target entity. A prefab
        // lands at the scene root and an .hdr becomes the sky; anything needing
        // an object says so rather than doing nothing.
        if (ImGui::BeginDragDropTargetCustom(ImGui::GetCurrentWindow()->InnerRect,
                                             ImGui::GetID("##hier_root_drop"))) {
            if (const std::string dropped = accept_any_asset_payload(); !dropped.empty())
                apply_asset_drop(editor_state, nullptr, dropped);
            ImGui::EndDragDropTarget();
        }
        if (ImGui::BeginPopupContextWindow("##hier_empty", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
            paste_entry();
            ImGui::EndPopup();
        }

        ImGui::EndChild();
        ImGui::End();
    }
}

void ShowRenameDialog(EditorState& editor_state) {
    if (!editor_state.show_rename_dialog) return;

    // A popup belongs to the window that opens it. The entry in the menu used to do
    // that, and so the dialog drawn here was another one, which never opened.
    if (!ImGui::IsPopupOpen("Rename Entity")) ImGui::OpenPopup("Rename Entity");
    ImGui::SetNextWindowSize(ImVec2(350, 150), ImGuiCond_FirstUseEver);
    if (ImGui::BeginPopupModal("Rename Entity", &editor_state.show_rename_dialog)) {
        ImGui::Text("Enter new name:");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputText("##entityname", editor_state.rename_buffer, sizeof(editor_state.rename_buffer),
                                            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);

        ImGui::Spacing();
        ImGui::Separator();

        if (ImGui::Button("Rename", ImVec2(80, 0)) || enter) {
            auto scene = editor_state.editor_scene->GetScene();
            if (scene) {
                auto entity = scene->GetEntityById(editor_state.rename_entity_id);
                if (entity && strlen(editor_state.rename_buffer) > 0) {
                    std::string old_name = entity->GetName();
                    std::string new_name = editor_state.rename_buffer;

                    if (old_name != new_name) {
                        // Create undo/redo command for rename
                        const auto call_it = [entity, &editor_state](const std::string& name) {
                            entity->SetName(name);
                            editor_state.editor_scene->MarkModified();
                        };
                        editor_state.undo_redo_manager.ExecuteCommand(std::make_unique<schizo::editor::FunctionCommand>(
                            [call_it, new_name]() { call_it(new_name); },
                            [call_it, old_name]() { call_it(old_name); },
                            "Rename to " + new_name));
                        spdlog::info("Renamed entity: {} -> {}", old_name, new_name);
                    }
                }
            }
            editor_state.show_rename_dialog = false;
            ImGui::CloseCurrentPopup();
        }

        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(80, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            editor_state.show_rename_dialog = false;
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }
}
