#pragma once

// ============================================================================
// Prefabs in the editor: an object with all it has and everything below it, as a
// file of its own that can be placed as often as you like. The file has the format
// of a scene (scene_serializer.cpp). A placed one is a copy that follows its file
// (prefab_copies.h).
// ============================================================================

#include "prefab_files.h"

#include <glm/glm.hpp>

#include <memory>
#include <optional>
#include <string>

struct EditorState;                       // editor_state.h
namespace schizo::scene { class Entity; }

/// Saves an object of the open scene as <folder>/<its name>.prefab, or as "Guard (2).prefab"
/// when there is one already. The status line says where it went, or why not. Returns the
/// name of the file, empty when there is none.
std::string SaveAsPrefab(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& object,
                         const std::string& folder = schizo::editor::kPrefabFolder);

/// Places a prefab in the open scene where it was saved, or below `parent`, as one undo
/// step. `on`: it stands on this place of the world instead. False when that did not work; the
/// status line says why.
bool PlacePrefab(EditorState& st, const std::string& path, const std::shared_ptr<schizo::scene::Entity>& parent = nullptr,
                 const std::optional<glm::vec3>& on = std::nullopt);

/// The prefab that is selected in the asset browser, on its stage: a scene of its own, with
/// gameplay components of its own (EditorState::prefab_stage). The Inspector shows it like
/// any object. Call it every frame; the file is read when it is another one than the last
/// time: saved again from the scene, pulled, deleted. False: there is nothing to show.
bool EnsurePrefabStage(EditorState& st);

/// Writes what is on the stage back to its file. False when that did not work: the changes
/// stay on the stage, and ShowNotSaved asks what to do with them.
bool FlushPrefabEdits(EditorState& st);

/// Something on the stage has been changed. That goes to the file at once, or when the mouse
/// is let go: also by Undo, when the Inspector shows something else by now.
void PrefabChanged(EditorState& st);

/// Whether the stage has what is in the file. Not when somebody else has saved it since,
/// and the Inspector has not shown it again.
bool PrefabStageIsCurrent(const EditorState& st);
