#pragma once

// ============================================================================
// The editor's windows that have a file of their own, and what they use of
// main.cpp. Whatever else is changed there moves out the same way.
// ============================================================================

#include <cstdint>
#include <memory>
#include <string>

struct EditorState;                       // editor_state.h
namespace schizo::scene { class Entity; }

void ShowInspector(EditorState& editor_state);        // inspector_panel.cpp
void ShowSceneHierarchy(EditorState& editor_state);   // hierarchy_panel.cpp
void ShowRenameDialog(EditorState& editor_state);     // hierarchy_panel.cpp, "Rename" in its menu

/// Writes the prefab that is open in the Inspector back to its file. False when that did not
/// work: the changes stay, and ShowNotSaved asks what to do with them.
bool FlushPrefabEdits(EditorState& st);

// ---- asset_drop.cpp ----

/// The path a drag from the asset browser carries, whatever kind of file it is.
std::string accept_any_asset_payload();

/// Does what a file dropped on an object, or on empty space (`target` null), is for.
void apply_asset_drop(EditorState& editor_state,
                      const std::shared_ptr<schizo::scene::Entity>& target,
                      const std::string& path);

// ---- main.cpp ----

/// Opens a scene, and asks first when the open one is not saved.
void OpenScene(EditorState& st, const std::string& path);

/// The system's "Open" dialog for a sound; empty when it was closed.
std::string OpenAudioDialogNative();

/// The asset system's ID for a file's path.
uint64_t AudioGuidFromPath(const std::string& p);
