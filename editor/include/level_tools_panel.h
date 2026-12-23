#pragma once
// ============================================================================
// level_tools_panel — arrays, scatter, splines and greybox (4.7).
//
// The maths is in level_tools.h and tested there; this is only the surface.
// ============================================================================

#include "level_tools.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace schizo::scene { class Scene; }

namespace schizo::editor {

class ObjectGameplay;
struct SnapSettings;

/// Runs `make`, which adds objects to the scene, as one undo step called `what`;
/// `select`: and selects them (undo_commands.h, AddObjects).
using AddToScene = std::function<void(const std::string& what, const std::function<void()>& make, bool select)>;

/// Draw the panel. Operations act on the entity with `selected_entity_id` and
/// honour `snap`, so placements land on the same grid the gizmo uses -- an
/// array that ignored snapping would need re-aligning by hand, which is the
/// work the tool exists to remove. The copies are full ones (object_copies.h), with
/// the gameplay components that `gameplay` has for them.
void draw_level_tools_panel(bool& open,
                            const std::shared_ptr<schizo::scene::Scene>& scene,
                            uint32_t selected_entity_id,
                            const SnapSettings& snap,
                            Spline& spline,
                            ObjectGameplay* gameplay,
                            const AddToScene& add);

}  // namespace schizo::editor
