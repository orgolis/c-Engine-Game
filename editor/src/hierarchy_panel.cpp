#include "editor_windows.h"

#include "asset_browser_panel.h"
#include "dry_volume_component.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity_factory.h"
#include "fog_volume_component.h"
#include "player_templates.h"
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
#include <cstdint>
#include <cstdio>
#include <functional>
#include <vector>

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
            // Primitive entities
            if (ImGui::MenuItem("Cube")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = schizo::scene::EntityFactory::CreateCube(scene);
                        *created_id = ent ? ent->GetId() : 0;
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Cube entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed Cube entity");
                        }
                    },
                    "Create Cube"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            // Spawn from a saved prefab (F4): instantiate a cube, then apply the
            // prefab's gameplay components. Lists prefabs/*.prefab.
            if (editor_state.ecs_bridge && ImGui::BeginMenu("From Prefab")) {
                std::error_code ec;
                bool any = false;
                if (std::filesystem::exists("prefabs", ec)) {
                    for (const auto& de : std::filesystem::directory_iterator("prefabs", ec)) {
                        if (de.path().extension() != ".prefab") continue;
                        any = true;
                        const std::string stem = de.path().stem().string();
                        if (ImGui::MenuItem(stem.c_str())) {
                            if (auto ent = schizo::scene::EntityFactory::CreateCube(scene)) {
                                editor_state.ecs_bridge->sync_and_run(scene);  // create its ECS entity
                                editor_state.ecs_bridge->apply_prefab_file(
                                    ent->GetTransform(), de.path().string());
                                editor_state.editor_scene->MarkModified();
                                editor_state.set_status("Spawned prefab: " + stem);
                            }
                            ImGui::CloseCurrentPopup();
                        }
                    }
                }
                if (!any) ImGui::TextDisabled("(no prefabs — save one from the Inspector)");
                ImGui::EndMenu();
            }

            // Spawn a cube pre-loaded with every G0–G4 gameplay system (attributes,
            // progression, skill tree, state machine, combat, ability, inventory)
            // so they can be exercised live from the Inspector. Great for testing.
            if (editor_state.ecs_bridge && ImGui::MenuItem("Gameplay Test Dummy")) {
                if (auto ent = schizo::scene::EntityFactory::CreateCube(scene)) {
                    editor_state.ecs_bridge->sync_and_run(scene);   // create its ECS entity
                    editor_state.ecs_bridge->make_gameplay_dummy(ent->GetTransform());
                    editor_state.editor_scene->MarkModified();
                    editor_state.set_status("Spawned Gameplay Test Dummy — select it, see Inspector > Gameplay Components");
                }
                ImGui::CloseCurrentPopup();
            }

            if (editor_state.feature_on(schizo::project::Feature::Terrain) &&
                ImGui::MenuItem("Water")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = scene->CreateEntity("Water");
                        *created_id = ent ? ent->GetId() : 0;
                        if (ent) {
                            ent->AddComponent<schizo::scene::WaterComponent>();
                            ent->GetTransform()->SetLocalPosition(glm::vec3(0.0f, 0.5f, 0.0f));
                        }
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Water entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) scene->RemoveEntity(ent);
                    },
                    "Create Water"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            if (ImGui::MenuItem("Fog Volume")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = scene->CreateEntity("Fog Volume");
                        *created_id = ent ? ent->GetId() : 0;
                        if (ent) {
                            ent->AddComponent<schizo::scene::FogVolumeComponent>();
                            ent->GetTransform()->SetLocalPosition(glm::vec3(0.0f, 1.5f, 0.0f));
                        }
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Fog Volume entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) scene->RemoveEntity(ent);
                    },
                    "Create Fog Volume"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                if (!editor_state.froxel_fog_allowed)
                    editor_state.set_status("Fog Volume created -- volumetric fog is off in this quality (Post-Processing)");
                ImGui::CloseCurrentPopup();
            }

            if (ImGui::MenuItem("Dry Volume")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = scene->CreateEntity("Dry Volume");
                        *created_id = ent ? ent->GetId() : 0;
                        if (ent) {
                            ent->AddComponent<schizo::scene::DryVolumeComponent>();
                            ent->GetTransform()->SetLocalPosition(glm::vec3(0.0f, 0.0f, 0.0f));
                        }
                        editor_state.editor_scene->MarkModified();
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) scene->RemoveEntity(ent);
                    },
                    "Create Dry Volume"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                editor_state.set_status("Dry Volume created: water stays out of it (a hull, a cave). Parent it to a boat to move with it.");
                ImGui::CloseCurrentPopup();
            }

            if (editor_state.feature_on(schizo::project::Feature::Terrain) &&
                ImGui::BeginMenu("World from a preset")) {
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
                    const uint32_t s = static_cast<uint32_t>(std::max(0, seed));
                    auto made = std::make_shared<std::vector<uint32_t>>();
                    auto create = [scene, &editor_state, made, p, s]() {
                        made->clear();
                        const schizo::scene::BuiltWorld w = schizo::scene::build_world(*scene, p, s, "assets/materials/world");
                        for (const auto& e : w.made) made->push_back(e->GetId());
                        if (w.terrain) {
                            editor_state.selected_entity_id = w.terrain->GetId();
                            // Look at it from above, a little to the side.
                            editor_state.viewport_camera.FollowTarget(w.terrain->GetTransform()->GetWorldPosition() + glm::vec3(0, p.height * 0.3f, 0),
                                                                      glm::vec3(p.size * 0.15f, p.size * 0.45f, p.size * 0.45f));
                        }
                        editor_state.editor_scene->MarkModified();
                        editor_state.set_status("Created \"" + p.name + "\": " + std::to_string(w.rivers) + " river(s), " +
                                                std::to_string(w.lakes) + " lake(s)");
                    };
                    auto remove = [scene, &editor_state, made]() {
                        for (auto it = made->rbegin(); it != made->rend(); ++it)
                            if (auto e = FindEntityById(scene, *it)) scene->RemoveEntity(e);
                        made->clear();
                        editor_state.editor_scene->MarkModified();
                    };
                    editor_state.undo_redo_manager.ExecuteCommand(
                        std::make_unique<schizo::editor::FunctionCommand>(create, remove, "Create world"));
                    ImGui::CloseCurrentPopup();
                }
                ImGui::EndMenu();
            }

            if (editor_state.feature_on(schizo::project::Feature::Terrain) &&
                ImGui::MenuItem("Terrain")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = scene->CreateEntity("Terrain");
                        *created_id = ent ? ent->GetId() : 0;
                        if (ent) ent->AddComponent<schizo::scene::TerrainComponent>();
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Terrain entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) { scene->RemoveEntity(ent); spdlog::info("Removed Terrain entity"); }
                    },
                    "Create Terrain"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            if (ImGui::MenuItem("Sphere")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = schizo::scene::EntityFactory::CreateSphere(scene);
                        *created_id = ent ? ent->GetId() : 0;
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Sphere entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed Sphere entity");
                        }
                    },
                    "Create Sphere"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            if (ImGui::MenuItem("Capsule")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = schizo::scene::EntityFactory::CreateCapsule(scene);
                        *created_id = ent ? ent->GetId() : 0;
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Capsule entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed Capsule entity");
                        }
                    },
                    "Create Capsule"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            if (ImGui::MenuItem("Cylinder")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = schizo::scene::EntityFactory::CreateCylinder(scene);
                        *created_id = ent ? ent->GetId() : 0;
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Cylinder entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed Cylinder entity");
                        }
                    },
                    "Create Cylinder"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            if (ImGui::MenuItem("Plane")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = schizo::scene::EntityFactory::CreatePlane(scene);
                        *created_id = ent ? ent->GetId() : 0;
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Plane entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed Plane entity");
                        }
                    },
                    "Create Plane"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            ImGui::Separator();

            // Special entities
            if (ImGui::BeginMenu("Player")) {
              using schizo::editor::PlayerTemplate;
              for (PlayerTemplate pt : {PlayerTemplate::FirstPerson, PlayerTemplate::ThirdPerson, PlayerTemplate::Shooter,
                                        PlayerTemplate::ActionRpg, PlayerTemplate::Bare})
              if (ImGui::MenuItem(schizo::editor::player_template_name(pt))) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id, pt]() {
                        auto ent = schizo::scene::EntityFactory::CreatePlayer(scene);
                        *created_id = ent ? ent->GetId() : 0;
                        if (ent) editor_state.pending_player_templates.push_back({ent->GetId(), pt});
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Player entity ({})", schizo::editor::player_template_name(pt));
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed Player entity");
                        }
                    },
                    "Create Player"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
              }
              ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Camera")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = schizo::scene::EntityFactory::CreateCamera(scene);
                        *created_id = ent ? ent->GetId() : 0;
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created Camera entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed Camera entity");
                        }
                    },
                    "Create Camera"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            ImGui::Separator();

            // Light sources
            if (ImGui::MenuItem("Directional Light")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = schizo::scene::EntityFactory::CreateDirectionalLight(scene);
                        *created_id = ent ? ent->GetId() : 0;
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created DirectionalLight entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed DirectionalLight entity");
                        }
                    },
                    "Create Directional Light"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            if (ImGui::MenuItem("Global Light")) {
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, &editor_state, created_id]() {
                        auto ent = schizo::scene::EntityFactory::CreateGlobalLight(scene);
                        *created_id = ent ? ent->GetId() : 0;
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created GlobalLight entity");
                    },
                    [scene, &editor_state, created_id]() {
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed GlobalLight entity");
                        }
                    },
                    "Create Global Light"
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            ImGui::Separator();

            if (ImGui::MenuItem("Empty Entity")) {
                auto entity_name = "Entity_" + std::to_string(scene->GetEntityCount());

                // Create undo/redo command for entity creation
                auto created_id = std::make_shared<uint32_t>(0);   // see FindEntityById
                auto create_cmd = std::make_unique<schizo::editor::FunctionCommand>(
                    [scene, entity_name, &editor_state, created_id]() {
                        auto ent = scene->CreateEntity(entity_name);
                        *created_id = ent ? ent->GetId() : 0;
                        editor_state.editor_scene->MarkModified();
                        spdlog::info("Created entity: {}", entity_name);
                    },
                    [scene, entity_name, &editor_state, created_id]() {
                        // By id, not by name: entity names are not unique, and
                        // a rename would otherwise make undo silently no-op.
                        auto ent = FindEntityById(scene, *created_id);
                        if (ent) {
                            scene->RemoveEntity(ent);
                            spdlog::info("Removed entity: {}", entity_name);
                        }
                    },
                    "Create entity: " + entity_name
                );
                editor_state.undo_redo_manager.ExecuteCommand(std::move(create_cmd));
                ImGui::CloseCurrentPopup();
            }

            ImGui::EndPopup();
        }

        ImGui::SameLine();
        ImGui::Text("(%zu entities)", scene->GetEntityCount());
        ImGui::Separator();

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

        // One row: the tree node and everything a row does (select, drag,
        // drop, context menu). Returns TreeNodeEx's result -- true means it
        // pushed, and the caller pops. Children are NOT drawn here; the row
        // list below already holds them in order.
        auto draw_entity_row =
            [&](const std::shared_ptr<schizo::scene::Entity>& entity, bool has_children) -> bool {
                ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen;
                if (!has_children) {
                    flags |= ImGuiTreeNodeFlags_Leaf;
                }
                if (editor_state.selected_entity_id == entity->GetId()) {
                    flags |= ImGuiTreeNodeFlags_Selected;
                }

                // Build display string with name, ID, and active status
                std::string label = entity->GetName() + " (ID: " + std::to_string(entity->GetId()) + ")";
                if (!entity->IsActive()) {
                    label += " [inactive]";
                }

                const float row_y0 = ImGui::GetCursorPosY();
                const bool off = !entity->IsActiveInHierarchy();   // itself or something above it
                if (off) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                bool node_open = ImGui::TreeNodeEx((void*)(intptr_t)entity->GetId(), flags, "%s", label.c_str());
                if (off) ImGui::PopStyleColor();
                hier_row_h = ImGui::GetCursorPosY() - row_y0;

                // Handle selection on click
                if (ImGui::IsItemClicked()) {
                    editor_state.selected_entity_id = entity->GetId();
                    spdlog::debug("Selected entity: {} (ID: {})", entity->GetName(), entity->GetId());
                }

                // DRAG SOURCE - Entity can be dragged to reparent
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None)) {
                    // Store entity ID as payload
                    uint32_t entity_id = entity->GetId();
                    ImGui::SetDragDropPayload("ENTITY_NODE", &entity_id, sizeof(uint32_t));
                    ImGui::Text("Reparenting: %s", entity->GetName().c_str());
                    ImGui::EndDragDropSource();
                }

                // DROP TARGET - Entity can receive other entities as children
                if (ImGui::BeginDragDropTarget()) {
                    if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ENTITY_NODE")) {
                        IM_ASSERT(payload->DataSize == sizeof(uint32_t));
                        uint32_t dragged_entity_id = *(const uint32_t*)payload->Data;

                        // Find and reparent the dragged entity
                        auto dragged = scene->GetEntityById(dragged_entity_id);
                        if (dragged && dragged != entity) {  // Can't parent to self
                            auto old_parent = dragged->GetParent();
                            const uint32_t old_pid = old_parent ? old_parent->GetId() : 0;
                            // Refused (and nothing recorded) when `entity` is a
                            // descendant of `dragged`: dropping a parent onto its
                            // own child used to build a loop and crash the editor.
                            if (dragged->SetParent(entity)) {
                                spdlog::info("Reparented {} to {}", dragged->GetName(), entity->GetName());
                                PushReparentCommand(editor_state, scene, dragged_entity_id,
                                                    old_pid, entity->GetId());
                                editor_state.editor_scene->MarkModified();
                            }
                        }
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
                        ImGui::OpenPopup("Rename Entity");
                    }

                    if (ImGui::MenuItem("Duplicate")) {
                        // Create a copy of this entity
                        auto duplicated = scene->CreateEntity(entity->GetName() + "_copy");
                        auto src_transform = entity->GetTransform();
                        auto dst_transform = duplicated->GetTransform();
                        dst_transform->SetLocalPosition(src_transform->GetLocalPosition());
                        dst_transform->SetLocalRotation(src_transform->GetLocalRotation());
                        dst_transform->SetLocalScale(src_transform->GetLocalScale());

                        // If entity has a parent, set the same parent for the copy
                        if (entity->GetParent()) {
                            duplicated->SetParent(entity->GetParent());
                        }

                        spdlog::info("Duplicated entity: {} -> {}", entity->GetName(), duplicated->GetName());
                        editor_state.editor_scene->MarkModified();
                    }

                    if (ImGui::MenuItem("Create Child")) {
                        auto child = scene->CreateEntity("Child_" + std::to_string(scene->GetEntityCount()));
                        child->SetParent(entity);
                        spdlog::info("Created child entity: {}", child->GetName());
                        editor_state.editor_scene->MarkModified();
                    }

                    ImGui::Separator();

                    if (ImGui::MenuItem("Copy", "Ctrl+C")) {
                        // Copy entity ID to clipboard (simplified copy)
                        spdlog::info("Copied entity: {}", entity->GetName());
                    }

                    ImGui::Separator();

                    bool is_active = entity->IsActive();
                    if (ImGui::MenuItem(is_active ? "Deactivate" : "Activate")) {
                        entity->SetActive(!is_active);
                        spdlog::info("Toggled active state for: {}", entity->GetName());
                        editor_state.editor_scene->MarkModified();
                    }

                    ImGui::Separator();

                    if (ImGui::MenuItem("Delete", "Delete", false)) {
                        PushDeleteEntityCommand(editor_state, scene, entity);
                    }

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

        // Draw only the rows that intersect the panel. Before a row height
        // has been measured, draw the first screenful and measure.
        const size_t n_rows = hier_rows.size();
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
        if (first < last) {
            std::vector<const schizo::scene::Entity*> chain;
            for (auto* a = hier_rows[first].entity->GetParent().get(); a; a = a->GetParent().get())
                chain.push_back(a);
            for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                ImGui::TreePush((void*)(intptr_t)(*it)->GetId());
                ++pushed;
            }
        }
        size_t drawn_to = first;
        for (size_t i = first; i < last; ++i) {
            const HierRow& row = hier_rows[i];
            while (pushed > row.depth) { ImGui::TreePop(); --pushed; }
            flush_hier_skip();
            const bool open = draw_entity_row(row.entity, row.has_children);
            drawn_to = i + 1;
            if (!row.has_children) {             // a Leaf node always reports open
                if (open) ImGui::TreePop();
                continue;
            }
            const bool expect_open = i + 1 < n_rows && hier_rows[i + 1].depth > row.depth;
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

        ImGui::EndChild();
        ImGui::End();
    }
}
