// USD -> ImportedScene importer (Master Plan Stage 2.1). The only TU that pulls
// in tinyusdz + Tydra, so their API is isolated here.

#include "usd_import.h"
#include "obj_import.h"   // path_stem / path_dir / find_texture (shared path helpers)

#include "tinyusdz.hh"
#include "tydra/render-data.hh"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace schizo::assets {

namespace {
namespace tt = tinyusdz::tydra;

// USD transforms use the row-vector convention: p' = p(row) * M, translation in
// row 3. This is one with the stage's unit and up axis already in it, so that it
// ends in metres with Y up: (x, y, z) of a Z-up stage is (x, z, -y) here.
struct Place {
    double row[4][3];
    double normal[3][3];     // for normals: they do not turn like a direction under an uneven scale
    bool   mirrored = false;

    Place(const tinyusdz::value::matrix4d& M, double unit, bool z_up) {
        for (int i = 0; i < 4; ++i) {
            const double x = M.m[i][0] * unit, y = M.m[i][1] * unit, z = M.m[i][2] * unit;
            row[i][0] = x;
            row[i][1] = z_up ? z : y;
            row[i][2] = z_up ? -y : z;
        }
        auto cross = [&](int a, int b, double out[3]) {
            const double* u = row[a]; const double* v = row[b];
            out[0] = u[1] * v[2] - u[2] * v[1];
            out[1] = u[2] * v[0] - u[0] * v[2];
            out[2] = u[0] * v[1] - u[1] * v[0];
        };
        cross(1, 2, normal[0]); cross(2, 0, normal[1]); cross(0, 1, normal[2]);
        mirrored = row[0][0] * normal[0][0] + row[0][1] * normal[0][1] + row[0][2] * normal[0][2] < 0.0;
        if (mirrored)
            for (auto& r : normal) for (double& c : r) c = -c;
    }
    void point(const float in[3], float out[3]) const {
        for (int c = 0; c < 3; ++c)
            out[c] = static_cast<float>(in[0] * row[0][c] + in[1] * row[1][c] + in[2] * row[2][c] + row[3][c]);
    }
    void direction(const float in[3], float out[3]) const {
        double d[3], len = 0.0;
        for (int c = 0; c < 3; ++c) {
            d[c] = in[0] * normal[0][c] + in[1] * normal[1][c] + in[2] * normal[2][c];
            len += d[c] * d[c];
        }
        len = std::sqrt(len);
        for (int c = 0; c < 3; ++c) out[c] = len > 1e-30 ? static_cast<float>(d[c] / len) : (c == 1 ? 1.0f : 0.0f);
    }
};

// Read N components from a Tydra vertex attribute element (handles any stride).
bool read_attr(const tt::VertexAttribute& a, size_t i, int comps, float* out) {
    if (a.empty() || i >= a.vertex_count()) return false;
    const uint8_t* p = a.get_data().data() + i * a.stride_bytes();
    std::memcpy(out, p, sizeof(float) * static_cast<size_t>(comps));
    return true;
}

// Tydra would decode every picture the materials name. Only the names are wanted
// here, so it gets one grey pixel for each.
bool one_pixel(const tinyusdz::value::AssetPath&, const tinyusdz::AssetInfo&,
               const tinyusdz::AssetResolutionResolver&, tt::TextureImage* image,
               std::vector<uint8_t>* data, void*, std::string*, std::string*) {
    image->width = image->height = 1;
    image->channels = 4;
    data->assign(4, 128);
    return true;
}

}  // namespace

bool import_usd(const std::string& path, ImportedScene& out, std::string* why) {
    auto fail = [&](std::string text) {
        if (why) *why = std::move(text);
        return false;
    };
    // Read the file ourselves and load from memory — this dodges tinyusdz's
    // Win32 memory-mapped file path (which crashes in this MinGW build) while
    // still letting tinyusdz detect the format from the filename hint.
    std::vector<uint8_t> bytes;
    {
        std::ifstream f(u8p(path), std::ios::binary | std::ios::ate);
        if (!f) return fail("it cannot be opened");
        const std::streamoff size = f.tellg();
        if (size <= 0) return fail("it is empty");
        bytes.resize(static_cast<size_t>(size));
        f.seekg(0);
        if (!f.read(reinterpret_cast<char*>(bytes.data()), size)) return fail("it cannot be read");
    }

    // tinyusdz fills a table of its types the first time it reads a binary file,
    // without a lock: two models loading side by side would trip over it.
    static std::mutex one_at_a_time;
    const std::lock_guard<std::mutex> lock(one_at_a_time);

    tinyusdz::Stage stage;
    std::string warn, err;
    if (!tinyusdz::LoadUSDFromMemory(bytes.data(), bytes.size(), path, &stage, &warn, &err))
        return fail(err.empty() ? "it is not a USD file" : err);

    // A USDZ is a zip with its pictures inside, not compressed: name -> where in `bytes`.
    tinyusdz::USDZAsset zip;
    const bool packed = bytes.size() > 4 && std::memcmp(bytes.data(), "PK\3\4", 4) == 0 &&
        tinyusdz::ReadUSDZAssetInfoFromMemory(bytes.data(), bytes.size(), /*asset_on_memory=*/true, &zip, &warn, &err);

    const std::string base_dir = path_dir(path);

    tt::RenderSceneConverterEnv env(stage);
    env.usd_filename = path;
    if (!base_dir.empty()) env.set_search_paths({ base_dir });
    env.material_config.texture_image_loader_function = one_pixel;
    // mesh_config defaults: triangulate = true, build_vertex_indices = true,
    // so points/normals/texcoords are vertex-aligned and faceVertexIndices()
    // returns triangles.

    tt::RenderSceneConverter converter;
    tt::RenderScene rscene;
    if (!converter.ConvertToRenderScene(env, &rscene))
        return fail(converter.GetError().empty() ? "it cannot be turned into meshes" : converter.GetError());

    out = ImportedScene{};
    std::snprintf(out.name, sizeof(out.name), "%s", path_stem(path).c_str());

    // A stage that names no unit is in centimetres, one that names no up axis has
    // Y up: the rules of USD. (tinyusdz falls back to metres.)
    const auto& metas = stage.metas();
    const double unit = metas.metersPerUnit.authored() ? metas.metersPerUnit.get_value() : 0.01;
    const bool   z_up = metas.upAxis.authored() && metas.upAxis.get_value() == tinyusdz::Axis::Z;

    // The picture a material names: inside the USDZ, or beside the file.
    std::map<std::string, int> inside;
    auto picture_of = [&](std::string name) -> ImportedTexture {
        if (name.empty()) return {};
        if (!packed) return ImportedTexture{find_texture(base_dir, name), -1};
        while (name.rfind("./", 0) == 0) name.erase(0, 2);
        auto at = zip.asset_map.find(name);
        if (at == zip.asset_map.end()) {   // named from a folder inside the zip: by its file name
            const std::string file = "/" + name.substr(name.find_last_of('/') + 1);
            at = std::find_if(zip.asset_map.begin(), zip.asset_map.end(), [&](const auto& a) {
                const std::string whole = "/" + a.first;
                return whole.size() >= file.size() &&
                       whole.compare(whole.size() - file.size(), file.size(), file) == 0;
            });
        }
        if (at == zip.asset_map.end()) return ImportedTexture{path + "/" + name, -1};   // for the message
        const auto [it, fresh] = inside.try_emplace(at->first, static_cast<int>(out.images.size()));
        if (fresh)
            out.images.push_back(ImportedImage{at->first,
                std::vector<uint8_t>(bytes.begin() + static_cast<std::ptrdiff_t>(at->second.first),
                                     bytes.begin() + static_cast<std::ptrdiff_t>(at->second.second))});
        return ImportedTexture{std::string(), it->second};
    };

    // --- materials (UsdPreviewSurface) ---
    std::vector<const tt::UVTexture*> mat_texture;   // per material, null = none
    for (const tt::RenderMaterial& m : rscene.materials) {
        CookedMaterial cm{};
        std::snprintf(cm.name, sizeof(cm.name), "%s",
                      m.name.empty() ? "material" : m.name.c_str());
        const tt::PreviewSurfaceShader& s = m.surfaceShader;
        ImportedTexture albedo;
        const tt::UVTexture* t = nullptr;
        if (s.diffuseColor.is_texture() && s.diffuseColor.texture_id < static_cast<int>(rscene.textures.size())) {
            t = &rscene.textures[static_cast<size_t>(s.diffuseColor.texture_id)];
            if (t->texture_image_id >= 0 && t->texture_image_id < static_cast<int64_t>(rscene.images.size()))
                albedo = picture_of(rscene.images[static_cast<size_t>(t->texture_image_id)].asset_identifier);
        }
        // A picture takes the place of the colour, which is USD's 18 % grey when
        // it is not written: the picture would come out nearly black.
        for (size_t c = 0; c < 3; ++c) cm.base_color[c] = t ? t->scale[c] : s.diffuseColor.value[c];
        cm.base_color[3] = s.opacity.value;
        cm.metallic  = s.metallic.value;
        cm.roughness = s.roughness.value;
        std::snprintf(cm.albedo_tex, sizeof(cm.albedo_tex), "%s", albedo.path.c_str());
        mat_texture.push_back(t);
        out.albedo.push_back(std::move(albedo));
        out.materials.push_back(cm);
    }
    int default_mat = -1;
    auto ensure_default_mat = [&]() -> int {
        if (default_mat < 0) { default_mat = (int)out.materials.size(); out.materials.push_back(CookedMaterial{}); }
        return default_mat;
    };

    // One ImportedMesh of the triangles `idx`, with only the corners they use.
    // Two sides are said of a mesh here, not of its material: the material it uses gets them.
    auto emit = [&](const std::vector<ImportedVertex>& verts, const std::vector<uint32_t>& idx, int material, bool two_sided) {
        if (idx.empty()) return;
        const bool known = material >= 0 && material < static_cast<int>(out.materials.size());
        const tt::UVTexture* t = known && material < static_cast<int>(mat_texture.size())
                               ? mat_texture[static_cast<size_t>(material)] : nullptr;
        std::vector<uint32_t>       place(verts.size(), UINT32_MAX);
        std::vector<ImportedVertex> used;
        ImportedMeshData md;
        md.indices.reserve(idx.size());
        for (const uint32_t i : idx) {
            if (place[i] == UINT32_MAX) {
                place[i] = static_cast<uint32_t>(used.size());
                ImportedVertex v = verts[i];
                if (t && t->has_transform2d) {   // tiled, turned or shifted in the material
                    const float u0 = v.u, v0 = v.v;
                    v.u = u0 * t->transform.m[0][0] + v0 * t->transform.m[1][0] + t->transform.m[2][0];
                    v.v = u0 * t->transform.m[0][1] + v0 * t->transform.m[1][1] + t->transform.m[2][1];
                }
                v.v = 1.0f - v.v;                // from the top (model_import.h)
                used.push_back(v);
            }
            md.indices.push_back(place[i]);
        }
        md.vertex_stride = static_cast<uint32_t>(sizeof(ImportedVertex));
        md.vertices.resize(used.size() * md.vertex_stride);
        std::memcpy(md.vertices.data(), used.data(), md.vertices.size());
        const int mesh_idx = static_cast<int>(out.meshes.size());
        out.meshes.push_back(std::move(md));

        CookedNode cn{};
        std::snprintf(cn.name, sizeof(cn.name), "%s_%d", out.name, mesh_idx);
        cn.mesh     = mesh_idx;
        cn.material = known ? material : ensure_default_mat();
        cn.parent   = -1;  // positions already world-baked
        if (two_sided) {
            const size_t at = static_cast<size_t>(cn.material);
            if (out.two_sided.size() <= at) out.two_sided.resize(at + 1, false);
            out.two_sided[at] = true;
        }
        out.nodes.push_back(cn);
    };

    // Build the meshes of a Tydra RenderMesh under world transform `M`: one, or
    // one for each material when its faces have several (GeomSubset).
    auto build_mesh = [&](const tt::RenderMesh& rm, const tinyusdz::value::matrix4d& M) {
        const size_t N = rm.points.size();
        std::vector<uint32_t> idx = rm.faceVertexIndices();
        idx.resize(idx.size() / 3 * 3);
        if (N == 0 || idx.empty()) return;
        if (std::any_of(idx.begin(), idx.end(), [&](uint32_t i) { return i >= N; })) return;   // damaged

        const Place place(M, unit, z_up);
        const bool have_n = (rm.normals.vertex_count() == N);
        auto uvit = rm.texcoords.find(0);
        const bool have_uv = (uvit != rm.texcoords.end() && uvit->second.vertex_count() == N);

        std::vector<ImportedVertex> verts(N);
        for (size_t i = 0; i < N; ++i) {
            ImportedVertex& v = verts[i];
            const float lp[3] = { rm.points[i][0], rm.points[i][1], rm.points[i][2] };
            float wp[3]; place.point(lp, wp);
            v.px = wp[0]; v.py = wp[1]; v.pz = wp[2];

            float ln[3] = {0, 1, 0}, wn[3] = {0, 1, 0};
            if (have_n && read_attr(rm.normals, i, 3, ln)) place.direction(ln, wn);
            v.nx = wn[0]; v.ny = wn[1]; v.nz = wn[2];

            float uv[2] = {0, 0};
            if (have_uv) read_attr(uvit->second, i, 2, uv);
            v.u = uv[0]; v.v = uv[1];
        }

        // The front counter-clockwise: a mirrored node turns it round, and so does
        // a mesh that says it is left-handed (Houdini writes those).
        if (place.mirrored != !rm.is_rightHanded)
            for (size_t t = 0; t < idx.size(); t += 3) std::swap(idx[t + 1], idx[t + 2]);
        if (!rm.is_rightHanded && have_n) {
            // Without normals in the file Tydra makes them from the corners, as if
            // the mesh were right-handed: those point inwards.
            double agree = 0.0;
            for (size_t t = 0; t < idx.size(); t += 3) {
                const ImportedVertex &a = verts[idx[t]], &b = verts[idx[t + 1]], &c = verts[idx[t + 2]];
                const double u[3] = {b.px - a.px, b.py - a.py, b.pz - a.pz}, w[3] = {c.px - a.px, c.py - a.py, c.pz - a.pz};
                const double face[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0]};
                agree += face[0] * (a.nx + b.nx + c.nx) + face[1] * (a.ny + b.ny + c.ny) + face[2] * (a.nz + b.nz + c.nz) < 0 ? -1 : 1;
            }
            if (agree < 0)
                for (ImportedVertex& v : verts) { v.nx = -v.nx; v.ny = -v.ny; v.nz = -v.nz; }
        }

        std::vector<bool> taken(idx.size() / 3, false);
        for (const auto& [name, subset] : rm.material_subsetMap) {
            (void)name;
            std::vector<uint32_t> part;
            for (const int f : subset.indices()) {
                if (f < 0 || static_cast<size_t>(f) >= taken.size() || taken[static_cast<size_t>(f)]) continue;
                taken[static_cast<size_t>(f)] = true;
                part.insert(part.end(), idx.begin() + 3 * static_cast<std::ptrdiff_t>(f),
                            idx.begin() + 3 * static_cast<std::ptrdiff_t>(f) + 3);
            }
            emit(verts, part, subset.material_id, rm.doubleSided);
        }
        std::vector<uint32_t> rest;
        for (size_t f = 0; f < taken.size(); ++f)
            if (!taken[f]) rest.insert(rest.end(), idx.begin() + 3 * static_cast<std::ptrdiff_t>(f),
                                       idx.begin() + 3 * static_cast<std::ptrdiff_t>(f) + 3);
        emit(verts, rest, rm.material_id, rm.doubleSided);
    };

    // Walk the Tydra node hierarchy; each Mesh node carries a world matrix.
    std::function<void(const tt::Node&)> visit = [&](const tt::Node& node) {
        if (node.nodeType == tt::NodeType::Mesh &&
            node.id >= 0 && node.id < static_cast<int>(rscene.meshes.size())) {
            build_mesh(rscene.meshes[static_cast<size_t>(node.id)], node.global_matrix);
        }
        for (const tt::Node& c : node.children) visit(c);
    };
    for (const tt::Node& n : rscene.nodes) visit(n);

    // Fallback: meshes not reachable through a node still cook (identity xform).
    if (out.meshes.empty()) {
        for (const tt::RenderMesh& rm : rscene.meshes)
            build_mesh(rm, tinyusdz::value::matrix4d::identity());
    }

    for (const ImportedTexture& t : out.albedo)
        if (!t.path.empty()) out.deps.push_back(t.path);

    if (out.meshes.empty())
        return fail("there is no mesh in it (what it refers to in other files is not read)");
    return true;
}

}  // namespace schizo::assets
