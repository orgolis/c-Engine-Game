#pragma once
// The player's own arms on the gun, in first person (docs/systems/CHARACTERS.md): a second copy of
// the player's model that stays with the eye. Only its arms are drawn. They are bent so that the
// hands hold the gun where the player's hands hold it seen from outside.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

#include "imported_skinned_actor.h"

namespace schizo::ecs { struct WeaponDef; }
namespace schizo::editor {

class FirstPersonArms {
public:
    /// The arms of the model in `path`, read when it is not the one from before. False when there
    /// is no such model, or no right hand with an arm above it in it: the gun is drawn alone.
    bool use(const std::string& path, gws::renderer::gpu::VulkanDevice* device, gws::renderer::gpu::MaterialPool* pool, gws::renderer::gpu::TextureManager* textures);

    /// Its clip for the way `gun` is held, `dt` seconds on. `clips` is the player's list of them.
    void animate(const ecs::WeaponDef& gun, const std::string& clips, bool fired, bool reload_started, float dt);

    /// Puts the hands on the gun as this frame draws it. `eye` is the camera's place in the world.
    /// `say_where` writes the arms, as the eye sees them, to the log (GWS_TEST_LOG_ARMS).
    void hold(const ecs::WeaponDef& gun, const ImportedSkinnedActor& drawn, const glm::mat4& eye, bool say_where = false);

    ImportedSkinnedActor* actor() const { return actor_.get(); }
    void clear() { *this = FirstPersonArms{}; }

private:
    struct Arm {
        int upper = -1, fore = -1, hand = -1;
    };

    std::unique_ptr<ImportedSkinnedActor> actor_;
    std::string          path_, held_;   // held_: the gun and how it is held that the clips are for
    bool                 tried_ = false;
    bool                 waiting_ = false;      // its file is being read
    int                  aim_ = -1, fire_ = -1, reload_ = -1;
    int                  head_ = -1;
    Arm                  right_, left_;
};

}  // namespace schizo::editor
