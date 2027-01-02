#pragma once

// ============================================================================
// Placed prefabs in the editor (prefab_copies.h has what they do): the section in the
// Inspector, and that open scenes follow when a file is written.
// ============================================================================

#include <memory>

struct EditorState;
namespace schizo::scene { class Entity; }

/// The Inspector's section for an object that belongs to a placed prefab: of which file, what is
/// different on it, and for each of these Reset and Apply. Nothing for another object. True when
/// it has changed something: that has an undo step already.
bool ShowPrefabCopy(EditorState& st, const std::shared_ptr<schizo::scene::Entity>& object);

/// Once a frame: the open scene's copies follow their files. Not during Play; they do so after Stop.
void FollowPrefabs(EditorState& st);
