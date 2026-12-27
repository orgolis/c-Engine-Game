#include "terrain_materials.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

#include <spdlog/spdlog.h>

#include "assets/material_desc.h"
#include "jobs/job_system.h"
#include "material_asset_cache.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "terrain_layer_material.h"
#include "vulkan/vulkan_texture_manager.h"

namespace schizo::editor {

namespace gpu = gws::renderer::gpu;
using schizo::scene::kSplatChannels;
using schizo::scene::kTerrainLayers;
using schizo::scene::TerrainComponent;

static_assert(kTerrainLayers == gpu::kTerrainMaterialLayers && kSplatChannels == 8);

namespace {

// Frames after which no picture that needs a thing can still be in the making. Two are.
constexpr std::uint64_t kKeep = 8;

std::uint64_t mixed(std::uint64_t h, const void* data, std::size_t bytes) {
    const auto* b = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < bytes; ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}
std::uint64_t mixed(std::uint64_t h, const std::string& s) { return mixed(h, s.c_str(), s.size() + 1); }
constexpr std::uint64_t kSeed = 1469598103934665603ull;

}  // namespace

glm::vec4& TerrainMaterials::overlay() {
    static glm::vec4 o{0.0f, 2.0f, 35.0f, 0.0f};
    return o;
}

void TerrainMaterials::frame(schizo::scene::Scene& scene, const With& with, VkCommandBuffer cmd) {
    ++frame_;
    sent_ = 0;
    while (!gone_.empty() && gone_.front().frame + kKeep < frame_) gone_.pop_front();
    if (!with.grounds) return;

    gpu::UploadBatch batch(&with.device);
    for (const auto& entity : scene.EntitiesWithAny<TerrainComponent>()) {
        const auto terrain = entity ? entity->GetComponent<TerrainComponent>() : nullptr;
        if (!terrain) continue;
        Ground& g = grounds_[entity->GetId()];
        g.there = frame_;
        if (g.of.lock() != terrain) {                    // another one with the same number
            replace(g);
            g.of = terrain;
        }
        if (entity->IsActiveInHierarchy()) update(g, entity->GetId(), *terrain, with, batch);
    }
    for (auto it = grounds_.begin(); it != grounds_.end();) {
        if (it->second.there == frame_) { ++it; continue; }
        replace(it->second);
        it = grounds_.erase(it);
    }
    if (batch.pending() > 0) gone_.push_back({frame_, nullptr, batch.record(cmd)});
}

// Start again with nothing. What was there may still be on its way to the screen.
void TerrainMaterials::replace(Ground& g) {
    auto old = std::make_unique<Ground>(std::exchange(g, Ground{}));
    g.of    = old->of;
    g.there = old->there;
    if (old->paint[0] || old->ground || old->plain) gone_.push_back({frame_, std::move(old), {}});
}

// The part of the paint that has changed. Two pictures have the eight layers, so the bytes of every dot
// are taken apart on the way.
void TerrainMaterials::send_paint(Ground& g, TerrainComponent& terrain, const With& with, gpu::UploadBatch& batch) {
    GWS_PROFILE_ZONE("terrain.paint");
    const auto side = static_cast<std::uint32_t>(terrain.SplatResolution());
    if (g.paint[0] && g.paint[0]->width() != side) replace(g);
    int x0, z0, x1, z1;
    if (!terrain.ConsumeSplatRect(x0, z0, x1, z1) || !g.paint[0] || g.torn) {
        x0 = z0 = 0;
        x1 = z1 = static_cast<int>(side) - 1;
    }
    g.version = terrain.SplatVersion();
    g.torn    = true;                            // until all of it is on its way
    if (!g.paint[0]) {
        // It ends at the terrain's edge: with a sampler that repeats, what is painted at one edge
        // would show at the opposite one.
        gpu::SamplerDesc s;
        s.address_u = s.address_v = s.address_w = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        s.max_anisotropy = 1.0f;
        for (auto& p : g.paint) p = Texture::create_empty(&with.device, side, side, /*srgb=*/false, with.textures.sampler(s));
        if (!g.paint[0] || !g.paint[1]) { g.paint = {}; return; }        // the log has said why
    }
    const std::uint32_t w = static_cast<std::uint32_t>(x1 - x0 + 1), h = static_cast<std::uint32_t>(z1 - z0 + 1);
    std::uint8_t* const low  = batch.stage(*g.paint[0], static_cast<std::uint32_t>(x0), static_cast<std::uint32_t>(z0), w, h);
    std::uint8_t* const high = batch.stage(*g.paint[1], static_cast<std::uint32_t>(x0), static_cast<std::uint32_t>(z0), w, h);
    if (!low || !high) return;
    const std::uint8_t* const from = std::as_const(terrain).Splat().data() + (static_cast<std::size_t>(z0) * side + static_cast<std::size_t>(x0)) * kSplatChannels;
    const auto row = [&](std::size_t z) {
        const std::uint8_t* dot = from + z * side * kSplatChannels;
        for (std::size_t x = 0; x < w; ++x) std::memcpy(low + (z * w + x) * 4, dot + x * kSplatChannels, 4);
        for (std::size_t x = 0; x < w; ++x) std::memcpy(high + (z * w + x) * 4, dot + x * kSplatChannels + 4, 4);
    };
    auto& jobs = gws::jobs::JobSystem::instance();
    if (jobs.initialized() && std::size_t{w} * h > 65536) jobs.parallel_for(0, h, [&row](std::size_t z) { row(z); });
    else for (std::size_t z = 0; z < h; ++z) row(z);
    g.torn = false;
    sent_ += std::size_t{w} * h * kSplatChannels;
}

void TerrainMaterials::update(Ground& g, std::uint32_t id, TerrainComponent& terrain, const With& with, gpu::UploadBatch& batch) {
    if (g.version != terrain.SplatVersion()) send_paint(g, terrain, with, batch);
    if (!g.paint[0]) return;                             // no room for it. The next change tries again

    // What each layer looks like now. Asked every time: a material file that was saved again still has
    // the same name, so the names alone do not say that nothing has changed.
    PerLayer<gws::assets::MaterialDesc> layers;
    gpu::TerrainMaterialUniforms numbers{};
    std::uint64_t textures = kSeed;
    for (int i = 0; i < kTerrainLayers; ++i) {
        const auto at = static_cast<std::size_t>(i);
        layers[at] = resolve_terrain_layer_material(terrain, i, &with.files);
        const auto& l = layers[at];
        textures = mixed(mixed(mixed(textures, l.albedo_map), l.normal_map), l.metallic_roughness_map);
        numbers.tint[at] = l.base_color;
        numbers.mrno[at] = glm::vec4(l.metallic, l.roughness, l.normal_scale, l.occlusion);
        numbers.tiling[at / 4][i % 4] = terrain.GetTiling(i);
    }
    // The size goes along: a tiling is "times across the terrain", and textures laid on from the
    // sides need "times per metre".
    numbers.triplanar = glm::vec4(terrain.GetTriplanar() ? 1.0f : 0.0f, terrain.GetTriplanarSharpness(), terrain.GetSize(), terrain.GetTilingVariation());
    numbers.overlay   = overlay();
    const std::uint64_t is = mixed(kSeed, &numbers, sizeof numbers);
    if (const bool ready = !g.ground || g.textures != textures ? here(g, textures, with, layers) : false; ready || !g.ground) {
        build(g, id, terrain, with, layers, numbers);
        g.textures = ready ? textures : 0;
    } else if (g.numbers != is) {
        g.ground->update_uniforms(numbers);        // a copy of 320 bytes: a slider is held
    }
    if (g.ground) g.numbers = is;
}

// Whether the pictures of these layers can be bound. They are asked for the first time.
bool TerrainMaterials::here(Ground& g, std::uint64_t textures, const With& with, const PerLayer<gws::assets::MaterialDesc>& layers) {
    if (!with.pictures || !with.pictures->on()) {        // build() reads them
        g.coming = {};
        g.wanted = 0;
        return true;
    }
    if (g.wanted != textures) {
        g.wanted = textures;
        const auto want = [&](const std::string& path, bool srgb) { return path.empty() ? nullptr : with.pictures->want(path, srgb); };
        for (std::size_t i = 0; i < layers.size(); ++i) {
            g.coming[0][i] = want(layers[i].albedo_map, true);
            g.coming[1][i] = want(layers[i].normal_map, false);
            g.coming[2][i] = want(layers[i].metallic_roughness_map, false);
        }
    }
    for (const auto& kind : g.coming)
        for (const auto& c : kind)
            if (c && !c->here) return false;
    return true;
}

// The material of a terrain with these layers.
void TerrainMaterials::build(Ground& g, std::uint32_t id, const TerrainComponent& terrain, const With& with,
                             const PerLayer<gws::assets::MaterialDesc>& layers, const gpu::TerrainMaterialUniforms& numbers) {
    GWS_PROFILE_ZONE("terrain.build_material");
    if (g.ground) {                                      // other textures: another set, and this one may still be read
        auto old = std::make_unique<Ground>();
        old->ground      = std::move(g.ground);
        old->colour      = std::exchange(g.colour, {});
        old->normal      = std::exchange(g.normal, {});
        old->metal_rough = std::exchange(g.metal_rough, {});
        gone_.push_back({frame_, std::move(old), {}});
    }

    // Each with the kind of colour its bytes are. A normal map read as a picture would still be drawn,
    // with every normal bent towards the surface.
    bool waiting = false;
    const auto load = [&](const std::string& path, bool srgb, const std::shared_ptr<MaterialPictures::Coming>& coming) -> std::shared_ptr<Texture> {
        if (path.empty()) return nullptr;
        if (coming) {
            waiting |= !coming->here;
            return coming->texture;
        }
        gpu::TextureImportSettings s;
        s.srgb = srgb;
        auto t = with.textures.load(path, s);
        // White stands for a file that cannot be read. The ground's own colour says more.
        return t.get() == with.textures.white() ? nullptr : t;
    };
    if (!earth_) {
        const std::uint8_t earth[4] = {107, 122, 87, 255};
        earth_ = Texture::create_from_pixels(&with.device, earth, 1, 1, /*srgb=*/false);
    }
    PerLayer<gpu::TerrainLayerTextures> maps{};
    std::string what;
    for (int i = 0; i < kTerrainLayers; ++i) {
        const auto at = static_cast<std::size_t>(i);
        const auto& l = layers[at];
        g.colour[at]      = load(l.albedo_map, true, g.coming[0][at]);
        g.normal[at]      = load(l.normal_map, false, g.coming[1][at]);
        g.metal_rough[at] = load(l.metallic_roughness_map, false, g.coming[2][at]);
        maps[at] = {g.colour[at] ? g.colour[at].get() : earth_.get(), g.normal[at].get(), g.metal_rough[at].get()};
        what += (i ? ", " : "") + std::to_string(i + 1) + "=" +
                (terrain.HasLayerMaterial(i) ? terrain.GetLayerMaterial(i) + (l.albedo_map.empty() && l.normal_map.empty() ? " (no textures)" : "")
                 : l.albedo_map.empty()      ? "plain" : l.albedo_map);
    }
    g.ground = gpu::TerrainMaterial::create(with.grounds, numbers, g.paint[0].get(), g.paint[1].get(), maps, with.textures.white(), with.textures.normal());
    if (!g.ground) return;
    // Nothing a layer has can change this one, so it stays.
    if (!g.plain) {
        gpu::MaterialUniforms p{};
        p.roughness_factor = 0.95f;
        g.plain = gpu::Material::create(with.materials, p, nullptr, nullptr, nullptr, nullptr, nullptr,
                                        with.textures.white(), with.textures.normal(), with.textures.black());
    }
    if (waiting) return;                                 // some are still being read, then there will be another one
    g.coming = {};
    g.wanted = 0;
    // Whether a layer has found its material, or a texture, or neither: nothing else says so.
    spdlog::info("[terrain {}] its layers: {}", id, what);
}

TerrainMaterials::Look TerrainMaterials::of(std::uint32_t terrain) const {
    const auto it = grounds_.find(terrain);
    if (it == grounds_.end() || !it->second.ground || !it->second.plain) return {};
    return {it->second.ground.get(), it->second.plain.get()};
}

std::array<const gpu::Texture*, 2> TerrainMaterials::paint(std::uint32_t terrain) const {
    const auto it = grounds_.find(terrain);
    if (it == grounds_.end()) return {};
    return {it->second.paint[0].get(), it->second.paint[1].get()};
}

void TerrainMaterials::rewrite_textures() {
    for (auto& [id, g] : grounds_) {
        if (g.ground) g.ground->rewrite_textures();
        if (g.plain)  g.plain->rewrite_textures();
    }
}

void TerrainMaterials::clear() {
    grounds_.clear();
    gone_.clear();
    earth_.reset();
}

}  // namespace schizo::editor
