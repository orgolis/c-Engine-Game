#pragma once

// ============================================================================
// SceneDraws -- the scene's objects as a list of draws, for every frame.
//
// A map has tens of thousands of objects, and nearly all of them are what they were a
// frame ago. So the list stays from one frame to the next, and with it what was found out
// about each object: its place, its model, its material. Only an object that changed is
// looked at again and gets its part of the list written anew. (Looking up the models and
// the materials of 36,000 houses by their names took 13 ms in every frame.)
//
// What is kept, and what says that it is old:
//   the object     Entity::ContentStamp: what it is, its parts, whether it is on
//   its place      Transform::ChangeStamp and WorldStamp. EcsSceneBridge has worked it out
//   its model      AssetMeshCache::Model is a place that stays. It is empty while the file is
//                  read, and again when the file has changed. AssetMeshCache::changes()
//   its material   MaterialAssetCache::File has a version. MaterialAssetCache::changes().
//                  MaterialGpuCache::Held keeps the one on the card from being freed
//   how far off    what is seen only up to a distance (MeshRendererComponent::GetMaxViewDistance)
//                  is measured in every frame, and has no draws while it is farther away
//   terrains       are asked in every frame. Their pieces come and go with the camera, so they
//                  are not in the kept list, but put in between when it is handed over
//
// GWS_DRAW_FULL=1 keeps nothing, and so does not know what moved (moves()). GWS_DRAW_VERIFY=1 also makes the list from nothing and
// says when the two are not the same.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

namespace schizo::scene { class Scene; class Entity; }
namespace gws::renderer::gpu { struct DrawItem; class VulkanDevice; class MaterialPool; class TextureManager; }

namespace schizo::editor {

struct PrimitiveMeshCache;
class MaterialGpuCache;
class MaterialAssetCache;
class AssetMeshCache;
class TerrainMeshes;
class TerrainMaterials;
class EcsSceneBridge;

class SceneDraws {
public:
    /// Where everything comes from. The same ones every time.
    struct From {
        const PrimitiveMeshCache&           shapes;
        MaterialGpuCache&                   materials;
        AssetMeshCache&                     models;
        const TerrainMeshes&                terrains;
        const TerrainMaterials&             terrain_materials;
        MaterialAssetCache&                 files;            ///< .mat
        const EcsSceneBridge*               ecs;              ///< where things stand; none: each is asked itself
        gws::renderer::gpu::VulkanDevice*   device;
        gws::renderer::gpu::MaterialPool*   pool;
        gws::renderer::gpu::TextureManager* textures;
        glm::vec3                           eye{0.0f};        ///< the camera, for what is seen only up to a distance
    };

    explicit SceneDraws(bool guest = false);      ///< a guest is handed to needs_too() of another one
    ~SceneDraws();
    SceneDraws(const SceneDraws&) = delete;
    SceneDraws& operator=(const SceneDraws&) = delete;

    /// The lists for this frame, in the order of the scene; what was in them is gone.
    /// `through`: what is seen through, `solid`: the rest.
    void build(const std::shared_ptr<schizo::scene::Scene>& scene, const From& from,
               std::vector<gws::renderer::gpu::DrawItem>& solid, std::vector<gws::renderer::gpu::DrawItem>& through);

    /// Another list, drawn beside this one (the prefab in the Inspector): its models are wanted too.
    /// Said before each build(); none: null. `at`: where it is drawn.
    void needs_too(const SceneDraws* other, const glm::mat4& at) { beside_ = other; beside_at_ = at; }

    /// Lets go of everything. Before the caches do.
    void clear();

    /// What moved since the list before, by DrawItem::moved: the matrix that takes a point of
    /// it (in the world, now) to where that point was then. [0] is for all that stands still.
    /// Who adds draws of its own to the list (a character) adds its way here, until the next build().
    const std::vector<glm::mat4>& moves() const { return moves_; }
    std::vector<glm::mat4>&       moves() { return moves_; }

    /// How many objects build() has looked at the last time.
    size_t looked_at() const { return changed_.size(); }

private:
    struct Known;      // what is known of one object
    struct Part {      // of the scene's objects, for one thread
        std::vector<uint32_t> changed, strays, terrains;
        uint32_t solid = 0, through = 0;      // where its draws begin
    };

    struct Limit {     // an object that is seen only up to a distance
        glm::vec3 min, max;                   // its box in the world
        float     distance;
        uint32_t  which;                      // of the scene's objects
        bool      away(const glm::vec3& eye) const;
    };

    using Entities = std::vector<std::shared_ptr<schizo::scene::Entity>>;
    void forget();
    void make(const schizo::scene::Scene& scene, const From& from, bool full);
    bool line_up(const Entities& ents);
    void look_at_changed(const Entities& ents, const From& from);
    void look(const schizo::scene::Entity* e, const From& from, bool only_place, Known& k) const;
    void list_moves();
    bool find(const schizo::scene::Entity& e, const From& from, Known& k);
    bool measure(const Entities& ents, const From& from, bool anew);
    void ground(const schizo::scene::Entity& e, const From& from, Known& k);
    void tell_users(const Entities& ents, const From& from);
    void put_all();
    void put(const Known& k);
    void hand_over(std::vector<gws::renderer::gpu::DrawItem>& solid, std::vector<gws::renderer::gpu::DrawItem>& through) const;

    std::vector<Known>                             known_;
    std::vector<uint32_t>                          at_, next_at_;    // where in known_ the scene's objects are, in its order
    std::vector<const schizo::scene::Entity*>      of_, next_of_;    // whose
    std::vector<uint32_t>                          free_;            // places in known_
    std::vector<Part>                              parts_;
    std::vector<uint32_t>                          changed_;         // objects looked at in this frame
    std::vector<uint32_t>                          strays_;          // and in every frame: what the ECS does not know,
    std::vector<uint32_t>                          terrains_;        // and these
    std::vector<Limit>                             limits_;
    std::vector<uint32_t>                          again_too_;      // whose model came or went
    std::vector<glm::mat4>                         moves_{glm::mat4(1.0f)};
    std::vector<uint32_t>                          moving_;          // whose those are; before make(): of the frame before
    std::vector<gws::renderer::gpu::DrawItem>      solid_, through_; // without the terrains
    const SceneDraws*                              beside_ = nullptr;
    glm::mat4                                      beside_at_{1.0f};
    bool                                           guest_ = false;  // build(): somebody else says which models are wanted
    const schizo::scene::Scene*                    scene_ = nullptr;
    const EcsSceneBridge*                          ecs_ = nullptr;
    uint64_t                                       looked_ = 0;      // Transform::ChangeStampCounter() when it was last looked
    uint64_t                                       models_epoch_ = 0, files_epoch_ = 0;
    uint64_t                                       models_ = 0, files_ = 0;      // their changes() then
    bool                                           again_ = false;  // the card had no memory for a material
    std::unique_ptr<SceneDraws>                    twin_;            // GWS_DRAW_VERIFY
};

}  // namespace schizo::editor
