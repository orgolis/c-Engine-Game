#pragma once

// ============================================================================
// What the ground of every terrain looks like on the graphics card: its paint, and the textures
// and numbers of its layers.
//
// Once a frame, before the draw list is made, frame() looks at what has changed. The paint goes to
// the card with the frame's own commands, and only the part a brush has touched, so nothing waits.
// What is replaced stays until no picture needs it any more.
// ============================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <unordered_map>

#include <glm/glm.hpp>

#include "assets/material_desc.h"
#include "material_pictures.h"
#include "terrain_component.h"
#include "vulkan/vulkan_scene_material.h"
#include "vulkan/vulkan_terrain_material.h"
#include "vulkan/vulkan_texture.h"
#include "vulkan/vulkan_upload_batch.h"

namespace gws::renderer::gpu { class TextureManager; }
namespace schizo::scene { class Scene; }

namespace schizo::editor {

class MaterialAssetCache;

class TerrainMaterials {
public:
    /// Two for each terrain. `ground` is what it is drawn with. Shadows and rays need an ordinary
    /// material and cannot read one with the textures of eight layers; for them there is `plain`:
    /// white, so that nothing is cut out of a shadow, and as rough as ground is, so that a reflection
    /// of it looks about right. Null where it could not be made; the ground is then drawn without
    /// its textures.
    struct Look {
        const gws::renderer::gpu::TerrainMaterial* ground = nullptr;
        const gws::renderer::gpu::Material*        plain  = nullptr;
    };

    /// What it works with. Without `grounds` (a card that cannot have as many textures) there are none.
    struct With {
        gws::renderer::gpu::VulkanDevice&   device;
        gws::renderer::gpu::MaterialPool*   grounds;
        gws::renderer::gpu::MaterialPool*   materials;
        gws::renderer::gpu::TextureManager& textures;
        MaterialAssetCache&                 files;
        /// With it the pictures of the layers are read beside the picture: until they are there the
        /// ground has the look it had, a new one a plain colour. Without, frame() reads them.
        MaterialPictures*                   pictures = nullptr;
    };

    /// `cmd`: the commands of this frame, not within a render pass.
    void frame(schizo::scene::Scene& scene, const With& with, VkCommandBuffer cmd);

    /// Of this terrain. Valid until the next frame().
    Look of(std::uint32_t terrain) const;

    /// The two pictures of its paint, layers 1 to 4 and 5 to 8. Null: there are none yet.
    std::array<const gws::renderer::gpu::Texture*, 2> paint(std::uint32_t terrain) const;

    /// A texture was read again from its file and has another view: bind all of them once more. Only
    /// when the card does nothing.
    void rewrite_textures();

    /// Everything at once: only when the card does nothing any more.
    void clear();

    /// How many bytes of paint the last frame() has sent.
    std::size_t sent() const { return sent_; }

    /// The slope colours and height lines the editor draws over every terrain
    /// (TerrainMaterialUniforms::overlay). x = 0: none.
    static glm::vec4& overlay();

private:
    using Texture = gws::renderer::gpu::Texture;
    template <class T> using PerLayer = std::array<T, schizo::scene::kTerrainLayers>;
    struct Ground {
        std::weak_ptr<schizo::scene::TerrainComponent> of;
        std::array<std::unique_ptr<Texture>, 2>        paint;          // layers 1 to 4, 5 to 8
        PerLayer<std::shared_ptr<Texture>>             colour, normal, metal_rough;      // others may use them too
        std::unique_ptr<gws::renderer::gpu::TerrainMaterial> ground;
        std::unique_ptr<gws::renderer::gpu::Material>        plain;
        std::uint64_t version  = 0;      // of the paint that is on the card
        bool          torn     = false;  // not all of it is
        std::array<PerLayer<std::shared_ptr<MaterialPictures::Coming>>, 3> coming;      // colour, normal, metal_rough
        std::uint64_t wanted   = 0;      // which ones those are
        std::uint64_t textures = 0;      // which ones are bound
        std::uint64_t numbers  = 0;      // and with which numbers
        std::uint64_t there    = 0;      // the last frame the terrain was in the scene
    };
    // What a picture that is still being drawn may need.
    struct Gone {
        std::uint64_t                           frame;
        std::unique_ptr<Ground>                 ground;
        gws::renderer::gpu::UploadBatch::Memory memory;
    };

    void update(Ground& g, std::uint32_t id, schizo::scene::TerrainComponent& terrain, const With& with, gws::renderer::gpu::UploadBatch& batch);
    void send_paint(Ground& g, schizo::scene::TerrainComponent& terrain, const With& with, gws::renderer::gpu::UploadBatch& batch);
    void build(Ground& g, std::uint32_t id, const schizo::scene::TerrainComponent& terrain, const With& with,
               const PerLayer<gws::assets::MaterialDesc>& layers, const gws::renderer::gpu::TerrainMaterialUniforms& numbers);
    bool here(Ground& g, std::uint64_t textures, const With& with, const PerLayer<gws::assets::MaterialDesc>& layers);
    void replace(Ground& g);

    std::unordered_map<std::uint32_t, Ground> grounds_;        // by the entity's id
    std::deque<Gone>         gone_;
    std::unique_ptr<Texture> earth_;                           // the colour of a layer without a texture
    std::uint64_t            frame_ = 0;
    std::size_t              sent_ = 0;
};

}  // namespace schizo::editor
