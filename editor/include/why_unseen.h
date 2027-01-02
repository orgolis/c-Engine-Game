#pragma once

// ============================================================================
// "Why can I not see this?": goes through everything that can keep an object off the picture,
// in the order in which it is usually found, and says for each that is true what would end it.
// ============================================================================

#include <glm/glm.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace schizo::scene { class Entity; class Scene; }

namespace schizo::editor {

class ViewportCamera;

struct Unseen {
    std::string why;                                       // "It is switched off."
    std::string button;                                    // "Switch On"; empty: there is nothing to press
    /// What the button does: to an object (an undo step of it), to the scene or to the camera.
    std::shared_ptr<scene::Entity>                  object;
    std::function<void(scene::Entity&)>             change;
    std::function<void(const std::shared_ptr<scene::Scene>&)> add;      // something new
    std::function<void(ViewportCamera&)>            look;
};

/// `aspect`: width by height of the picture. Empty: nothing that it knows of is in the way.
std::vector<Unseen> why_unseen(const std::shared_ptr<scene::Scene>& scene, const std::shared_ptr<scene::Entity>& object,
                               const ViewportCamera& camera, float aspect);

}  // namespace schizo::editor
