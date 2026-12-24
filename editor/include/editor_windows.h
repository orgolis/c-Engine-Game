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

// ---- asset_drop.cpp ----

/// The path a drag from the asset browser carries, whatever kind of file it is.
std::string accept_any_asset_payload();

/// Does what a file dropped on an object, or on empty space (`target` null), is for.
void apply_asset_drop(EditorState& editor_state,
                      const std::shared_ptr<schizo::scene::Entity>& target,
                      const std::string& path);

/// The same for a file dropped on the 3D view: for what is under the mouse, not for the selected
/// object. `x` and `y` are counted from the picture's upper left corner.
void drop_on_viewport(EditorState& editor_state, const std::string& path, float x, float y, float width, float height);

// ---- main.cpp ----

/// The system's "Open" dialog for a sound; empty when it was closed.
std::string OpenAudioDialogNative();

/// The asset system's ID for a file's path.
uint64_t AudioGuidFromPath(const std::string& p);
