#pragma once

// ============================================================================
// The ground of every terrain on the graphics card.
//
// A terrain is drawn in pieces that get coarser with the distance (scene/terrain_tree.h). Once a
// frame, before the draw list is made, frame() looks at what has changed, the place of the eye or
// the ground itself, makes the pieces that are missing, and says for each terrain which ones are
// drawn. They are uploaded with the frame's own commands, so nothing waits for the card.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>

#include "terrain_pieces.h"
#include "vulkan/vulkan_scene_mesh.h"
#include "vulkan/vulkan_upload_batch.h"

namespace schizo::scene {
class Entity;
class Scene;
}

namespace schizo::editor {

class TerrainMeshes {
public:
    using Mesh = gws::renderer::gpu::Mesh;

    /// As many pieces as all terrains together may have. One is up to 0.13 MB of points and triangles,
    /// and another 0.5 MB for the rays. Where there would be more, everything gets coarser.
    static constexpr std::size_t kMost = 1024;
    /// How many new ones there are at least in a frame while the camera moves, if as many are
    /// missing; a quarter of them if that is more, and never more than the second.
    static constexpr std::size_t kSome = 8, kMany = 64;
    /// Above the least, those that have time in a frame are only as many as fit into this.
    static constexpr double kFrameMs = 6.0;
    /// A terrain that has just come begins with so many at most, and gets finer in the frames after.
    static constexpr std::size_t kFirst = 32;

    /// `cmd`: the commands of this frame, not within a render pass. `place`: where a terrain stands.
    void frame(schizo::scene::Scene& scene, gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer cmd,
               const glm::vec3& eye, const std::function<glm::mat4(const schizo::scene::Entity&)>& place);

    /// What this terrain is drawn with. Valid until the next frame().
    const std::vector<const Mesh*>& of(std::uint32_t terrain) const;

    /// Everything at once: only when the card does nothing any more.
    void clear();

    struct Counts {
        std::size_t terrains = 0;     // that are drawn
        std::size_t drawn = 0;        // pieces
        std::size_t missing = 0;      // not made yet, something coarser or finer is drawn there
        std::size_t made = 0;         // in this frame
        float       reach = 1.0f;     // 1: as fine as it should be with a detail distance of 1
    };
    const Counts& counts() const { return counts_; }
    /// In the last frame() the ground was not yet as fine as it should be somewhere.
    bool loading() const { return loading_; }

private:
    using Pieces = schizo::scene::TerrainPieces<std::unique_ptr<Mesh>>;
    struct Ground {
        std::weak_ptr<schizo::scene::TerrainComponent> of;
        Pieces    pieces;
        std::uint64_t version = 0;                       // of the ground that is drawn
        float     size = 0.0f, height_scale = 0.0f;
        bool      holes = false;
        glm::vec3 eye{0.0f};                             // in the terrain's own space
        schizo::scene::TerrainArrival arrival;
        std::uint64_t there = 0, drawn = 0;              // the last frame it was in the scene, and drawn
        std::vector<const Mesh*> meshes;
    };
    struct Job {
        Ground*                             ground;
        const schizo::scene::TerrainComponent* terrain;
        Pieces::Missing                     what;
        std::unique_ptr<Mesh>               mesh;
        bool                                made = false;
    };
    // What a picture that is still being drawn may need.
    struct Gone {
        std::unique_ptr<Mesh>                       mesh;
        gws::renderer::gpu::UploadBatch::Memory memory;
        std::uint64_t                               frame;
    };

    void look(Ground& g, schizo::scene::TerrainComponent& terrain);
    void make(gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer cmd);
    void take_gone(Pieces& pieces);

    std::unordered_map<std::uint32_t, Ground> grounds_;     // by the entity's id
    std::deque<Gone> gone_;
    std::uint64_t    frame_ = 0;
    std::size_t      most_ = kMost;                         // less when the card has no room for them
    int              less_ = 0;                             // schizo::scene::shared_reach
    Counts           counts_;
    double           piece_ms_ = 0.5;                       // what one takes, as it has been lately
    bool             loading_ = false;
    std::vector<Ground*>                    drawn_;         // these keep their memory from frame to frame
    std::vector<schizo::scene::TerrainView> views_;
    std::vector<Pieces::Missing>            missing_;
    std::vector<Job>                        jobs_;
};

}  // namespace schizo::editor
