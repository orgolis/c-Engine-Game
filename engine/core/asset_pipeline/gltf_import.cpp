// glTF 2.0 -> ImportedScene importer (Master Plan Stage 2.1). The only TU that
// pulls in tinygltf, so the header-only implementation is emitted once here.

#include "gltf_import.h"
#include "obj_import.h"   // path_stem / path_dir (shared path helpers)

#include "tinygltf.hpp"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace schizo::assets {

namespace {

// The base-color image URI for a material, made .gltf-relative (empty if none /
// embedded). Used for texture-GUID linking.
std::string base_color_uri(const tinygltf::Model& m, const tinygltf::Material& mat,
                           const std::string& base_dir) {
    const int ti = mat.pbrMetallicRoughness.baseColorTexture.index;
    if (ti < 0 || ti >= static_cast<int>(m.textures.size())) return {};
    const int src = m.textures[ti].source;
    if (src < 0 || src >= static_cast<int>(m.images.size())) return {};
    const std::string& uri = m.images[src].uri;
    if (uri.empty()) return {};   // embedded (bufferView) image — no file to link
    return base_dir + uri;
}

}  // namespace

bool import_gltf(const std::string& path, ImportedScene& out, std::string* why) {
    std::string ext;
    {
        size_t dot = path.find_last_of('.');
        if (dot != std::string::npos) { ext = path.substr(dot); for (char& c : ext) c = (char)::tolower(c); }
    }

    tinygltf::Model model;
    tinygltf::TinyGLTF loader;
    std::string err, warn;
    const bool ok = (ext == ".glb")
        ? loader.LoadBinaryFromFile(&model, &err, &warn, path)
        : loader.LoadASCIIFromFile(&model, &err, &warn, path);
    if (!ok || model.meshes.empty()) {
        if (why) *why = ok ? "there is no mesh in it" : err;
        return false;
    }

    out = ImportedScene{};
    std::snprintf(out.name, sizeof(out.name), "%s", path_stem(path).c_str());
    const std::string base_dir = path_dir(path);

    // --- materials ---
    for (const tinygltf::Material& mat : model.materials) {
        CookedMaterial cm{};
        std::snprintf(cm.name, sizeof(cm.name), "%s",
                      mat.name.empty() ? "material" : mat.name.c_str());
        const auto& bcf = mat.pbrMetallicRoughness.baseColorFactor;
        for (int i = 0; i < 4 && i < static_cast<int>(bcf.size()); ++i) cm.base_color[i] = bcf[i];
        cm.metallic  = mat.pbrMetallicRoughness.metallicFactor;
        cm.roughness = mat.pbrMetallicRoughness.roughnessFactor;
        const std::string tex = base_color_uri(model, mat, base_dir);
        if (!tex.empty()) std::snprintf(cm.albedo_tex, sizeof(cm.albedo_tex), "%s", tex.c_str());
        out.materials.push_back(cm);
        out.two_sided.push_back(mat.doubleSided);
        out.albedo.push_back(ImportedTexture{tex, -1});   // the whole path: `cm` has room for 127 letters
    }
    int default_mat = -1;
    auto ensure_default_mat = [&]() -> int {
        if (default_mat < 0) { default_mat = (int)out.materials.size(); out.materials.push_back(CookedMaterial{}); }
        return default_mat;
    };
    if (out.materials.empty()) ensure_default_mat();

    // --- geometry ---
    // Build a primitive into a 32-byte ImportedVertex mesh; returns the new mesh
    // index or -1. A mirror turns the corners round, so they are turned back here.
    auto build_primitive = [&](const tinygltf::Primitive& prim, bool mirrored) -> int {
        tinygltf::Model::Shape shape = model.ShapeOf(prim);
        if (shape.corners.empty()) return -1;
        if (mirrored)
            for (size_t t = 0; t + 2 < shape.corners.size(); t += 3) std::swap(shape.corners[t + 1], shape.corners[t + 2]);

        std::vector<ImportedVertex> verts(shape.points());
        for (size_t i = 0; i < verts.size(); ++i) {
            ImportedVertex& v = verts[i];
            v.px = shape.position[i*3+0]; v.py = shape.position[i*3+1]; v.pz = shape.position[i*3+2];
            v.nx = shape.normal[i*3+0];   v.ny = shape.normal[i*3+1];   v.nz = shape.normal[i*3+2];
            if (!shape.uv.empty()) { v.u = shape.uv[i*2+0]; v.v = shape.uv[i*2+1]; }
        }

        ImportedMeshData md;
        md.vertex_stride = static_cast<uint32_t>(sizeof(ImportedVertex));
        md.vertices.resize(verts.size() * md.vertex_stride);
        std::memcpy(md.vertices.data(), verts.data(), md.vertices.size());
        md.indices = std::move(shape.corners);
        const int mesh_idx = static_cast<int>(out.meshes.size());
        out.meshes.push_back(std::move(md));
        return mesh_idx;
    };

    // --- everything the file shows, where it shows it ---
    // The place is baked into the emitted CookedNode (parent = -1; the runtime
    // composes from local).
    for (const auto& placed : model.PlacedMeshes())
        for (const tinygltf::Primitive& prim : model.meshes[placed.mesh].primitives) {
            const int mesh_idx = build_primitive(prim, placed.mirrored());
            if (mesh_idx < 0) continue;
            CookedNode cn{};
            std::snprintf(cn.name, sizeof(cn.name), "%s_%d", out.name, mesh_idx);
            cn.mesh     = mesh_idx;
            cn.material = (prim.material >= 0 && prim.material < static_cast<int>(model.materials.size()))
                              ? prim.material : ensure_default_mat();
            cn.parent   = -1;
            std::memcpy(cn.local_xform, placed.place.data(), sizeof(cn.local_xform));
            out.nodes.push_back(cn);
        }

    // Dependencies: external .bin buffers + referenced textures, so an
    // incremental cook re-cooks this scene when any of them change.
    for (const tinygltf::Buffer& b : model.buffers)
        if (!b.uri.empty())
            out.deps.push_back(base_dir + b.uri);
    for (const ImportedTexture& t : out.albedo)
        if (!t.path.empty()) out.deps.push_back(t.path);

    if (out.meshes.empty() && why) *why = "there are no triangles in it, or it is cut off";
    return !out.meshes.empty();
}

}  // namespace schizo::assets
