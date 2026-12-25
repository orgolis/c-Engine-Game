/**
 * @file skinned_gltf_loader.h
 * @brief Import a rigged glTF/GLB (skin + skeleton + animations) into the
 *        engine's CPU animation types + the GPU skinning input format.
 *
 * Produces device-free data: `SkinnedVertex[]` (bind pose, joints remapped to
 * bone ids), indices, per-bone inverse-bind matrices, a `schizo::renderer::
 * Skeleton`, and one `AnimationClip` per glTF animation. The caller builds the
 * GPU `SkinnedMesh` from this (needs a device) and plays a clip on the skeleton
 * each frame, exactly like the procedural SkinnedAnimDemo — but from a real asset.
 *
 * Everything the file shows comes along as one mesh with a part for each material:
 * all its skinned meshes, and the ones that merely hang on a bone (a lens on a gun,
 * a buckle on a belt), which then follow that bone alone.
 *
 * Bones are the skin's joints, and the nodes above them or between them that move
 * something: turned or scaled, as an armature often is, or animated.
 */
#pragma once

#include "vulkan/vulkan_skinned_mesh.h"  // SkinnedVertex
#include "vulkan/vulkan_scene_mesh.h"     // Submesh
#include "vulkan/vulkan_scene_material.h" // MaterialUniforms
#include "skeleton.h"
#include "animation.h"

#include <glm/glm.hpp>
#include <memory>
#include <string>
#include <vector>
#include <cstdint>

namespace gws::renderer::gpu {

/// A decoded image (RGBA8), or empty.
struct LoadedImage {
    std::vector<uint8_t> rgba;
    uint32_t width = 0, height = 0;
    bool empty() const { return rgba.empty(); }
};

/// A material as the asset authored it: its numbers, and which of the model's images it
/// uses (-1: none).
struct LoadedSkinnedMaterial {
    MaterialUniforms look;
    int  base_color         = -1;   // sRGB
    int  metallic_roughness = -1;   // linear: green = roughness, blue = metallic
    int  normal             = -1;   // linear, tangent space
    int  occlusion          = -1;   // linear: red
    int  emissive           = -1;   // sRGB
    bool see_through = false;       // drawn with the see-through surfaces
};

struct LoadedSkinnedModel {
    bool valid = false;
    std::string error;

    std::vector<SkinnedVertex> vertices;      // bind pose; .joints are bone ids
    std::vector<schizo::assets::VertexColor> colors;   // one for each vertex, or none
    std::vector<uint32_t>      indices;
    std::vector<Submesh>       submeshes;     // one for each material, which is materials[material_index]
    std::vector<LoadedSkinnedMaterial> materials;
    std::vector<LoadedImage>   images;        // each picture once, however many materials use it
    std::vector<glm::mat4>     inverse_bind;  // one per bone, indexed by bone id

    std::shared_ptr<schizo::renderer::Skeleton> skeleton;
    int root_bone = 0;   // what carries the body: the joint with no other joint above it
    std::vector<std::shared_ptr<schizo::renderer::AnimationClip>> animations;

    uint32_t bone_count()   const { return skeleton ? skeleton->GetBoneCount() : 0; }
    uint32_t vertex_count() const { return static_cast<uint32_t>(vertices.size()); }
};

/// Load a rigged `.gltf` or `.glb`. On failure returns `{valid=false, error=...}`.
LoadedSkinnedModel load_skinned_gltf(const std::string& path);

} // namespace gws::renderer::gpu
