// ============================================================================
// modelimport_check -- a model is the same model in every format.
//
// The editor, the physics and the cooker read OBJ, FBX and USD through one call
// (model_import.h). What went wrong with those files was never a crash: an FBX or
// USD stayed a cube, a USD made in Blender lay on its back a hundred times too
// large, and the picture of an OBJ stood on its head beside the same model as
// glTF. So this writes one plate in every format (test_models.h) and compares
// what comes out with the plate itself.
//
// A glTF is read by three: the picture, the Mesh collider and the cooked file.
// Each used to place a part by other nodes, so a part below a part stood in three
// places. All three are compared with the plate, without a graphics card.
//
// And what is said of surfaces with two sides, whose backs are drawn too, and which
// parts are closed bodies, whose backs are not (vulkan/two_sided.h).
// ============================================================================

#include "asset_pipeline/gltf_import.h"
#include "asset_pipeline/model_import.h"
#include "collider_mesh.h"                  // the triangles a Mesh collider takes from a file
#include "mesh_tangents.h"
#include "test_models.h"
#include "vulkan/card_vertex.h"
#include "vulkan/ready_model_file.h"        // a finished model, kept from one start to the next
#include "vulkan/vulkan_gltf_loader.h"      // what the renderer draws
#include "vulkan/vulkan_scene_mesh.h"
#include "vulkan/two_sided.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <iterator>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace schizo::assets;
using namespace testmodels;

namespace {

int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& what) {
    ok ? ++g_pass : ++g_fail;
    std::printf("  %s %s\n", ok ? "OK  " : "FAIL", what.c_str());
}

std::string utf8(const fs::path& p) { const std::u8string s = p.generic_u8string(); return std::string(s.begin(), s.end()); }
bool near(double a, double b, double by = 1e-3) { return std::fabs(a - b) < by; }
V3 minus(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }

std::vector<ImportedVertex> corners(const ImportedMeshData& m) {
    std::vector<ImportedVertex> v(m.vertices.size() / sizeof(ImportedVertex));
    std::memcpy(v.data(), m.vertices.data(), v.size() * sizeof(ImportedVertex));
    return v;
}

/// What is wrong with this face, empty when nothing is: its four corners where they
/// belong, each with its corner of the picture, the normals, and the front.
std::string wrong(const ImportedScene& s, const V3 (&at)[4], V3 normal, bool textured = true) {
    static const double uv[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};   // v = 0 is the top
    if (s.meshes.size() != 1) return std::to_string(s.meshes.size()) + " meshes";
    if (s.nodes.size() != 1) return std::to_string(s.nodes.size()) + " nodes";
    std::vector<ImportedVertex> v = corners(s.meshes[0]);
    const std::vector<uint32_t>& idx = s.meshes[0].indices;
    if (idx.size() != 6) return std::to_string(idx.size()) + " indices";
    const float* m = s.nodes[0].local_xform;              // where the node puts it
    const Place p = {{m[0], m[1], m[2]}, {m[4], m[5], m[6]}, {m[8], m[9], m[10]}, {m[12], m[13], m[14]}};
    const double size = dot(p.x, cross(p.y, p.z));
    const Place normals = {cross(p.y, p.z), cross(p.z, p.x), cross(p.x, p.y), {}};   // the inverse transpose, but for the size
    for (ImportedVertex& c : v) {
        const V3 q = placed(p, {c.px, c.py, c.pz}), n = unit(turned(normals, {c.nx * size, c.ny * size, c.nz * size}));
        c.px = static_cast<float>(q.x); c.py = static_cast<float>(q.y); c.pz = static_cast<float>(q.z);
        c.nx = static_cast<float>(n.x); c.ny = static_cast<float>(n.y); c.nz = static_cast<float>(n.z);
    }
    char b[200];
    bool seen[4] = {};
    int without[2] = {0 + 1 + 2 + 3, 0 + 1 + 2 + 3};     // the corner each triangle leaves out
    for (size_t t = 0; t < idx.size(); ++t) {
        const uint32_t i = idx[t];
        if (i >= v.size()) return "an index outside";
        int k = -1;
        for (int c = 0; c < 4; ++c) if (near(v[i].px, at[c].x) && near(v[i].py, at[c].y) && near(v[i].pz, at[c].z)) k = c;
        if (k < 0) { std::snprintf(b, sizeof b, "a corner at %.3f %.3f %.3f", v[i].px, v[i].py, v[i].pz); return b; }
        seen[k] = true;
        without[t / 3] -= k;
        if (textured && (!near(v[i].u, uv[k][0]) || !near(v[i].v, uv[k][1]))) {
            std::snprintf(b, sizeof b, "corner %d has the picture's %.2f %.2f, not %.0f %.0f", k, v[i].u, v[i].v, uv[k][0], uv[k][1]);
            return b;
        }
        if (dot({v[i].nx, v[i].ny, v[i].nz}, normal) < 0.9999) { std::snprintf(b, sizeof b, "a normal %.3f %.3f %.3f, not %.3f %.3f %.3f", v[i].nx, v[i].ny, v[i].nz, normal.x, normal.y, normal.z); return b; }
    }
    if (!seen[0] || !seen[1] || !seen[2] || !seen[3]) return "a corner is missing";
    if (std::abs(without[0] - without[1]) != 2) return "the two triangles lie on each other";
    for (size_t t = 0; t < 6; t += 3) {
        auto p = [&](size_t k) { return V3{v[idx[t + k]].px, v[idx[t + k]].py, v[idx[t + k]].pz}; };
        if (dot(cross(minus(p(1), p(0)), minus(p(2), p(0))), normal) <= 0) return "the front is the back";
    }
    return {};
}
void check_face(const std::string& what, const ImportedScene& s, const V3 (&at)[4], V3 normal, bool textured = true) {
    const std::string w = wrong(s, at, normal, textured);
    check(w.empty(), what + (w.empty() ? "" : ": " + w));
}

/// Corners that lie where they are, three for each triangle, as a model to judge.
ImportedScene as_model(const std::vector<ImportedVertex>& v) {
    ImportedScene s;
    ImportedMeshData m;
    m.vertices.resize(v.size() * sizeof(ImportedVertex));
    if (!v.empty()) std::memcpy(m.vertices.data(), v.data(), m.vertices.size());
    for (size_t i = 0; i < v.size(); ++i) m.indices.push_back(static_cast<uint32_t>(i));
    s.meshes.push_back(std::move(m));
    s.nodes.push_back(CookedNode{});
    return s;
}
/// What is wrong with this face in any of the three that read a glTF: the cooked file, the
/// picture and the Mesh collider. In the picture the tangents count too, along `across`, and
/// cross(normal, tangent) * w up in the picture: a normal map is lit by them.
std::string wrong_in_any(const std::string& file, const V3 (&at)[4], V3 normal, V3 across = {1, 0, 0}, bool slanted = false) {
    std::string why;
    ImportedScene cooked;
    if (!import_gltf(file, cooked, &why)) return "not read: " + why;
    if (const std::string w = wrong(cooked, at, normal); !w.empty()) return "the cooked file has " + w;

    const auto parsed = gws::renderer::gpu::GltfLoader::parse(file);
    if (!parsed) return "the renderer does not read it";
    std::vector<ImportedVertex> drawn;
    std::string tangents;
    for (const gws::renderer::gpu::SceneVertex& v : gws::renderer::gpu::GltfLoader::corners(*parsed)) {
        drawn.push_back({v.position.x, v.position.y, v.position.z, v.normal.x, v.normal.y, v.normal.z, v.uv.x, v.uv.y});
        if (dot({v.tangent.x, v.tangent.y, v.tangent.z}, across) < 0.9999 || v.tangent.w != 1.0f) {
            char b[120];
            std::snprintf(b, sizeof b, "the picture has a tangent %.3f %.3f %.3f, %.0f", v.tangent.x, v.tangent.y, v.tangent.z, v.tangent.w);
            tangents = b;
        }
    }
    if (const std::string w = wrong(as_model(drawn), at, normal); !w.empty()) return "the picture has " + w;
    if (!tangents.empty()) return tangents;

    // What the head of the file says of itself, without its numbers: how far it reaches and how
    // much it shows. The models of a scene are put in order by that before they are read.
    gws::renderer::gpu::GltfLoader::Header head;
    if (!gws::renderer::gpu::GltfLoader::peek(file, head)) return "its head is not read";
    glm::vec3 lo(1e30f), hi(-1e30f);
    for (const ImportedVertex& v : drawn) { lo = glm::min(lo, glm::vec3(v.px, v.py, v.pz)); hi = glm::max(hi, glm::vec3(v.px, v.py, v.pz)); }
    // A slanted part is said to be larger than it is: only the box of its own points is known.
    const glm::vec3 under = lo - head.box.min, over = head.box.max - hi;
    const float     least = std::min({under.x, under.y, under.z, over.x, over.y, over.z}), most = std::max({under.x, under.y, under.z, over.x, over.y, over.z});
    if (least < -0.001f || most > (slanted ? glm::distance(lo, hi) : 0.001f) || head.triangles != drawn.size() / 3 || head.bytes == 0) {
        char b[200];
        std::snprintf(b, sizeof b, "its head says %.3f %.3f %.3f to %.3f %.3f %.3f and %llu triangles", head.box.min.x, head.box.min.y, head.box.min.z,
                      head.box.max.x, head.box.max.y, head.box.max.z, static_cast<unsigned long long>(head.triangles));
        return b;
    }

    std::vector<glm::vec3> solid;
    if (!schizo::editor::collider_triangles(file, solid)) return "the collider does not read it";
    std::vector<ImportedVertex> touched;
    for (size_t i = 0; i + 2 < solid.size(); i += 3) {
        const glm::vec3 n = glm::normalize(glm::cross(solid[i + 1] - solid[i], solid[i + 2] - solid[i]));
        for (size_t k = 0; k < 3; ++k) touched.push_back({solid[i + k].x, solid[i + k].y, solid[i + k].z, n.x, n.y, n.z, 0, 0});
    }
    if (const std::string w = wrong(as_model(touched), at, normal, false); !w.empty()) return "the collider has " + w;
    return {};
}

/// The material of the first mesh, and its picture: "" = none, the file, or "inside".
const CookedMaterial& paint(const ImportedScene& s) { return s.materials.at(static_cast<size_t>(s.nodes.at(0).material)); }
std::string picture(const ImportedScene& s) {
    const size_t m = static_cast<size_t>(s.nodes.at(0).material);
    if (m < s.albedo.size() && s.albedo[m].image >= 0) return s.images.at(static_cast<size_t>(s.albedo[m].image)).bytes == kPicture ? "inside" : "inside, damaged";
    return albedo_path(s, m);
}
/// The box around a model, and how many triangles it has.
struct Extent { V3 lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30}; size_t triangles = 0; };
Extent extent(const ImportedScene& s) {
    Extent e;
    for (const ImportedMeshData& m : s.meshes) {
        e.triangles += m.indices.size() / 3;
        for (const ImportedVertex& v : corners(m)) {
            e.lo = {std::fmin(e.lo.x, v.px), std::fmin(e.lo.y, v.py), std::fmin(e.lo.z, v.pz)};
            e.hi = {std::fmax(e.hi.x, v.px), std::fmax(e.hi.y, v.py), std::fmax(e.hi.z, v.pz)};
        }
    }
    return e;
}
bool same(const Extent& a, const Extent& b) {
    return a.triangles == b.triangles && near(a.lo.x, b.lo.x, 0.01) && near(a.lo.y, b.lo.y, 0.01) && near(a.lo.z, b.lo.z, 0.01) &&
           near(a.hi.x, b.hi.x, 0.01) && near(a.hi.y, b.hi.y, 0.01) && near(a.hi.z, b.hi.z, 0.01);
}
bool there(const std::string& path) { std::error_code ec; return fs::exists(fs::path(std::u8string(path.begin(), path.end())), ec); }

/// What is wrong with the colours of a plate's corners: "" = nothing. A corner is known by its
/// place in the picture. `channels` 0: the file has none, all are white.
std::string wrong_colors(const std::string& file, size_t channels) {
    const auto parsed = gws::renderer::gpu::GltfLoader::parse(file);
    if (!parsed) return "not read";
    const auto at = gws::renderer::gpu::GltfLoader::corners(*parsed);
    const auto colors = gws::renderer::gpu::GltfLoader::corner_colors(*parsed);
    if (at.size() != 6 || colors.size() != 6) return std::to_string(at.size()) + " corners, " + std::to_string(colors.size()) + " colours";
    for (size_t i = 0; i < 6; ++i) {
        const int corner = at[i].uv.y > 0.5f ? (at[i].uv.x > 0.5f ? 1 : 0) : (at[i].uv.x > 0.5f ? 2 : 3);
        for (size_t k = 0; k < 4; ++k) {
            const double should = k < channels ? kColors[corner][k] : 1.0;
            if (std::fabs(colors[i][static_cast<int>(k)] - should) > 0.002)
                return "corner " + std::to_string(corner) + ", channel " + std::to_string(k) + ": " + std::to_string(colors[i][static_cast<int>(k)]) + " for " + std::to_string(should);
        }
    }
    return {};
}

int run() {
    std::printf("=== modelimport_check ===\n");
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / "gws_modelimport_check";
    fs::remove_all(dir, ec);
    std::string why;

    std::printf("[0] The colours of a model's corners\n");
    {
        fs::create_directories(dir / "colors");
        const V3 four[4] = {{0, 0, 0}, {1, 0, 0}, {1, 2, 0}, {0, 2, 0}};
        How h;
        Face plate{{four[0], four[1], four[2], four[3]}, {0, 0, 1}};
        h.face = &plate;
        for (const auto& [type, name] : {std::pair{0, "none"}, {5121, "in bytes"}, {5123, "in two bytes"}, {5126, "as floats"}})
            for (const size_t channels : {size_t{3}, size_t{4}})
                for (const bool normals : {true, false}) {
                    if (type == 0 && channels == 3) continue;
                    const fs::path file = dir / "colors" / (std::to_string(type) + "_" + std::to_string(channels) + (normals ? "" : "_flat") + ".gltf");
                    write(file, gltf(h, {.normals = normals, .color = type, .channels = channels}));
                    const std::string w = wrong_colors(file.string(), type ? channels : 0);
                    check(w.empty(), std::string(name) + (type ? ", " + std::to_string(channels) + " channels" : "") + (normals ? "" : ", without normals") + (w.empty() ? "" : ": " + w));
                }
        // A point on the seam of a mirrored picture becomes two: the new one has the old one's colour.
        std::vector<gws::renderer::gpu::SceneVertex> v(4);
        v[0].position = {0, 0, 0}; v[1].position = {0, 1, 0}; v[2].position = {1, 0, 0}; v[3].position = {-1, 0, 0};
        v[0].uv = {0, 1}; v[1].uv = {0, 0}; v[2].uv = {1, 1}; v[3].uv = {1, 1};
        for (auto& p : v) p.normal = {0, 0, 1};
        std::vector<uint32_t> corners{0, 2, 1, 0, 1, 3}, copied;
        gws::renderer::generate_tangents(v, corners, &copied);
        std::vector<VertexColor> colors;
        add_vertex_colors(colors, 3, 4, {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 1, 1, 1, 1, 0, 1}, copied);
        check(v.size() == 6 && copied == std::vector<uint32_t>{0, 1} && colors.size() == 9 && colors[2] == kWhiteCorner && colors[7] == colors[3] && colors[8] == colors[4] && colors[7] != colors[8],
              "a point that becomes two keeps its colour, and the part before it stays white");
        colors.clear();
        add_vertex_colors(colors, 3, 4, {});
        check(colors.empty(), "and a model without any keeps none");
    }

    std::printf("[1] The plate in every format: 1 m wide, 2 m high, standing, its picture the right way up:\n");
    for (const std::string& file : write_plates(dir)) {
        const std::string name = file.substr(file.find_last_of('/') + 1);
        ImportedScene s;
        const bool ok = name == "plate.gltf" ? import_gltf(file, s) : import_model(file, s, &why);
        check(ok, name + " is read" + (ok ? "" : ": " + why));
        if (!ok) continue;
        check_face(name + ": where it is, its picture's corners, its front", s, kPlate.corner, kPlate.normal);
        const CookedMaterial& m = paint(s);
        check(near(m.base_color[0], 1) && near(m.base_color[1], 1) && near(m.base_color[2], 1) && near(m.base_color[3], 1),
              name + ": nothing darkens the picture");
        const std::string p = picture(s);
        const bool inside = name == "plate_z_inside.fbx" || name == "plate.usdz";
        check(inside ? p == "inside" : there(p), name + ": the picture is there (" + (inside ? p : p.substr(p.find_last_of('/') + 1)) + ")");
    }

    std::printf("[2] Colours and values a file names, or does not:\n");
    {
        How grey;                                  // an exporter's grey beside the picture
        grey.colour = "0.8,0.8,0.8"; grey.unit = 0.01;
        write(dir / "grey.fbx", fbx(grey));
        ImportedScene s;
        check(import_model(utf8(dir / "grey.fbx"), s, &why) && near(paint(s).base_color[0], 1), "FBX: a picture takes the place of the colour");
        check(near(paint(s).roughness, 1), "FBX: no roughness in the file is rough, not a mirror");
        How plain;
        plain.picture.clear(); plain.colour = "0.2,0.4,0.6";
        write(dir / "plain.fbx", fbx(plain)); write(dir / "plain.usda", usda(plain));
        for (const char* n : {"plain.fbx", "plain.usda"}) {
            ImportedScene c;
            const bool ok = import_model(utf8(dir / n), c, &why);
            check(ok && near(paint(c).base_color[0], 0.2) && near(paint(c).base_color[1], 0.4) && near(paint(c).base_color[2], 0.6) && picture(c).empty(),
                  std::string(n) + ": its colour, no picture");
        }
        How no_unit;
        no_unit.unit = 0.01; no_unit.says_unit = false;
        write(dir / "no_unit.usda", usda(no_unit));
        ImportedScene u;
        import_model(utf8(dir / "no_unit.usda"), u, &why);
        check_face("USD: without a unit it is in centimetres", u, kPlate.corner, kPlate.normal);
    }

    std::printf("[3] A slanted face on a node moved, turned by 90 degrees, mirrored and scaled unevenly:\n");
    {
        // Scaled by -2, 1, 0.5, turned about Y (x -> -z, z -> x), moved by 1, 2, 3.
        V3 at[4];
        for (int c = 0; c < 4; ++c) {
            const V3 p = {kSlanted.corner[c].x * -2, kSlanted.corner[c].y, kSlanted.corner[c].z * 0.5};
            at[c] = {p.z + 1, p.y + 2, -p.x + 3};
        }
        const V3 n = unit({kSlanted.normal.x / -2, kSlanted.normal.y, kSlanted.normal.z / 0.5});
        const V3 normal = {n.z, n.y, -n.x};
        How h;
        h.face = &kSlanted; h.placed = true;
        write(dir / "placed.usda", usda(h));
        h.unit = 0.01;
        write(dir / "placed.fbx", fbx(h));
        for (const char* file : {"placed.fbx", "placed.usda"}) {
            ImportedScene s;
            import_model(utf8(dir / file), s, &why);
            check_face(std::string(file) + ": corners, normals, front", s, at, normal);
        }
        // glTF: three nodes below each other, turned any way and scaled unevenly between the
        // turns, one of them a mirror. The face lies somewhere in the file, and they bring it back.
        const std::vector<Node> chain = {{{3, -1, 2}, {0, 1, 0}, 30, {2, 1, 0.5}}, {{1, 4, 0}, unit({1, 2, 2}), 40, {1, -3, 1}}, {{0, 0.5, -2}, unit({2, -1, 0}), -65, {0.5, 1, 2}}};
        const Face lies = brought_back(place_of(chain), kSlanted);
        How g;
        g.face = &lies;
        write(dir / "placed.gltf", gltf(g, {.order = {0, 2, 1, 0, 3, 2}, .nodes = nodes_json(chain)}));
        const std::string w = wrong_in_any(utf8(dir / "placed.gltf"), kSlanted.corner, kSlanted.normal, {1, 0, 0}, true);
        check(w.empty(), "placed.gltf: the picture, the collider and the cooked file" + (w.empty() ? "" : ": " + w));
    }

    std::printf("[4] A left-handed USD mesh, and one with two materials:\n");
    {
        How h;
        h.left_handed = true;
        write(dir / "left.usda", usda(h));
        h.normals = false;
        write(dir / "left_bare.usda", usda(h));
        for (const char* file : {"left.usda", "left_bare.usda"}) {
            ImportedScene s;
            import_model(utf8(dir / file), s, &why);
            check_face(std::string(file) + ": front and normals", s, kPlate.corner, kPlate.normal);
        }
        // Two faces: the plate, and the same one 5 m behind it with a material of its own.
        std::string two = usda(How{});
        auto swap = [&](const std::string& a, const std::string& b) {
            const size_t i = two.find(a);
            check(i != std::string::npos, "the test file has '" + a.substr(0, 24) + "...'");
            if (i != std::string::npos) two.replace(i, a.size(), b);
        };
        swap("faceVertexCounts = [4]", "faceVertexCounts = [4, 4]");
        swap("faceVertexIndices = [0, 1, 2, 3]", "faceVertexIndices = [0, 1, 2, 3, 4, 5, 6, 7]");
        swap("(-0.5, 2, 0)]", "(-0.5, 2, 0), (-0.5, 0, -5), (0.5, 0, -5), (0.5, 2, -5), (-0.5, 2, -5)]");
        swap("(0, 0, 1)] ( interpolation", "(0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1), (0, 0, 1)] ( interpolation");
        swap("(0, 1)] ( interpolation", "(0, 1), (0, 0), (1, 0), (1, 1), (0, 1)] ( interpolation");
        swap("rel material:binding = </root/paint>\n",
             "rel material:binding = </root/paint>\n        def GeomSubset \"back\"\n        {\n            uniform token elementType = \"face\"\n            uniform token familyName = \"materialBind\"\n"
             "            int[] indices = [1]\n            rel material:binding = </root/other>\n        }\n");
        write(dir / "two.usda", two);
        ImportedScene s;
        const bool ok = import_model(utf8(dir / "two.usda"), s, &why);
        check(ok && s.meshes.size() == 2 && s.nodes.size() == 2, "two materials give two meshes" + (ok ? " (" + std::to_string(s.meshes.size()) + ")" : ": " + why));
        for (size_t i = 0; ok && i < s.nodes.size() && s.meshes.size() == 2; ++i) {
            const std::vector<ImportedVertex> v = corners(s.meshes[i]);
            const bool behind = v[0].pz < -1;
            const CookedMaterial& m = s.materials.at(static_cast<size_t>(s.nodes[i].material));
            check(v.size() == 4 && s.meshes[i].indices.size() == 6 && (behind ? near(m.base_color[1], 0.9) : near(m.base_color[1], 1)),
                  behind ? "the one behind is green and has only its own corners" : "the one in front has the picture and only its own corners");
        }
    }

    std::printf("[5] Names: Cyrillic, spaces, long paths, a path of another computer:\n");
    {
        const fs::path away = dir / fs::path(std::u8string(u8"Папка с моделями"));
        How h;
        h.picture = "My picture.png";
        write(away / "My picture.png", picture_text());
        write(away / fs::path(std::u8string(u8"Моя тарелка.obj")), obj(h, "My plate.mtl"));
        write(away / "My plate.mtl", mtl(h));
        write(away / fs::path(std::u8string(u8"Моя тарелка.usda")), usda(h));
        write(away / fs::path(std::u8string(u8"Моя тарелка.usdz")), usdz({{"p.usda", usda(h)}, {"My picture.png", picture_text()}}));
        How g = h;
        g.picture = "My%20picture.png";     // glTF writes the name of a file as a URI
        write(away / fs::path(std::u8string(u8"Моя тарелка.gltf")), gltf(g));
        for (const std::string& file : {utf8(away / fs::path(std::u8string(u8"Моя тарелка.gltf"))), write_gltf_ways(away).front()}) {
            ImportedScene s;
            const bool ok = import_gltf(file, s) && wrong(s, kPlate.corner, kPlate.normal).empty();
            check(ok && there(picture(s)), file.substr(file.find_last_of('/') + 1) + ": the model and its picture");
        }
        How f = h;
        f.unit = 0.01; f.picture = "..\\\\textures\\\\My picture.png";     // Windows slashes, a folder that is not there
        write(away / fs::path(std::u8string(u8"Моя тарелка.fbx")), fbx(f));
        for (const char8_t* n : {u8"Моя тарелка.obj", u8"Моя тарелка.usda", u8"Моя тарелка.usdz", u8"Моя тарелка.fbx"}) {
            const std::string file = utf8(away / fs::path(std::u8string(n)));
            ImportedScene s;
            const bool ok = import_model(file, s, &why);
            const std::string p = ok ? picture(s) : why;
            check(ok && (p == "inside" || there(p)), file.substr(file.find_last_of('.')) + ": the model and its picture (" + (p == "inside" ? p : p.substr(p.find_last_of('/') + 1)) + ")");
        }
        fs::path far_off = dir;     // further than 127 letters, not as far as the 260 of Windows
        while (utf8(far_off).size() < 170) far_off /= std::string(40, 'd');
        write(far_off / "updown.png", picture_text());
        write(far_off / "plate.mtl", mtl(How{}));
        write(far_off / "plate.obj", obj(How{}, "plate.mtl"));
        How cm;
        cm.unit = 0.01;
        write(far_off / "plate.fbx", fbx(cm));
        write(far_off / "plate.usda", usda(How{}));
        write(far_off / "plate.gltf", gltf(How{}));
        for (const char* n : {"plate.obj", "plate.fbx", "plate.usda", "plate.gltf"}) {
            const std::string file = utf8(far_off / n);
            ImportedScene s;
            const bool ok = file.ends_with(".gltf") ? import_gltf(file, s) : import_model(file, s, &why);
            const std::string p = ok ? picture(s) : why;
            check(ok && p.size() > 128 && there(p), std::string(n) + ": a picture whose path has " + std::to_string(p.size()) + " letters");
        }
    }

    std::printf("[6] The ways a glTF keeps its triangles and places them, the same in the picture, the collider and the cooked file,\n"
                "    and files that are not what they say (refused with a reason, never a crash):\n");
    {
        for (const std::string& file : write_gltf_ways(dir / "ways")) {
            const std::string w = wrong_in_any(file, kPlate.corner, kPlate.normal);
            check(w.empty(), file.substr(file.find_last_of('/') + 1) + (w.empty() ? "" : ": " + w));
        }
        // Without normals a triangle is flat. Two that face the same way share the points where
        // they meet: a city without normals would be half as large again. Two that do not, don't.
        Face folded = kPlate;
        folded.corner[3].z = 1;
        How bent;
        bent.face = &folded;
        write(dir / "ways" / "folded.gltf", gltf(bent, {.normals = false}));
        for (const auto& [n, points] : {std::pair<const char*, size_t>{"flat.gltf", 4}, {"folded.gltf", 6}}) {
            ImportedScene s;
            const bool ok = import_gltf(utf8(dir / "ways" / n), s) && s.meshes.size() == 1;
            const std::vector<ImportedVertex> v = ok ? corners(s.meshes[0]) : std::vector<ImportedVertex>{};
            bool own = v.size() == points && s.meshes[0].indices.size() == 6;
            for (size_t t = 0; own && t < 6; t += 3) {
                const auto at = [&](size_t k) { const ImportedVertex& c = v[s.meshes[0].indices[t + k]]; return V3{c.px, c.py, c.pz}; };
                const V3 facing = unit(cross(minus(at(1), at(0)), minus(at(2), at(0))));
                for (size_t k = 0; k < 3; ++k) { const ImportedVertex& c = v[s.meshes[0].indices[t + k]]; own = own && dot({c.nx, c.ny, c.nz}, facing) > 0.9999; }
            }
            check(own, std::string(n) + ": two flat triangles have " + std::to_string(v.size()) + " points, and each its own direction");
        }
        // Tangents that are in the file are taken as they are, also where others would be
        // calculated. The second file has them in one byte each.
        const std::vector<Node> up = {{{0, 1, 0}, {0, 1, 0}, 180, {2, 4, 1}}};
        const Face lies = brought_back(place_of(up), kPlate);
        How g;
        g.face = &lies;
        write(dir / "ways" / "own_tangents.gltf", gltf(How{}, {.tangent = {0, 1, 0, 1}}));
        write(dir / "ways" / "small_tangents.gltf", gltf(g, {.tangent = {0, 1, 0, 1}, .small = true, .nodes = nodes_json(up)}));
        for (const char* n : {"own_tangents.gltf", "small_tangents.gltf"}) {
            const std::string w = wrong_in_any(utf8(dir / "ways" / n), kPlate.corner, kPlate.normal, {0, 1, 0});
            check(w.empty(), std::string(n) + ": the file's tangents, not calculated ones" + (w.empty() ? "" : ": " + w));
        }
        const std::vector<std::string> broken = write_gltf_broken(dir / "broken");
        const char* reason[] = {"'not here.bin' is not there", "'short.bin' is cut off", "cut off", "cut off", "is not there"};
        for (size_t i = 0; i < broken.size(); ++i) {
            ImportedScene s;
            why.clear();
            const bool ok = import_gltf(broken[i], s, &why);
            check(!ok && why.find(reason[i]) != std::string::npos, broken[i].substr(broken[i].find_last_of('/') + 1) + ": " + (ok ? "taken for a model" : why));
        }
        std::vector<std::string> good = write_plates(dir / "cut");
        write(dir / "cut" / "plate.glb", glb(gltf(How{})));
        good.push_back(utf8(dir / "cut" / "plate.glb"));
        for (const std::string& file : good) {
            if (file.ends_with(".obj")) continue;    // an OBJ cut off is a smaller OBJ
            const bool is_gltf = file.ends_with(".gltf") || file.ends_with(".glb");
            std::string text;
            { std::ifstream in(file, std::ios::binary); text.assign(std::istreambuf_iterator<char>(in), {}); }
            int refused = 0, read = 0;
            bool said = true;
            for (int part = 0; part < 16; ++part) {
                write(file, text.substr(0, text.size() * static_cast<size_t>(part) / 16));
                ImportedScene s;
                why.clear();
                if (is_gltf ? import_gltf(file, s, &why) : import_model(file, s, &why)) ++read; else { ++refused; said = said && !why.empty() && s.meshes.empty(); }
            }
            check(refused >= 8 && said, file.substr(file.find_last_of('/') + 1) + ", cut off in 16 places: " + std::to_string(refused) + " refused with a reason, " + std::to_string(read) + " still a model");
        }
        for (const char* n : {"noise.fbx", "noise.usdz", "noise.usdc", "noise.usd", "noise.obj", "noise.blend"}) {
            write(dir / n, std::string(3000, '\x7f'));
            ImportedScene s;
            why.clear();
            const bool ok = import_model(utf8(dir / n), s, &why);
            check(!ok && !why.empty(), std::string(n) + ": " + (ok ? "taken for a model" : why.substr(0, 60)));
        }
        ImportedScene s;
        const bool ok = import_model(utf8(dir / "nothing here.fbx"), s, &why);
        check(!ok && !why.empty(), "a file that is not there: " + why);
    }

    // Materials with two sides: what a file says of them, and which of its parts are closed
    // bodies, whose backs no one sees and are not drawn.
    std::printf("[7] Surfaces with two sides, and closed bodies:\n");
    {
        using namespace gws::renderer::gpu;
        const auto both = [](std::string text) {
            const std::string at = R"("materials":[{)";
            return text.replace(text.find(at), at.size(), at + R"("doubleSided":true,)");
        };
        const auto sides = [&](const char* name, const std::string& text) {
            write(dir / "sides" / name, text);
            const auto parsed = GltfLoader::parse(utf8(dir / "sides" / name));
            return parsed ? GltfLoader::part_sides(*parsed) : std::vector<GltfLoader::PartSides>{};
        };
        const auto one = sides("one.gltf", gltf(How{})), two = sides("two.gltf", both(gltf(How{})));
        check(one.size() == 1 && !one[0].two_sided && two.size() == 1 && two[0].two_sided && !two[0].closed, "a glTF plate has one side, and two when the file says so");
        const auto mirror = sides("mirror.gltf", both(gltf(How{}, {.nodes = R"([{"mesh":0,"scale":[-1,1,1]}])"})));
        check(mirror.size() == 1 && mirror[0].two_sided && mirror[0].corners_turned, "one on a node that mirrors it has its corners turned round");
        ImportedScene s;
        How u;
        write(dir / "sides" / "one.usda", usda(u));
        const bool plain = import_model(utf8(dir / "sides" / "one.usda"), s, &why) && std::find(s.two_sided.begin(), s.two_sided.end(), true) == s.two_sided.end();
        u.more = "        uniform bool doubleSided = 1\n";
        write(dir / "sides" / "two.usda", usda(u));
        const bool said = import_model(utf8(dir / "sides" / "two.usda"), s, &why) && static_cast<size_t>(s.nodes.at(0).material) < s.two_sided.size() &&
                          s.two_sided[static_cast<size_t>(s.nodes[0].material)];
        check(plain && said, "a USD mesh too, by the material it uses");

        // A box of six faces, each with corners of its own, as every format has them.
        struct Body { std::vector<SceneVertex> points; std::vector<uint32_t> corners; std::vector<Submesh> parts; };
        const auto add_box = [](Body& b, glm::vec3 at, int faces, int parts) {
            for (int f = 0; f < faces; ++f) {
                const int   axis = f / 2;
                const float way  = f % 2 ? 1.0f : -1.0f;
                glm::vec3 n(0.0f), x(0.0f), y(0.0f);
                n[axis] = way; x[(axis + 1) % 3] = way; y[(axis + 2) % 3] = 1.0f;   // cross(x, y) = n
                const uint32_t first = static_cast<uint32_t>(b.points.size());
                for (const glm::vec2 c : {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(1, 1), glm::vec2(-1, 1)}) {
                    SceneVertex v{};
                    v.position = at + n + x * c.x + y * c.y;
                    v.normal   = n;
                    b.points.push_back(v);
                }
                if (f * parts / 6 != (f - 1) * parts / 6 || f == 0) {
                    b.parts.push_back({});
                    b.parts.back().lods.push_back({static_cast<uint32_t>(b.corners.size()), 0, 0.0f});
                }
                for (const uint32_t c : {0u, 1u, 2u, 0u, 2u, 3u}) b.corners.push_back(first + c);
                b.parts.back().lods[0].index_count += 6;
            }
        };
        const auto closed = [&](Body& b, std::vector<bool> open = {}) {
            mark_closed_parts(b.points, b.corners, b.parts, open);
            std::string out;
            for (const Submesh& p : b.parts) out += p.closed ? '1' : '0';
            return out;
        };
        Body box, lidless, halves, cut, apart;
        add_box(box, {}, 6, 1);
        check(closed(box) == "1", "a box is closed, though no two of its faces share a point");
        add_box(lidless, {}, 5, 1);
        check(closed(lidless) == "0", "without its lid it is not");
        add_box(halves, {}, 6, 2);
        check(closed(halves) == "11", "a box of two materials is closed");
        check(closed(halves, {false, true}) == "00", "but not when one of them can be seen through");
        add_box(apart, {}, 6, 1);
        add_box(apart, {5, 0, 0}, 5, 1);
        check(closed(apart) == "10", "an open box beside a closed one leaves that closed");
        // Turned inside out by turning every triangle round.
        cut = box;
        for (size_t t = 0; t + 2 < cut.corners.size(); t += 3) std::swap(cut.corners[t + 1], cut.corners[t + 2]);
        check(closed(cut) == "0", "one that is inside out is not: its backs are what there is to see");
        std::swap(box.corners[1], box.corners[2]);
        check(closed(box) == "0", "nor one with a single triangle turned round");
        std::swap(box.corners[1], box.corners[2]);

        // What is drawn of it.
        closed(box); closed(lidless);
        MaterialUniforms plain_look, look;
        look.sheen.w = 1.0f;
        const glm::mat4 here(1.0f), mirrored(glm::vec4(-1, 0, 0, 0), glm::vec4(0, 1, 0, 0), glm::vec4(0, 0, 1, 0), glm::vec4(0, 0, 0, 1));
        const auto drawn = [&](const MaterialUniforms& m, const Submesh& p, const glm::mat4& at, bool mesh_both = false) {
            return draw_sides(mesh_both, m, p, at);
        };
        check(drawn(plain_look, lidless.parts[0], here) == DrawSides::Front && drawn(plain_look, lidless.parts[0], mirrored) == DrawSides::Front,
              "a material with one side is drawn from one");
        check(drawn(look, lidless.parts[0], here) == DrawSides::BothTurned, "one with two sides from both");
        check(drawn(look, box.parts[0], here) == DrawSides::Front, "a closed body from one, so it costs what it did");
        MaterialUniforms holes = look;
        holes.emissive_factor.a = 0.5f;
        check(drawn(holes, box.parts[0], here) == DrawSides::BothTurned, "but from both with holes in it");
        Submesh turned = box.parts[0];
        turned.corners_turned = true;
        check(drawn(look, box.parts[0], mirrored) == DrawSides::BothMirrored && drawn(look, turned, mirrored) == DrawSides::Front,
              "a mirrored object from both, unless its corners were turned round for it");
        check(drawn(look, box.parts[0], here, true) == DrawSides::Both, "a mesh whose corners run either way as ever");
        check(!shows_backs(plain_look, lidless.parts[0]) && shows_backs(look, lidless.parts[0]) && !shows_backs(look, box.parts[0]), "and rays go by the same");

        // What it costs to find out: a grid of 700 x 700 squares, a million triangles.
        Body large;
        constexpr uint32_t n = 700;
        for (uint32_t y = 0; y <= n; ++y)
            for (uint32_t x = 0; x <= n; ++x) {
                SceneVertex v{};
                v.position = glm::vec3(x, 0, y) * 0.1f;
                large.points.push_back(v);
                const uint32_t at = y * (n + 1) + x;
                if (x < n && y < n) for (const uint32_t c : {at, at + n + 1, at + n + 2, at, at + n + 2, at + 1}) large.corners.push_back(c);
            }
        large.parts.push_back({});
        large.parts[0].lods.push_back({0, static_cast<uint32_t>(large.corners.size()), 0.0f});
        const auto  start = std::chrono::steady_clock::now();
        const bool  open  = closed(large) == "0";
        const auto  took  = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        check(open, "a field is open (looked at in " + std::to_string(took) + " ms, " + std::to_string(large.corners.size() / 3) + " triangles)");
    }

    // The samples that come with the reader, once as text and once binary. A number
    // like 0.01 lies in a binary file as eight bytes; the reader, optimised, once read
    // all of those as 0, and with a unit of 0 the model is nowhere.
    std::printf("[8] Binary USD files are what their text files are:\n");
    const std::string samples = "third_party/tinyusdz/models/";
    std::vector<std::pair<std::string, Extent>> binary;
    const char* pairs[][2] = {{"blendshape", "blendshape.usda"}, {"skintest", "skintest.usda"}, {"translated-cube", "translated-cube.usda"},
                              {"texture-cat-plane", "texture-cat-plane-token-var.usda"}};    // its .usda is another plane
    for (const auto& [n, as_text] : pairs) {
        ImportedScene text, bin;
        const bool ok = import_model(samples + as_text, text, &why) && import_model(samples + n + ".usdc", bin, &why);
        const Extent a = extent(text), b = extent(bin);
        char size[80];
        std::snprintf(size, sizeof size, "%.2f x %.2f x %.2f m, %zu triangles", b.hi.x - b.lo.x, b.hi.y - b.lo.y, b.hi.z - b.lo.z, b.triangles);
        check(ok && same(a, b), std::string(n) + (ok ? std::string(": ") + size : ": " + why));
        binary.emplace_back(samples + n + ".usdc", a);
    }

    std::printf("[9] The same files from eight threads at once:\n");
    {
        const std::vector<std::string> files = write_plates(dir / "many");
        int bad[8] = {};
        std::vector<std::thread> threads;
        for (int t = 0; t < 8; ++t)
            threads.emplace_back([&, t] {
                for (int round = 0; round < 6; ++round)
                    for (size_t i = 1; i < files.size(); ++i) {      // the glTF has a loader of its own
                        ImportedScene s;
                        const std::string& file = files[1 + (i + static_cast<size_t>(t)) % (files.size() - 1)];
                        bad[t] += !import_model(file, s) || !wrong(s, kPlate.corner, kPlate.normal).empty();
                    }
                for (const auto& [file, as_text] : binary) {
                    ImportedScene s;
                    bad[t] += !import_model(file, s) || !same(extent(s), as_text);
                }
            });
        for (std::thread& t : threads) t.join();
        int all = 0;
        for (const int b : bad) all += b;
        check(all == 0, "320 models read side by side, " + std::to_string(all) + " wrong");
    }

    fs::remove_all(dir, ec);
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

}  // namespace

// What the card gets of a vertex says the same as the vertex.
void packed_vertices() {
    using namespace gws::renderer::gpu;
    std::printf("A vertex as the card keeps it:\n");
    float normal_off = 0, tangent_off = 0, wood_off = 0;      // the worst angle, in degrees
    bool  codes = true;
    const auto angle = [](const glm::vec3& a, const glm::vec3& b) { return glm::degrees(std::atan2(glm::length(glm::cross(a, b)), glm::dot(a, b))); };
    const float hands[] = {-1.0f, 1.0f, 2.0f, 3.0f, 4.0f, 8.0f, 100.0f};
    const float bones[] = {101.0f, 4096.0f, 131071.0f};
    constexpr int N = 20000;
    for (int i = 0; i < N; ++i) {
        const float y = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / N, r = std::sqrt(1.0f - y * y), a = static_cast<float>(i) * 2.39996f;
        const glm::vec3 d(r * std::cos(a), y, r * std::sin(a));
        const glm::vec4 t = unpack_tangent(pack_tangent({d, hands[i % 7]})), w = unpack_tangent(pack_tangent({d, bones[i % 3]}));
        normal_off  = std::max(normal_off, angle(d, unpack_normal(pack_normal(d))));
        tangent_off = std::max(tangent_off, angle(d, glm::vec3(t)));
        wood_off    = std::max(wood_off, angle(d, glm::vec3(w)));
        codes       = codes && t.w == hands[i % 7] && w.w == bones[i % 3];
    }
    char b[120];
    std::snprintf(b, sizeof b, "a normal is off by %.4f degrees at most, a tangent by %.3f, one of a tree's wood by %.2f", normal_off, tangent_off, wood_off);
    // Half a step off both ways, where the octahedron stretches most: 1.93 degrees with 7 bits.
    check(normal_off < 0.005f && tangent_off < 0.06f && wood_off < 1.94f, b);
    check(codes, "the hand of a tangent, a plant's kind and the number of a bone stay as they are");
    bool axes = true;
    for (int k = 0; k < 3; ++k)
        for (const float s : {-1.0f, 1.0f}) {
            glm::vec3 d(0.0f);
            d[k] = s;
            axes = axes && glm::distance(unpack_normal(pack_normal(d)), d) < 1e-6f && glm::distance(glm::vec3(unpack_tangent(pack_tangent({d, 1.0f}))), d) < 1e-6f;
        }
    check(axes, "the axes are hit exactly");
    const glm::vec3 none = unpack_normal(pack_normal(glm::vec3(0.0f)));
    check(std::abs(glm::length(none) - 1.0f) < 1e-6f, "a direction of no length becomes one that has a length");
}

// A finished model comes back from its bytes as it was, and never from bytes that are not right.
void kept_model() {
    using namespace gws::renderer::gpu;
    std::printf("A model kept from one start to the next:\n");
    ReadyModel m;
    m.meshes.resize(2);                         // the second without anything: it only keeps its place
    ReadyMesh& hills = m.meshes[0];
    constexpr uint32_t n = 60;
    for (uint32_t y = 0; y <= n; ++y)
        for (uint32_t x = 0; x <= n; ++x) {
            const float h = std::sin(static_cast<float>(x) * 0.3f) * std::cos(static_cast<float>(y) * 0.2f);
            hills.vertices.push_back({{x, h, y}, glm::normalize(glm::vec3(-h, 1.0f, h)), {x * 0.1f, y * 0.1f}, {1.0f, 0.0f, 0.0f, x % 2 ? -1.0f : 1.0f}});
            hills.colors.push_back({});
            const uint32_t at = y * (n + 1) + x;
            if (x < n && y < n) for (const uint32_t c : {at, at + n + 1, at + n + 2, at, at + n + 2, at + 1}) hills.indices.push_back(c);
        }
    hills.submeshes.push_back({});
    hills.submeshes[0].lods.push_back({0, static_cast<uint32_t>(hills.indices.size()), 0.0f});
    Mesh::generate_lods(hills.vertices, hills.indices, hills.submeshes, {0.5f, 0.25f, 0.1f}, {10.0f, 20.0f, 40.0f}, hills.colors);
    make_clusters(m);
    hills.double_sided = hills.submeshes[0].closed = true;
    m.pictures.resize(2);
    m.pictures[0].file                       = "materials/M\xC3\xBCnchen.png";
    m.pictures[0].settings.srgb              = true;
    m.pictures[0].settings.sampler.address_u = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    m.pictures[1].width = 3; m.pictures[1].height = 2;
    for (uint8_t i = 0; i < 24; ++i) m.pictures[1].data.push_back(i);
    m.looks.resize(1);
    m.looks[0].numbers.roughness_factor = 0.25f;
    m.looks[0].pictures = {0, 1, -1, -1, -1};
    m.draws.push_back({0, 0, 0, glm::translate(glm::mat4(1.0f), glm::vec3(1, 2, 3)), true});
    check(to_bytes(m).empty(), "one whose points are not packed for the card is not kept");
    for (ReadyMesh& mesh : m.meshes) mesh.pack();

    const std::vector<unsigned char> bytes = to_bytes(m);
    const auto back = from_bytes(bytes);
    const auto as_is = [](const auto& a, const auto& b) { return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0); };
    // The corners of a triangle may begin at another one; its order and its front stay.
    const auto same_triangles = [](const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
        bool same = a.size() == b.size();
        for (size_t i = 0; same && i + 2 < a.size(); i += 3) {
            bool one = false;
            for (size_t turn = 0; turn < 3; ++turn) one = one || (a[i] == b[i + turn] && a[i + 1] == b[i + (turn + 1) % 3] && a[i + 2] == b[i + (turn + 2) % 3]);
            same = one;
        }
        return same;
    };
    bool same = back && back->meshes.size() == 2 && back->meshes[1].points() == 0 && back->bytes_on_card() == m.bytes_on_card() && back->triangles() == m.triangles();
    if (same) {
        const ReadyMesh &a = m.meshes[0], &b = back->meshes[0];
        same = as_is(a.card, b.card) && as_is(a.colors, b.colors) && same_triangles(a.indices, b.indices) && b.double_sided && b.submeshes.size() == 1 && b.submeshes[0].closed &&
               !b.submeshes[0].corners_turned && as_is(a.submeshes[0].lods, b.submeshes[0].lods) && as_is(a.submeshes[0].lod0_meshlets, b.submeshes[0].lod0_meshlets);
        check(a.submeshes[0].lods.size() == 4 && a.submeshes[0].lod0_meshlets.size() > 10, "it has four levels and " + std::to_string(a.submeshes[0].lod0_meshlets.size()) + " clusters");
    }
    check(same, "points, corners, levels and clusters come back as they were");
    check(back && back->pictures[0].file == m.pictures[0].file && back->pictures[0].settings.srgb && !back->pictures[0].usable() &&
          back->pictures[0].settings.sampler == m.pictures[0].settings.sampler && back->pictures[1].width == 3 && as_is(back->pictures[1].data, m.pictures[1].data),
          "a picture in a file as its name, one inside as its dots");
    check(back && back->looks[0].numbers.roughness_factor == 0.25f && back->looks[0].pictures == m.looks[0].pictures && back->draws[0].at == m.draws[0].at && back->draws[0].blend,
          "and its looks and where they are drawn");
    check(bytes.size() * 2 < m.bytes_on_card(), std::to_string(bytes.size()) + " bytes for " + std::to_string(m.bytes_on_card()) + " on the card");

    bool refused = true;
    for (size_t cut = 0; cut < bytes.size(); cut += 1 + bytes.size() / 300) refused = refused && !from_bytes({bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(cut)});
    std::vector<unsigned char> longer = bytes;
    longer.push_back(0);
    check(refused && !from_bytes(longer), "cut off anywhere, or too long, it is refused");
    size_t taken = 0;
    for (size_t i = 0; i < 3000; ++i) {         // one byte changed: refused, or still a model whose numbers stay within it
        std::vector<unsigned char> spoilt = bytes;
        spoilt[(i * 7919) % spoilt.size()] ^= static_cast<unsigned char>(1u << i % 8);
        const auto got = from_bytes(spoilt);
        if (!got) continue;
        ++taken;
        for (const ReadyMesh& mesh : got->meshes)
            for (const uint32_t c : mesh.indices) if (c >= mesh.points()) refused = false;
    }
    check(refused, "3,000 spoilt ones never point outside (" + std::to_string(taken) + " are still models; the checksum refuses those)");
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        packed_vertices();
        kept_model();
        return run();
    } catch (const std::exception& e) {      // nothing came out where a test looked for a mesh, for one
        std::printf("  FAIL it stops here: %s\n", e.what());
        return 1;
    }
}
