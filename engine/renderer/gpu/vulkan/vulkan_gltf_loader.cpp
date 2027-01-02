/**
 * @file vulkan_gltf_loader.cpp
 * @brief glTF loader implementation using the in-tree mini-tinygltf and
 *        stb_image. Static meshes: a model with bones is shown as it was
 *        bound to them (skinned_gltf_loader.h moves it). No sparse accessors.
 */

#include "vulkan_gltf_loader.h"
#include "vulkan_device.h"
#include "vulkan_ready_model.h"
#include "vulkan_scene_mesh.h"
#include "vulkan_scene_material.h"
#include "vulkan_texture_manager.h"

#include "gltf_material.h"
#include "two_sided.h"
#include "../../include/mesh_tangents.h"
#include "tinygltf.hpp"
#include "profiler/profiler.h"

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

// The picture inside the file, a PNG or JPG, as dots.
void decode_image(const tinygltf::Model& model, const tinygltf::Image& img, ReadyPicture& out) {
    GWS_PROFILE_ZONE("model.decode");
    if (img.bufferView >= 0 && img.bufferView < static_cast<int>(model.bufferViews.size())) {
        const auto& view = model.bufferViews[img.bufferView];
        if (view.buffer < 0 || view.buffer >= static_cast<int>(model.buffers.size())) return;
        const auto& data = model.buffers[view.buffer].data;
        if (view.byteOffset < 0 || view.byteLength < 0 ||
            static_cast<size_t>(view.byteOffset) + view.byteLength > data.size()) return;
        if (out.decode(data.data() + view.byteOffset, static_cast<size_t>(view.byteLength))) return;
    }
    spdlog::warn("glTF: failed to decode image '{}'", img.name);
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
using MeshData = ReadyMesh;

MeshData mesh_data(const tinygltf::Model& model, const tinygltf::Mesh& mesh, size_t& parts_without_triangles) {
    GWS_PROFILE_ZONE("model.points");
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
        GWS_PROFILE_ZONE("model.lods");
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
    GWS_PROFILE_ZONE("model.parse");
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

bool GltfLoader::peek(const std::string& path, Header& out) {
    tinygltf::Model    model;
    tinygltf::TinyGLTF loader;
    std::string        err, warn;
    loader.without_data = true;
    const std::string ext = std::filesystem::path(path).extension().string();
    if (!(ext == ".glb" || ext == ".GLB" ? loader.LoadBinaryFromFile(&model, &err, &warn, path) : loader.LoadASCIIFromFile(&model, &err, &warn, path))) return false;
    out = Header{};
    glm::vec3 lo(1e30f), hi(-1e30f);
    std::map<std::pair<int, bool>, uint64_t> triangles;      // of the meshes that are counted, [mirrored]
    for (auto& p : model.PlacedMeshes()) {
        // One with bones stands where they put it. How they were bound to it is among the numbers;
        // together the two are nearly nothing in the pose it was made in.
        const bool      bones = p.node >= 0 && model.nodes[p.node].skin >= 0;
        const glm::mat4 at    = bones ? glm::mat4(1.0f) : glm::make_mat4(p.place.data());
        const auto [mesh, fresh] = triangles.try_emplace({p.mesh, p.mirrored()}, 0);
        uint64_t points = 0, corners = 0;
        for (const auto& prim : model.meshes[p.mesh].primitives) {
            const auto position = prim.attributes.find("POSITION");
            if (prim.mode < 4 || prim.mode > 6 || position == prim.attributes.end() || position->second < 0 ||
                position->second >= static_cast<int>(model.accessors.size())) continue;
            const tinygltf::Accessor& a = model.accessors[position->second];
            if (a.count <= 0 || a.minValues.size() < 3 || a.maxValues.size() < 3) return false;
            const float whole = !a.normalized ? 1.0f : a.componentType == 5120 ? 127.0f : a.componentType == 5121 ? 255.0f
                                : a.componentType == 5122 ? 32767.0f : a.componentType == 5123 ? 65535.0f : 1.0f;
            const glm::vec3 least(a.minValues[0], a.minValues[1], a.minValues[2]), most(a.maxValues[0], a.maxValues[1], a.maxValues[2]);
            const AABB box = AABB(least / whole, most / whole).transform(at);
            lo = glm::min(lo, box.min);
            hi = glm::max(hi, box.max);
            const uint64_t listed = prim.indices >= 0 && prim.indices < static_cast<int>(model.accessors.size())
                                    ? static_cast<uint64_t>(std::max(model.accessors[prim.indices].count, 0)) : static_cast<uint64_t>(a.count);
            const uint64_t c = prim.mode == 4 ? listed : listed > 2 ? (listed - 2) * 3 : 0;      // a strip or a fan
            // Without normals the triangles are flat, and few corners are shared.
            const uint64_t n = prim.attributes.count("NORMAL") ? static_cast<uint64_t>(a.count) : std::max<uint64_t>(static_cast<uint64_t>(a.count), c * 2 / 3);
            corners += c;
            points  += n;
            if (fresh) out.bytes += n * (sizeof(CardVertex) + (prim.attributes.count("COLOR_0") ? sizeof(schizo::assets::VertexColor) : 0));
        }
        if (fresh) {
            mesh->second = corners / 3;
            out.bytes += Mesh::index_size_for(points) * (points >= 24 && corners >= 64 ? corners * 37 / 20 : corners);      // with the coarser levels
        }
        out.triangles += mesh->second;
    }
    if (lo.x > hi.x) return false;
    out.box = AABB(lo, hi);
    for (const auto& t : model.textures) {
        if (t.source < 0 || t.source >= static_cast<int>(model.images.size())) continue;
        const int view = model.images[t.source].bufferView;
        // Packed about eight times smaller than on the card, smaller levels and all.
        if (view >= 0 && view < static_cast<int>(model.bufferViews.size())) out.bytes += 8 * static_cast<uint64_t>(std::max(model.bufferViews[view].byteLength, 0));
    }
    return true;
}

std::unique_ptr<ReadyModel> GltfLoader::ready(ParsedGltfModel& parsed, const std::string& path, const TextureManager* textures) {
    const tinygltf::Model& model = parsed.model;
    const std::string gltf_dir = path.substr(0, path.find_last_of("/\\") + 1);   // with its slash; UTF-8
    auto out = std::make_unique<ReadyModel>();
    out->alone = std::all_of(model.buffers.begin(), model.buffers.end(), [](const tinygltf::Buffer& b) { return b.uri.empty(); });
    const auto pictures = [&](const tinygltf::Material& gm) -> std::array<int, 5> {
        return {gm.pbrMetallicRoughness.baseColorTexture.index, gm.normalTexture.index, gm.pbrMetallicRoughness.metallicRoughnessTexture.index,
                gm.occlusionTexture.index, gm.emissiveTexture.index};
    };

    // 1) One picture per glTF *texture* (image + sampler), decided per usage:
    //    baseColor/emissive are sRGB, normal/MR/occlusion are linear. (The same
    //    image referenced by two textures with different sampler or colour space
    //    yields two GPU textures — correct, if rare.)
    std::vector<char> used(model.textures.size(), 0);      // 2: as a colour
    for (const auto& gm : model.materials) {
        const auto p = pictures(gm);
        for (size_t i = 0; i < p.size(); ++i)
            if (p[i] >= 0 && p[i] < static_cast<int>(used.size())) used[p[i]] = i == 0 || i == 4 ? 2 : std::max<char>(used[p[i]], 1);
    }
    out->pictures.resize(model.textures.size());
    for (size_t ti = 0; ti < model.textures.size(); ++ti) {
        const auto& gt = model.textures[ti];
        if (!used[ti] || gt.source < 0 || gt.source >= static_cast<int>(model.images.size())) continue;
        const tinygltf::Image& img = model.images[gt.source];
        ReadyPicture& p = out->pictures[ti];
        p.settings.srgb = used[ti] == 2;
        SamplerDesc& d  = p.settings.sampler;      // 16x anisotropy, clamped to device limit by the cache
        if (gt.sampler >= 0 && gt.sampler < static_cast<int>(model.samplers.size())) {
            const auto& s = model.samplers[gt.sampler];
            d.address_u = gltf_wrap(s.wrapS);
            d.address_v = gltf_wrap(s.wrapT);
            d.address_w = d.address_u;
            d.mag_filter = (s.magFilter == 9728) ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
            gltf_min_filter(s.minFilter, d.min_filter, d.mipmap_mode);
        }
        if (!img.uri.empty() && img.bufferView < 0) {
            // A file beside the model. Through the manager when there is one:
            // dedup across scenes, cooked-`.ctex` support, hot reload.
            const std::u8string file = tinygltf::detail::utf8_path(gltf_dir + img.uri).lexically_normal().generic_u8string();
            p.file = std::string(file.begin(), file.end());
        } else {
            decode_image(model, img, p);
        }
    }

    // 2) The materials. Their alpha mode decides whether a draw goes through the forward
    //    transparent pass.
    for (const auto& gm : model.materials) {
        ReadyModel::Look look;
        look.pictures = pictures(gm);
        out->looks.push_back(look);
    }
    read_pictures(*out, textures);      // one that is not there: no picture at all is right for each slot
    for (size_t i = 0; i < model.materials.size(); ++i) {
        ReadyModel::Look& look = out->looks[i];
        look.numbers = gltf_material(model.materials[i], look.pictures[4] >= 0);
        look.blend   = gltf_see_through(model.materials[i], look.numbers);
        look.name    = model.materials[i].name.empty() ? "Material " + std::to_string(i + 1) : model.materials[i].name;
    }
    // The plain one, for the parts that name no material.
    out->looks.emplace_back();

    // 3) The meshes, and one draw for each part of every mesh the file shows.
    out->meshes = std::move(parsed.meshes);
    parsed.meshes.clear();
    make_clusters(*out);
    bool some_without = false;
    for (const auto& p : parsed.placed) {
        if (p.mesh >= static_cast<int>(out->meshes.size()) || out->meshes[p.mesh].indices.empty()) continue;
        const auto& parts = out->meshes[p.mesh].submeshes;
        for (size_t si = 0; si < parts.size(); ++si) {
            const uint32_t look = parts[si].material_index;
            some_without |= look + 1 == out->looks.size();
            out->draws.push_back({static_cast<uint32_t>(p.mesh), static_cast<uint32_t>(si), static_cast<int>(look), p.at, out->looks[look].blend});
        }
    }
    if (!some_without) out->looks.pop_back();
    if (out->draws.empty()) {
        spdlog::error("GltfLoader: {}: nothing in it can be drawn", path);
        return nullptr;
    }
    return out;
}

std::unique_ptr<Scene> GltfLoader::build(VulkanDevice* device,
                                         MaterialPool* material_pool,
                                         const std::string& path,
                                         const std::shared_ptr<ParsedGltfModel>& parsed,
                                         TextureManager* textures) {
    if (!device) {
        spdlog::error("GltfLoader::build: null device");
        return nullptr;
    }
    const auto model = parsed ? ready(*parsed, path, textures) : nullptr;
    auto       scene = model ? build_scene(*model, device, material_pool, textures) : nullptr;
    if (scene)
        spdlog::info("GltfLoader: loaded {} ({} meshes, {} materials, {} textures, {} draws)", path,
                     scene->meshes.size(), scene->materials.size(), scene->textures.size(), scene->draw_items.size());
    return scene;
}

} // namespace gws::renderer::gpu
