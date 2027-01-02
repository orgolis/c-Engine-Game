#include "vulkan_ready_model.h"

#include "vulkan_texture.h"
#include "vulkan_upload_batch.h"
#include "profiler/profiler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <utility>

namespace gws::renderer::gpu {

uint64_t ReadyModel::bytes_on_card() const {
    uint64_t all = 0;
    for (const ReadyMesh& m : meshes)
        all += sizeof(CardVertex) * m.points() + sizeof(schizo::assets::VertexColor) * std::max<size_t>(m.colors.size(), 1) +
               Mesh::index_size_for(m.points()) * m.indices.size();
    for (const ReadyPicture& p : pictures) all += p.bytes_on_card();
    return all;
}

uint64_t ReadyModel::triangles() const {
    uint64_t all = 0;
    for (const ReadyMesh& m : meshes)
        for (const Submesh& part : m.submeshes) all += part.index_count() / 3;
    return all;
}

void ReadyMesh::pack() {
    if (vertices.empty()) return;
    card.resize(vertices.size());
    std::transform(vertices.begin(), vertices.end(), card.begin(), [](const SceneVertex& v) { return to_card(v); });
    vertices = {};
}

void make_clusters(ReadyModel& model) {
    GWS_PROFILE_ZONE("model.clusters");
    for (ReadyMesh& m : model.meshes) Mesh::make_meshlets(m.vertices, m.indices, m.submeshes);
}

void read_pictures(ReadyModel& model, const TextureManager* textures) {
    GWS_PROFILE_ZONE("model.pictures");
    std::vector<char> used(model.pictures.size(), 0);
    for (const ReadyModel::Look& look : model.looks)
        for (const int p : look.pictures)
            if (p >= 0 && p < static_cast<int>(used.size())) used[static_cast<size_t>(p)] = 1;
    for (size_t i = 0; i < model.pictures.size(); ++i) {
        ReadyPicture& p = model.pictures[i];
        if (!used[i] || p.file.empty() || p.usable()) continue;
        if (textures) {
            textures->read(p);
            continue;
        }
        // Nobody to share it with: only for this model.
        std::ifstream f(std::filesystem::path(std::u8string(p.file.begin(), p.file.end())), std::ios::binary | std::ios::ate);
        std::vector<uint8_t> bytes(f ? static_cast<size_t>(std::max<std::streamoff>(f.tellg(), 0)) : 0);
        f.seekg(0);
        f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (bytes.empty() || !f || !p.decode(bytes.data(), bytes.size())) spdlog::error("The picture '{}' cannot be read", p.file);
    }
    for (ReadyModel::Look& look : model.looks)
        for (int& p : look.pictures)
            if (!model.has_picture(p)) p = -1;
}

bool put_on_card(const ReadyModel& model, VulkanDevice* device, UploadBatch& batch, Scene& scene) {
    GWS_PROFILE_ZONE("model.put");
    batch.reserve(static_cast<size_t>(model.bytes_on_card()) + 64 * (model.meshes.size() * 2 + model.pictures.size()));
    scene.meshes.reserve(model.meshes.size());
    for (const ReadyMesh& m : model.meshes) {
        scene.meshes.push_back(nullptr);
        if (m.indices.empty() || m.points() == 0) continue;
        scene.meshes.back() = m.card.empty() ? Mesh::create(device, m.vertices, m.indices, m.submeshes, 0, &batch, /*bake_meshlets=*/false, m.colors)
                                             : Mesh::create(device, m.card, m.indices, m.submeshes, 0, &batch, m.colors);
        if (!scene.meshes.back()) return false;
        scene.meshes.back()->set_double_sided(m.double_sided);
    }
    scene.textures.reserve(model.pictures.size());
    for (const ReadyPicture& p : model.pictures) {
        scene.textures.push_back(p.shared);
        if (p.shared || p.data.empty()) continue;
        scene.textures.back() = p.make(device, batch);
        // (Blocks that this card cannot read are no lack of memory: the material goes without.)
        if (!scene.textures.back() && p.blocks == VK_FORMAT_UNDEFINED) return false;
    }
    return true;
}

bool finish_scene(const ReadyModel& model, MaterialPool* pool, TextureManager* textures, Scene& scene,
                  std::vector<std::shared_ptr<Texture>>& replaced) {
    for (size_t i = 0; i < scene.textures.size(); ++i) {
        std::shared_ptr<Texture>& t = scene.textures[i];
        const ReadyPicture&       p = model.pictures[i];
        if (!t || p.shared) continue;
        if (!p.file.empty() && textures) {
            auto known = textures->adopt(p, t);
            if (known != t) replaced.push_back(std::exchange(t, std::move(known)));
        } else {
            t->use_sampler(textures ? textures->sampler(p.settings.sampler) : VK_NULL_HANDLE);
        }
    }
    // The shared ones for places without a picture. Without a manager each material makes its own.
    const Texture* white  = textures ? textures->white()  : nullptr;
    const Texture* normal = textures ? textures->normal() : nullptr;
    const Texture* black  = textures ? textures->black()  : nullptr;
    scene.materials.reserve(model.looks.size());
    for (const ReadyModel::Look& look : model.looks) {
        const auto picture = [&](size_t i) -> const Texture* {
            return look.pictures[i] >= 0 ? scene.textures[static_cast<size_t>(look.pictures[i])].get() : nullptr;
        };
        auto m = Material::create(pool, look.numbers, picture(0), picture(1), picture(2), picture(3), picture(4), white, normal, black);
        if (!m) return false;
        scene.materials.push_back(std::move(m));
        scene.material_names.push_back(look.name);
    }
    for (const ReadyModel::Draw& draw : model.draws) {
        const Mesh* mesh = draw.mesh < scene.meshes.size() ? scene.meshes[draw.mesh].get() : nullptr;
        if (!mesh || draw.part >= mesh->submeshes().size()) continue;
        DrawItem d{};
        d.mesh          = mesh;
        d.material      = draw.look >= 0 && draw.look < static_cast<int>(scene.materials.size()) ? scene.materials[static_cast<size_t>(draw.look)].get() : nullptr;
        d.model         = draw.at;
        d.submesh_index = draw.part;
        d.is_blend      = draw.blend;
        scene.draw_items.push_back(d);
    }
    return !scene.draw_items.empty();
}

std::unique_ptr<Scene> build_scene(const ReadyModel& model, VulkanDevice* device, MaterialPool* pool, TextureManager* textures) {
    auto scene = std::make_unique<Scene>();
    std::vector<std::shared_ptr<Texture>> replaced;
    UploadBatch batch(device);
    if (put_on_card(model, device, batch, *scene) && batch.flush() && finish_scene(model, pool, textures, *scene, replaced)) return scene;
    batch.drop();
    return nullptr;
}

}  // namespace gws::renderer::gpu
