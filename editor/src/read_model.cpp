#include "read_model.h"

#include "asset_path_util.h"
#include "assets/asset_watcher.h"
#include "cooked_mesh_loader.h"
#include "mesh_tangents.h"      // tangents for a file without any
#include "profiler/live_switches.h"
#include "profiler/profiler.h"
#include "vulkan/ready_model_file.h"
#include "vulkan/two_sided.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <utility>
#include <vector>

namespace schizo::editor {

using namespace gws::renderer::gpu;

ModelKind kind_of_model(const std::string& path) {
    const size_t dot = path.find_last_of('.');
    std::string  ext = dot != std::string::npos ? path.substr(dot) : std::string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == ".gltf" || ext == ".glb") return ModelKind::Gltf;
    if (ext == ".pak") return ModelKind::Cooked;
    return schizo::assets::can_import_model(path) ? ModelKind::Imported : ModelKind::Unknown;
}

gws::assets::KeptFiles& kept_models() {
    static auto* k = new gws::assets::KeptFiles("GWSMODL1", ".model", "model");   // never destroyed: a worker may still be writing when the program ends
    return *k;
}

gws::assets::KeptFiles& models_of_others() {
    static auto* k = new gws::assets::KeptFiles("GWSMODL1", ".model", "model");
    return *k;
}

namespace {

// By the contents alone: the same file on another computer lies elsewhere and is of another time.
bool hash_of_file(const std::string& path, gws::assets::ContentHash& key) {
    std::ifstream f(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary | std::ios::ate);
    if (!f) return false;
    std::vector<char> bytes(static_cast<size_t>(f.tellg()));
    f.seekg(0);
    if (bytes.empty() || !f.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) return false;
    key.add(bytes.data(), bytes.size());
    return true;
}

std::unique_ptr<ReadyModel> make_model(const std::string& disk_path, const TextureManager* textures, std::string& why) {
    switch (kind_of_model(disk_path)) {
        case ModelKind::Gltf: {
            const auto parsed = GltfLoader::parse(disk_path);
            return parsed ? GltfLoader::ready(*parsed, disk_path, textures) : nullptr;
        }
        case ModelKind::Imported: {
            schizo::assets::ImportedScene scene;
            if (!schizo::assets::import_model(disk_path, scene, &why)) return nullptr;
            return ready_imported(scene, disk_path, textures);
        }
        case ModelKind::Cooked:
            return read_cooked_pak(disk_path);
        case ModelKind::Unknown:
            why = "no kind of model that can be read";
            break;
    }
    return nullptr;
}

/// Every picture that lies in a file of its own can be shown.
bool has_its_pictures(const ReadyModel& model) {
    return std::all_of(model.pictures.begin(), model.pictures.end(), [](const ReadyPicture& p) { return p.file.empty() || p.usable(); });
}

constexpr double kWorthIt = 0.002;      // seconds: what is made faster than that is not kept
}  // namespace

std::unique_ptr<ReadyModel> read_model(const std::string& disk_path, const TextureManager* textures, std::string& why) {
    using gws::assets::AssetWatcher;
    const auto pack = [](std::unique_ptr<ReadyModel> model) {
        if (model) for (ReadyMesh& m : model->meshes) m.pack();
        return model;
    };
    // Only a .glb says all of itself: an .obj has its materials in another file, a .gltf its points.
    const size_t      dot    = disk_path.find_last_of('.');
    const std::string ending = dot != std::string::npos ? disk_path.substr(dot) : std::string();
    if ((ending != ".glb" && ending != ".GLB") || !kept_models().on() || ::gws::live::on(::gws::live::NoKeptModels))
        return pack(make_model(disk_path, textures, why));

    const AssetWatcher::State file = AssetWatcher::look(disk_path);
    gws::assets::ContentHash  key;
    key.add(disk_path.data(), disk_path.size());
    key.value(file.mtime);
    key.value(static_cast<uint64_t>(file.size));
    if (file.exists) {
        GWS_PROFILE_ZONE("model.kept");
        if (const auto bytes = kept_models().load(key, kReadyModelVersion); !bytes.empty()) {
            if (auto model = from_bytes(bytes)) {
                read_pictures(*model, textures);
                if (has_its_pictures(*model)) return model;       // (else: which picture is missing is said below)
            }
        }
    }
    gws::assets::ContentHash contents;
    const bool ask = file.exists && models_of_others().on() && hash_of_file(disk_path, contents);
    if (ask) {
        GWS_PROFILE_ZONE("model.from_others");
        if (const auto bytes = models_of_others().load(contents, kReadyModelVersion); !bytes.empty())
            if (auto model = from_bytes(bytes)) {
                kept_models().save(key, kReadyModelVersion, bytes);
                return model;
            }
    }
    const auto begin = std::chrono::steady_clock::now();
    auto model = pack(make_model(disk_path, textures, why));
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    if (!model || !model->alone || took < kWorthIt || !has_its_pictures(*model)) return model;
    const AssetWatcher::State after = AssetWatcher::look(disk_path);
    if (!after.exists || after.mtime != file.mtime || after.size != file.size) return model;     // it was written meanwhile
    {
        GWS_PROFILE_ZONE("model.keep");
        const auto bytes = to_bytes(*model);
        kept_models().save(key, kReadyModelVersion, bytes);
        // A picture in a file of its own is named by its place on this computer.
        if (ask && std::all_of(model->pictures.begin(), model->pictures.end(), [](const ReadyPicture& p) { return p.file.empty(); }))
            models_of_others().save(contents, kReadyModelVersion, bytes);
    }
    return model;
}

AABB box_of(const ReadyModel& model) {
    std::vector<AABB> boxes;
    for (const ReadyMesh& m : model.meshes) {
        glm::vec3 lo(1e30f), hi(-1e30f);
        const auto grow = [&](const auto& points) { for (const auto& v : points) { lo = glm::min(lo, v.position); hi = glm::max(hi, v.position); } };
        grow(m.vertices);
        grow(m.card);
        boxes.emplace_back(lo, hi);
    }
    AABB all(glm::vec3(1e30f), glm::vec3(-1e30f));
    for (const ReadyModel::Draw& d : model.draws) {
        if (d.mesh >= boxes.size() || boxes[d.mesh].is_degenerate()) continue;
        const AABB b = boxes[d.mesh].transform(d.at);
        all = AABB(glm::min(all.min, b.min), glm::max(all.max, b.max));
    }
    return all.is_degenerate() ? AABB{} : all;
}

std::string why_not_read(const std::string& disk_path) {
    std::error_code ec;
    return std::filesystem::exists(utf8_path(disk_path), ec) ? "present but parse failed" : "NOT FOUND on disk";
}

std::unique_ptr<ReadyModel> ready_imported(const schizo::assets::ImportedScene& imp, const std::string& source_path, const TextureManager* textures) {
    if (imp.meshes.empty()) return nullptr;

    // The OBJ importer emits one ImportedMeshData per material bucket, each
    // carrying a COPY of the shared vertex pool (the offline cook drops the
    // unused vertices per mesh; nothing does that here). Uploading N copies
    // of the same pool would multiply a large model's VRAM by its material
    // count, so identical pools are detected and shared, and only genuinely
    // different ones are appended. Detected rather than assumed: if the
    // importer ever stops sharing, this still produces correct geometry.
    const auto& first = imp.meshes[0];
    const uint32_t stride = first.vertex_stride;
    if (stride != sizeof(schizo::assets::ImportedVertex) || first.vertices.empty()) {
        spdlog::error("[AssetMeshCache] '{}': unexpected vertex stride {} — expected {}",
                      source_path, stride, sizeof(schizo::assets::ImportedVertex));
        return nullptr;
    }
    bool pools_identical = true;
    for (size_t i = 1; i < imp.meshes.size() && pools_identical; ++i)
        pools_identical = imp.meshes[i].vertices.size() == first.vertices.size() &&
                          0 == std::memcmp(imp.meshes[i].vertices.data(),
                                           first.vertices.data(), first.vertices.size());

    std::vector<SceneVertex> verts;
    std::vector<uint32_t>    idx;
    // Submesh i corresponds to imp.meshes[i]; the DrawItem for a node picks
    // its submesh by the node's mesh index, so materials stay attached to
    // the geometry the file assigned them to.
    std::vector<Submesh>     submeshes;

    auto append_pool = [&](const schizo::assets::ImportedMeshData& m) -> uint32_t {
        const uint32_t base = static_cast<uint32_t>(verts.size());
        const auto* src = reinterpret_cast<const schizo::assets::ImportedVertex*>(m.vertices.data());
        const size_t count = m.vertices.size() / sizeof(schizo::assets::ImportedVertex);
        verts.reserve(verts.size() + count);
        for (size_t i = 0; i < count; ++i) {
            SceneVertex v{};
            v.position = glm::vec3(src[i].px, src[i].py, src[i].pz);
            v.normal   = glm::vec3(src[i].nx, src[i].ny, src[i].nz);
            v.uv       = glm::vec2(src[i].u, src[i].v);
            v.tangent  = glm::vec4(1.0f, 0.0f, 0.0f, 1.0f);  // filled in below
            verts.push_back(v);
        }
        return base;
    };

    if (pools_identical) append_pool(first);
    for (size_t mi = 0; mi < imp.meshes.size(); ++mi) {
        const auto& m = imp.meshes[mi];
        const uint32_t base = pools_identical ? 0u : append_pool(m);
        Submesh sm{};
        sm.material_index = static_cast<uint32_t>(mi);   // rewritten from nodes below
        const uint32_t first_index = static_cast<uint32_t>(idx.size());
        idx.reserve(idx.size() + m.indices.size());
        for (uint32_t i : m.indices) idx.push_back(i + base);
        sm.lods.push_back({first_index, static_cast<uint32_t>(m.indices.size()), 0.0f});
        submeshes.push_back(std::move(sm));
    }
    if (verts.empty() || idx.empty()) return nullptr;

    // Tangents. The importers give none, and a constant (1,0,0,1) in every
    // vertex is fine while nothing samples a normal map and silently wrong
    // the moment something does, because the TBN basis then bears no
    // relation to the UV layout.
    gws::renderer::generate_tangents(verts, idx);

    // Materials with two sides: which parts are closed bodies, whose backs no one sees?
    const auto two_sided = [&imp](int m) { return m >= 0 && m < static_cast<int>(imp.two_sided.size()) && imp.two_sided[m]; };
    if (std::any_of(imp.nodes.begin(), imp.nodes.end(), [&](const auto& n) { return two_sided(n.material); })) {
        std::vector<bool> open(submeshes.size(), false);
        for (const auto& n : imp.nodes)
            if (n.mesh >= 0 && n.mesh < static_cast<int>(open.size()) && n.material >= 0 && n.material < static_cast<int>(imp.materials.size()))
                open[n.mesh] = imp.materials[n.material].base_color[3] < 1.0f;
        mark_closed_parts(verts, idx, submeshes, open);
    }

    // OBJ has no standardised winding. Drawing both faces of every triangle
    // is the right default only when the winding is genuinely unknowable; it
    // usually is not. Vote: compare each triangle's geometric normal against the
    // normals the file supplied. If they agree overwhelmingly, the winding
    // is trustworthy and back-face culling is safe.
    //
    // Conservative on purpose — anything short of near-total agreement keeps
    // cull-none, because a wrongly-culled model renders with holes in it and
    // that is far worse than drawing some extra triangles.
    size_t agree = 0, disagree = 0;
    for (size_t i = 0; i + 2 < idx.size(); i += 3) {
        const auto& v0 = verts[idx[i]];
        const auto& v1 = verts[idx[i + 1]];
        const auto& v2 = verts[idx[i + 2]];
        const glm::vec3 geom = glm::cross(v1.position - v0.position,
                                          v2.position - v0.position);
        const glm::vec3 supplied = v0.normal + v1.normal + v2.normal;
        if (glm::dot(supplied, supplied) < 1e-12f) continue;   // no usable normal
        const float d = glm::dot(geom, supplied);
        if (d > 0.0f) ++agree; else if (d < 0.0f) ++disagree;
    }
    const size_t voted = agree + disagree;
    const bool trustworthy = voted > 0 &&
                             agree >= static_cast<size_t>(voted * 0.99);
    spdlog::info("[AssetMeshCache] '{}': winding {} ({} agree / {} disagree) — {}",
                 source_path, trustworthy ? "consistent" : "MIXED or unknown",
                 agree, disagree,
                 trustworthy ? "back-face culling ON" : "drawn double-sided");

    auto out = std::make_unique<ReadyModel>();
    const size_t parts = submeshes.size();
    out->meshes.emplace_back();
    out->meshes[0].vertices     = std::move(verts);
    out->meshes[0].indices      = std::move(idx);
    out->meshes[0].submeshes    = std::move(submeshes);
    out->meshes[0].double_sided = !trustworthy;
    make_clusters(*out);

    // One material per CookedMaterial, including its base colour picture.
    // One on disk goes through the TextureManager, so it is mipped,
    // sRGB-correct, deduplicated and hot-reloadable like every other texture
    // in the editor. One inside the model file belongs to this model alone.
    out->pictures.resize(imp.images.size());      // those inside come first
    for (size_t mi = 0; mi < imp.materials.size(); ++mi) {
        const auto& cm = imp.materials[mi];
        ReadyModel::Look look;
        look.name = cm.name[0] ? std::string(cm.name, strnlen(cm.name, sizeof cm.name)) : "Material " + std::to_string(mi + 1);
        look.numbers.base_color_factor = glm::vec4(cm.base_color[0], cm.base_color[1],
                                                   cm.base_color[2], cm.base_color[3]);
        look.numbers.metallic_factor   = cm.metallic;
        look.numbers.roughness_factor  = std::clamp(cm.roughness, 0.04f, 1.0f);
        look.numbers.sheen.w           = two_sided(static_cast<int>(mi)) ? 1.0f : 0.0f;

        const int         image   = mi < imp.albedo.size() ? imp.albedo[mi].image : -1;
        const std::string picture = schizo::assets::albedo_path(imp, mi);
        if (image >= 0 && image < static_cast<int>(imp.images.size())) {
            const auto& im = imp.images[static_cast<size_t>(image)];
            ReadyPicture& p = out->pictures[static_cast<size_t>(image)];
            p.settings.srgb = true;
            if (!p.usable() && !p.decode(im.bytes.data(), im.bytes.size()))
                spdlog::warn("[AssetMeshCache] '{}': the picture '{}' inside it cannot be read",
                             source_path, im.name);
            look.pictures[0] = image;
        } else if (textures && !picture.empty()) {
            look.pictures[0] = static_cast<int>(out->pictures.size());
            out->pictures.emplace_back();
            out->pictures.back().file          = picture;
            out->pictures.back().settings.srgb = true;
        }
        out->looks.push_back(look);
    }
    if (out->looks.empty()) return nullptr;
    read_pictures(*out, textures);
    // A model pointing at a texture that did not ship with it is the single most
    // common import complaint: say so.
    for (const ReadyPicture& p : out->pictures)
        if (!p.file.empty() && !p.usable())
            spdlog::warn("[AssetMeshCache] '{}' references texture '{}' which failed to load", source_path, p.file);

    // One draw per node: node.mesh selects the submesh, node.material
    // selects the material the file assigned to it.
    for (const auto& node : imp.nodes) {
        if (node.mesh < 0 || node.mesh >= static_cast<int>(parts)) continue;
        const int look = node.material >= 0 && node.material < static_cast<int>(out->looks.size()) ? node.material : 0;
        out->draws.push_back({0, static_cast<uint32_t>(node.mesh), look, glm::mat4(1.0f), false});
    }
    if (out->draws.empty()) return nullptr;
    spdlog::info("[AssetMeshCache] '{}': {} submesh(es), {} material(s), {} picture(s)",
                 source_path, parts, out->looks.size(), out->pictures.size());
    return out;
}

}  // namespace schizo::editor
