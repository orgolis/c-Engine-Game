#pragma once
// ============================================================================
// timeline_panel — the sequencer's surface (4.4). Model lives in sequence.h.
// ============================================================================

#include <cstdint>
#include <memory>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "document_bar.h"

namespace schizo::scene { class Scene; }

namespace schizo::editor {

class Sequence;

/// Transport state, kept by the caller so it survives the panel being closed.
struct TimelineState {
    float time      = 0.0f;
    bool  playing   = false;
    bool  loop      = true;
    /// Set for one frame when the playhead is dragged. Values are applied while
    /// playing OR scrubbing and at no other time -- a timeline that wrote
    /// transforms every frame would fight the gizmo, and whoever touched the
    /// mouse last would win.
    bool  scrubbing = false;

    /// The picture is seen through the cameras of the sequence. `shown`: now it is, from here
    /// (view_camera); switched off by the caller before the panel is drawn, so a closed one shows none.
    bool      through = false, shown = false;
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    float     fov = 0.0f;

    /// Where the objects stood before the timeline moved them: Stop puts them back.
    struct Before { uint64_t id; glm::vec3 position; glm::quat rotation; glm::vec3 scale; };
    std::vector<Before> before;
};

void draw_timeline_panel(bool& open,
                         Sequence& seq,
                         TimelineState& st,
                         const std::shared_ptr<schizo::scene::Scene>& scene,
                         uint32_t selected_entity_id,
                         float delta_time,
                         DocumentFile* doc = nullptr);

}  // namespace schizo::editor
