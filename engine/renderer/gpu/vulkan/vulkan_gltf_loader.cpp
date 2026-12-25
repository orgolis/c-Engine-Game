/**
 * @file vulkan_gltf_loader.cpp
 * @brief glTF loader implementation using the in-tree mini-tinygltf and
 *        stb_image. Static meshes: a model with bones is shown as it was
 *        bound to them (skinned_gltf_loader.h moves it). No sparse accessors.
 */

#include "vulkan_gltf_loader.h"
#include "vulkan_device.h"
#include "vulkan_scene_mesh.h"
#include "vulkan_scene_material.h"
#include "vulkan_texture.h"
#include "vulkan_texture_manager.h"

#include "gltf_material.h"
#include "two_sided.h"
#include "../../include/mesh_tangents.h"
#include "tinygltf.hpp"
#include <stb_image.h>

#include <spdlog/spdlog.h>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <cstdint>

namespace gws::renderer::gpu {

Scene::~Scene() = default;

namespace {

// Given a glTF image entry, decode its pixels via stb_image and return
// (rgba_pixels, width, height). On success, caller MUST `stbi_image_free`.
struct DecodedImage {
    stbi_uc* pixels = nullptr;
    int      width  = 0;
    int      height = 0;
};

DecodedImage decode_glb_image(const tinygltf::Model& model,
                              const tinygltf::Image& img) {
    DecodedImage out;
    int comp = 0;

    if (img.bufferView >= 0 && img.bufferView < (int)model.bufferViews.size()) {
        // Embedded in a glTF buffer view (common with .glb).
        const auto& view = model.bufferViews[img.bufferView];
        if (view.buffer < 0 || view.buffer >= (int)model.buffers.size()) return out;
        const auto& buf  = model.buffers[view.buffer];
        if (view.byteOffset < 0 || view.byteLength < 0 ||
            static_cast<size_t>(view.byteOffset) + view.byteLength > buf.data.size()) return out;

        const uint8_t* src = buf.data.data() + view.byteOffset;
        out.pixels = stbi_load_from_memory(src, view.byteLength,
                                           &out.width, &out.height, &comp,
                                           STBI_rgb_alpha);
    }

    if (!out.pixels) {
        spdlog::warn("glTF: failed to decode image '{}': {}", img.name,
                     stbi_failure_reason() ? stbi_failure_reason() : "(no reason)");
    }
    return out;
}

// glTF wrap mode (GL enum) → Vulkan address mode.
VkSamplerAddressMode gltf_wrap(int mode) {
    switch (mode) {
        case 33071: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;    // CLAMP_TO_EDGE
        case 33648: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;  // MIRRORED_REPEAT
        case 10497: default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;  // REPEAT
    }
}

// glTF min filter (GL enum) → (Vulkan min filter, mipmap mode). glTF encodes
// both the minification filter and the mip filter in one enum.
void gltf_min_filter(int mode, VkFilter& out_filter, VkSamplerMipmapMode& out_mip) {
    switch (mode) {
        case 9728: out_filter = VK_FILTER_NEAREST; out_mip = VK_SAMPLER_MIPMAP_MODE_NEAREST; break; // NEAREST
        case 9729: out_filter = VK_FILTER_LINEAR;  out_mip = VK_SAMPLER_MIPMAP_MODE_NEAREST; break; // LINEAR
        case 9984: out_filter = VK_FILTER_NEAREST; out_mip = VK_SAMPLER_MIPMAP_MODE_NEAREST; break; // NEAREST_MIPMAP_NEAREST
        case 9985: out_filter = VK_FILTER_LINEAR;  out_mip = VK_SAMPLER_MIPMAP_MODE_NEAREST; break; // LINEAR_MIPMAP_NEAREST
        case 9986: out_filter = VK_FILTER_NEAREST; out_mip = VK_SAMPLER_MIPMAP_MODE_LINEAR;  break; // NEAREST_MIPMAP_LINEAR
        case 9987: out_filter = VK_FILTER_LINEAR;  out_mip = VK_SAMPLER_MIPMAP_MODE_LINEAR;  break; // LINEAR_MIPMAP_LINEAR
        default:   out_filter = VK_FILTER_LINEAR;  out_mip = VK_SAMPLER_MIPMAP_MODE_LINEAR;  break;
    }
}

// A mesh of the file, ready to be uploaded. Without triangles it is empty.
struct MeshData {
    std::vector<SceneVertex> vertices;
    std::vector<schizo::assets::VertexColor> colors;   // one for each vertex, or none
    std::vector<uint32_t>    indices;
    std::vector<Submesh>     submeshes;   // one for each primitive with triangles
};

MeshData mesh_data(const tinygltf::Model& model, const tinygltf::Mesh& mesh, size_t& parts_without_triangles) {
    MeshData out;
    for (const auto& prim : mesh.primitives) {
        const tinygltf::Model::Shape shape = model.ShapeOf(prim);
        if (shape.corners.empty()) { ++parts_without_triangles; continue; }

        std::vector<SceneVertex> points(shape.points());
        for (size_t i = 0; i < points.size(); ++i) {
            SceneVertex& v = points[i];
            v.position = glm::make_vec3(&shape.position[i * 3]);
            v.normal   = glm::make_vec3(&shape.normal[i * 3]);
            v.uv       = shape.uv.empty() ? glm::vec2(0.0f) : glm::make_vec2(&shape.uv[i * 2]);
            v.tangent  = shape.tangent.empty() ? glm::vec4(1.0f, 0.0f, 0.0f, 1.0f) : glm::make_vec4(&shape.tangent[i * 4]);
        }
        std::vector<uint32_t> corners = shape.corners;
        std::vector<uint32_t> copies;
        if (shape.tangent.empty()) gws::renderer::generate_tangents(points, corners, &copies);
        schizo::assets::add_vertex_colors(out.colors, out.vertices.size(), shape.points(), shape.color, copies);

        Submesh sm{};
        // One past the file's materials: the plain one, for a part that names none.
        sm.material_index = prim.material >= 0 && prim.material < static_cast<int>(model.materials.size())
                            ? static_cast<uint32_t>(prim.material) : static_cast<uint32_t>(model.materials.size());
        // LOD 0 = the source primitive. `Mesh::generate_lods` (below) appends
        // decimated tiers in place.
        MeshLod lod0{};
        lod0.index_offset = static_cast<uint32_t>(out.indices.size());
        lod0.index_count  = static_cast<uint32_t>(corners.size());
        sm.lods.push_back(lod0);
        out.submeshes.push_back(std::move(sm));

        // Several primitives share one vertex buffer.
        const uint32_t base = static_cast<uint32_t>(out.vertices.size());
        out.indices.reserve(out.indices.size() + corners.size());
        for (const uint32_t corner : corners) out.indices.push_back(base + corner);
        out.vertices.insert(out.vertices.end(), points.begin(), points.end());
    }

    // Two sides are said of nearly everything Blender writes: which parts are closed bodies,
    // whose backs no one sees?
    std::vector<bool> open;
    bool              two_sided = false;
    for (const Submesh& part : out.submeshes) {
        if (part.material_index >= model.materials.size()) { open.push_back(false); continue; }
        const MaterialUniforms m = gltf_material(model.materials[part.material_index], false);
        open.push_back(see_through(m));
        two_sided |= m.two_sided();
    }
    if (two_sided) mark_closed_parts(out.vertices, out.indices, out.submeshes, open);

    if (!out.colors.empty()) out.colors.resize(out.vertices.size(), schizo::assets::kWhiteCorner);   // parts after it without any

    // Generate 3 progressively-decimated LODs per submesh. They switch by how big
    // the mesh looks (0.9.5): at 16, 40 and 90 times its bounding radius -- a
    // tier at a little over 10%, 4% and 2% of a 60-degree view's height. The
    // fixed 5 / 15 / 30 m before halved a soldier's triangles 5 m away and
    // dropped a building to a tenth of them at 30. The player's detail distance
    // scales all of them (Mesh::set_lod_distance_scale). Skip generation for very
    // small meshes (meshopt has nothing to simplify).
    if (out.vertices.size() >= 24 && out.indices.size() >= 64) {
        glm::vec3 lo(1e30f), hi(-1e30f);
        for (const SceneVertex& v : out.vertices) { lo = glm::min(lo, v.position); hi = glm::max(hi, v.position); }
        const float radius = std::max(0.25f, 0.5f * glm::length(hi - lo));
        Mesh::generate_lods(out.vertices, out.indices, out.submeshes, {0.50f, 0.25f, 0.10f},
                            {16.0f * radius, 40.0f * radius, 90.0f * radius}, out.colors);
    }
    return out;
}

// The same mesh for a node that mirrors it: a mirror turns the corners of every
// triangle round, so they are turned back here -- the renderer leaves out what
// is turned away from it. The picture's up is mirrored too.
MeshData mirrored(const MeshData& mesh) {
    MeshData out = mesh;
    for (size_t i = 0; i + 2 < out.indices.size(); i += 3) std::swap(out.indices[i + 1], out.indices[i + 2]);
    for (SceneVertex& v : out.vertices) v.tangent.w = -v.tangent.w;
    for (Submesh& part : out.submeshes) part.corners_turned = !part.corners_turned;
    return out;
}

} // namespace

// Parse only. No device, no Vulkan call, nothing thread-affine -- which is what
// lets a big .glb be read on a worker while the editor keeps drawing. The points,
// their tangents and the coarser LOD tiers are made here too: build() uploads.
struct ParsedGltfModel {
    tinygltf::Model       model;
    std::vector<MeshData> meshes;   // the file's, then the mirrored ones; only what is shown
    struct Placed {
        int       mesh = 0;
        glm::mat4 at{1.0f};
    };
    std::vector<Placed>   placed;   // everything the file shows, in the nodes' order
};

std::shared_ptr<ParsedGltfModel> GltfLoader::parse(const std::string& path) {
    if (!std::filesystem::exists(path)) {
        spdlog::error("GltfLoader::parse: file not found: {}", path);
        return nullptr;
    }
    auto out = std::make_shared<ParsedGltfModel>();
    tinygltf::Model& model = out->model;
    tinygltf::TinyGLTF loader;
    std::string err, warn;
    bool ok = false;
    const std::string ext = std::filesystem::path(path).extension().string();
    if (ext == ".glb" || ext == ".GLB") {
        ok = loader.LoadBinaryFromFile(&model, &err, &warn, path);
    } else {
        ok = loader.LoadASCIIFromFile(&model, &err, &warn, path);
    }
    if (!ok) {
        spdlog::error("GltfLoader::parse({}): {}", path, err);
        return nullptr;
    }
    if (!warn.empty()) spdlog::warn("GltfLoader::parse({}): {}", path, warn);

    std::map<int, int> ours[2];   // the file's mesh -> its place in `meshes`; [1]: mirrored
    size_t parts_without_triangles = 0;
    for (const auto& p : model.PlacedMeshes()) {
        const int mirror = p.mirrored() ? 1 : 0;
        auto [it, fresh] = ours[mirror].try_emplace(p.mesh, static_cast<int>(out->meshes.size()));
        if (fresh) {
            const auto other = ours[1 - mirror].find(p.mesh);
            MeshData mesh = other != ours[1 - mirror].end() ? mirrored(out->meshes[other->second])
                                                            : mesh_data(model, model.meshes[p.mesh], parts_without_triangles);
            if (mirror == 1 && other == ours[0].end()) mesh = mirrored(mesh);
            out->meshes.push_back(std::move(mesh));
        }
        out->placed.push_back({it->second, glm::make_mat4(p.place.data())});
    }
    if (parts_without_triangles > 0)
        spdlog::warn("GltfLoader: {}: {} part(s) have no triangles, or the file is cut off", path, parts_without_triangles);
    return out;
}

std::vector<SceneVertex> GltfLoader::corners(const ParsedGltfModel& parsed) {
    std::vector<SceneVertex> out;
    for (const auto& p : parsed.placed) {
        const MeshData& mesh = parsed.meshes[p.mesh];
        const glm::mat3 turn(p.at), normals = glm::transpose(glm::inverse(turn));
        for (const Submesh& part : mesh.submeshes)
            for (uint32_t i = 0; i < part.lods[0].index_count; ++i) {
                SceneVertex v = mesh.vertices[mesh.indices[part.lods[0].index_offset + i]];
                v.position = glm::vec3(p.at * glm::vec4(v.position, 1.0f));
                v.normal   = glm::normalize(normals * v.normal);
                v.tangent  = glm::vec4(glm::normalize(turn * glm::vec3(v.tangent)), v.tangent.w);
                out.push_back(v);
            }
    }
    return out;
}

std::vector<glm::vec4> GltfLoader::corner_colors(const ParsedGltfModel& parsed, size_t lod) {
    std::vector<glm::vec4> out;
    for (const auto& p : parsed.placed) {
        const MeshData& mesh = parsed.meshes[p.mesh];
        for (const Submesh& part : mesh.submeshes) {
            const MeshLod& tier = part.lods[std::min(lod, part.lods.size() - 1)];
            for (uint32_t i = 0; i < tier.index_count; ++i) {
                const uint32_t v = mesh.indices[tier.index_offset + i];
                const auto& c = v < mesh.colors.size() ? mesh.colors[v] : schizo::assets::kWhiteCorner;
                out.push_back(glm::vec4(c[0], c[1], c[2], c[3]) / 65535.0f);
            }
        }
    }
    return out;
}

std::vector<GltfLoader::PartSides> GltfLoader::part_sides(const ParsedGltfModel& parsed) {
    std::vector<PartSides> out;
    for (const auto& p : parsed.placed)
        for (const Submesh& part : parsed.meshes[p.mesh].submeshes)
            out.push_back({part.material_index < parsed.model.materials.size() &&
                               gltf_material(parsed.model.materials[part.material_index], false).two_sided(),
                           part.closed, part.corners_turned});
    return out;
}

std::unique_ptr<Scene> GltfLoader::load(VulkanDevice* device,
                                        MaterialPool* material_pool,
                                        const std::string& path,
                                        TextureManager* textures) {
    auto parsed = parse(path);
    if (!parsed) return nullptr;
    return build(device, material_pool, path, parsed, textures);
}

// Everything that touches the device. Must run on the thread that owns it --
// which is why the async path hands the parsed model back and calls this from
// the task completion callback, not from the worker.
std::unique_ptr<Scene> GltfLoader::build(VulkanDevice* device,
                                         MaterialPool* material_pool,
                                         const std::string& path,
                                         const std::shared_ptr<ParsedGltfModel>& parsed,
                                         TextureManager* textures) {
    if (!device) {
        spdlog::error("GltfLoader::build: null device");
        return nullptr;
    }
    if (!parsed) return nullptr;
    tinygltf::Model& model = parsed->model;

    const std::string gltf_dir = path.substr(0, path.find_last_of("/\\") + 1);   // with its slash; UTF-8

    auto scene = std::make_unique<Scene>();

    // 1) Build one Texture per glTF *texture* (image + sampler), decided per
    //    usage: baseColor/emissive are sRGB, normal/MR/occlusion are linear.
    //    (The same image referenced by two textures with different sampler or
    //    colour space yields two GPU textures — correct, if rare.)

    // 1a) Classify each texture index's colour space by scanning materials.
    std::vector<bool> tex_is_srgb(model.textures.size(), false);
    auto mark_srgb = [&](int ti) {
        if (ti >= 0 && ti < (int)tex_is_srgb.size()) tex_is_srgb[ti] = true;
    };
    for (const auto& gm : model.materials) {
        mark_srgb(gm.pbrMetallicRoughness.baseColorTexture.index);
        mark_srgb(gm.emissiveTexture.index);
        // normalTexture / metallicRoughnessTexture / occlusionTexture stay linear.
    }

    // 1b) Build a SamplerDesc from a glTF sampler index (defaults when -1).
    auto sampler_desc_for = [&](int sampler_index) -> SamplerDesc {
        SamplerDesc d;
        d.max_anisotropy = 16.0f;  // clamped to device limit by the cache
        if (sampler_index >= 0 && sampler_index < (int)model.samplers.size()) {
            const auto& s = model.samplers[sampler_index];
            d.address_u = gltf_wrap(s.wrapS);
            d.address_v = gltf_wrap(s.wrapT);
            d.address_w = d.address_u;
            d.mag_filter = (s.magFilter == 9728) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
            gltf_min_filter(s.minFilter, d.min_filter, d.mipmap_mode);
        }
        return d;
    };

    // 1c) Upload each glTF texture.
    scene->textures.resize(model.textures.size());
    for (size_t ti = 0; ti < model.textures.size(); ++ti) {
        const auto& gt = model.textures[ti];
        if (gt.source < 0 || gt.source >= (int)model.images.size()) continue;
        const tinygltf::Image& img = model.images[gt.source];
        const bool        srgb = tex_is_srgb[ti];
        const SamplerDesc sd   = sampler_desc_for(gt.sampler);

        std::shared_ptr<Texture> tex;
        if (!img.uri.empty() && img.bufferView < 0) {
            // A file beside the model. Through the manager when there is one:
            // dedup across scenes, cooked-`.ctex` support, hot reload.
            const std::u8string file = tinygltf::detail::utf8_path(gltf_dir + img.uri).lexically_normal().generic_u8string();
            const std::string p(file.begin(), file.end());
            if (textures) {
                TextureImportSettings st;
                st.srgb     = srgb;
                st.gen_mips = true;
                st.sampler  = sd;
                tex = textures->load(p, st);
                // One that is not there comes back as plain white. As a normal map that
                // tilts every surface: no picture at all is right for each slot.
                if (tex.get() == textures->white()) tex.reset();
            } else {
                tex = Texture::create_from_file(device, p, srgb, /*gen_mips=*/true);
            }
        } else {
            // Inside the model: decode + upload directly, borrowing a cached
            // sampler when a manager is present.
            DecodedImage di = decode_glb_image(model, img);
            if (di.pixels) {
                const VkSampler s = textures ? textures->sampler(sd) : VK_NULL_HANDLE;
                tex = Texture::create_from_pixels(device, di.pixels,
                                                  static_cast<uint32_t>(di.width),
                                                  static_cast<uint32_t>(di.height),
                                                  srgb, /*gen_mips=*/true, s);
                stbi_image_free(di.pixels);
            }
        }
        scene->textures[ti] = std::move(tex);
    }

    // Helper: glTF Texture index → our Texture* (or nullptr).
    auto resolve_tex = [&](int tex_index) -> const Texture* {
        if (tex_index < 0 || tex_index >= (int)scene->textures.size()) return nullptr;
        return scene->textures[tex_index].get();
    };

    // Shared engine-wide defaults for unbound material slots (avoids one 1×1
    // texture + sampler per material). Null when no manager was supplied.
    const Texture* def_white  = textures ? textures->white()  : nullptr;
    const Texture* def_normal = textures ? textures->normal() : nullptr;
    const Texture* def_black  = textures ? textures->black()  : nullptr;

    // 2) Build materials.
    // Track per-material alpha mode so the DrawItems we emit later know
    // whether to route through the forward transparent pass.
    std::vector<bool> material_is_blend;
    material_is_blend.reserve(model.materials.size());
    scene->materials.reserve(model.materials.size());
    for (const auto& gm : model.materials) {
        const MaterialUniforms u = gltf_material(gm, resolve_tex(gm.emissiveTexture.index) != nullptr);
        material_is_blend.push_back(gltf_see_through(gm, u));

        auto mat = Material::create(material_pool, u,
                                    resolve_tex(gm.pbrMetallicRoughness.baseColorTexture.index),
                                    resolve_tex(gm.normalTexture.index),
                                    resolve_tex(gm.pbrMetallicRoughness.metallicRoughnessTexture.index),
                                    resolve_tex(gm.occlusionTexture.index),
                                    resolve_tex(gm.emissiveTexture.index),
                                    def_white, def_normal, def_black);
        scene->materials.push_back(std::move(mat));
    }
    // The plain one, for the parts that name no material.
    const bool some_without = std::any_of(parsed->meshes.begin(), parsed->meshes.end(), [&](const MeshData& m) {
        return std::any_of(m.submeshes.begin(), m.submeshes.end(),
                           [&](const Submesh& s) { return s.material_index >= model.materials.size(); });
    });
    if (some_without) {
        material_is_blend.push_back(false);
        scene->materials.push_back(
            Material::create(material_pool, MaterialUniforms{},
                             nullptr, nullptr, nullptr, nullptr, nullptr,
                             def_white, def_normal, def_black));
    }

    // 3) Upload the meshes. One place for each, null when it has no triangles:
    //    `placed` counts them.
    scene->meshes.reserve(parsed->meshes.size());
    for (const MeshData& m : parsed->meshes)
        scene->meshes.push_back(m.indices.empty() ? nullptr : Mesh::create(device, m.vertices, m.indices, m.submeshes, 0, nullptr, true, m.colors));

    // 4) One draw for each part of every mesh the file shows.
    for (const auto& p : parsed->placed) {
        const Mesh* mesh = scene->meshes[p.mesh].get();
        if (!mesh) continue;
        for (size_t si = 0; si < mesh->submeshes().size(); ++si) {
            const uint32_t material = mesh->submeshes()[si].material_index;
            DrawItem d{};
            d.mesh          = mesh;
            d.material      = scene->materials[material].get();
            d.model         = p.at;
            d.submesh_index = static_cast<uint32_t>(si);
            d.is_blend      = material_is_blend[material];
            scene->draw_items.push_back(d);
        }
    }

    if (scene->draw_items.empty()) {
        spdlog::error("GltfLoader: {}: nothing in it can be drawn", path);
        return nullptr;
    }

    spdlog::info("GltfLoader: loaded {} ({} meshes, {} materials, {} textures, {} draws)",
                 path,
                 scene->meshes.size(), scene->materials.size(),
                 scene->textures.size(), scene->draw_items.size());

    return scene;
}

} // namespace gws::renderer::gpu
