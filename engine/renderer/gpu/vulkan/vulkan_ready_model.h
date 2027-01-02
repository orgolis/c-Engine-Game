#pragma once

// ============================================================================
// ReadyModel: a model in main memory, as the graphics card will have it
// ============================================================================
//
// Every kind of model file ends here, on a worker: points with their tangents, all levels of
// detail, clusters, decoded pictures, the numbers of the materials. What is left to do is a copy.
//
//   make_ready     on a worker    clusters and pictures: what is the same for every kind of file
//   put_on_card    on a worker    buffers and pictures, and their contents into a batch
//   finish_scene   with the device's owner   materials and draws. Nothing waits for the card
// ============================================================================

#include "card_vertex.h"
#include "vulkan_gltf_loader.h"          // Scene
#include "vulkan_scene_material.h"
#include "vulkan_scene_mesh.h"
#include "vulkan_texture_manager.h"      // ReadyPicture

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace gws::renderer::gpu {

class UploadBatch;

struct ReadyMesh {
    std::vector<SceneVertex> vertices;                 ///< while it is made; empty once it is packed
    std::vector<CardVertex>  card;                     ///< as the card has them (pack)
    std::vector<schizo::assets::VertexColor> colors;   ///< one for each vertex, or none
    std::vector<uint32_t>    indices;
    std::vector<Submesh>     submeshes;
    bool                     double_sided = false;

    size_t points() const { return card.empty() ? vertices.size() : card.size(); }
    /// The last step: nothing asks for more than the card has from now on.
    void pack();
};

struct ReadyModel {
    struct Look {
        MaterialUniforms numbers;
        /// Its pictures, -1 for none: colour, normals, metal and roughness, shade, glow.
        std::array<int, 5> pictures{-1, -1, -1, -1, -1};
        bool blend = false;
        std::string name;                 ///< in the model's file; "": none
    };
    struct Draw {
        uint32_t  mesh = 0, part = 0;
        int       look = -1;              ///< -1: none
        glm::mat4 at{1.0f};
        bool      blend = false;
    };
    std::vector<ReadyMesh>    meshes;     ///< (one without triangles only keeps its place)
    std::vector<ReadyPicture> pictures;
    std::vector<Look>         looks;
    std::vector<Draw>         draws;
    bool alone = true;                    ///< its file holds everything but the pictures

    uint64_t bytes_on_card() const;
    uint64_t triangles() const;           ///< of the finest level
    /// Can this picture be shown? Known after make_ready.
    bool has_picture(int i) const { return i >= 0 && i < static_cast<int>(pictures.size()) && pictures[i].usable(); }
};

/// The pictures that lie in files of their own, by the texture manager when there is one. A
/// picture that is not usable afterwards is taken out of the looks.
void read_pictures(ReadyModel& model, const TextureManager* textures);
/// The clusters of all meshes (Mesh::make_meshlets).
void make_clusters(ReadyModel& model);

/// Meshes and pictures for `scene`, their contents in the batch. False: there is no memory. Then
/// `scene` has a part of them, and the batch has to be dropped before they go.
bool put_on_card(const ReadyModel& model, VulkanDevice* device, UploadBatch& batch, Scene& scene);

/// The rest: shared pictures, materials and draws. `replaced`: pictures that somebody else has
/// brought meanwhile. They have to live as long as the batch.
bool finish_scene(const ReadyModel& model, MaterialPool* pool, TextureManager* textures, Scene& scene,
                  std::vector<std::shared_ptr<Texture>>& replaced);

/// Both, at once and waiting for the card. Null: that was not possible.
std::unique_ptr<Scene> build_scene(const ReadyModel& model, VulkanDevice* device, MaterialPool* pool, TextureManager* textures);

}  // namespace gws::renderer::gpu
