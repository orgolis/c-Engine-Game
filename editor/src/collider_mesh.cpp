#include "collider_mesh.h"

#include "asset_path_util.h"                // resolve_asset_path, utf8_path: as the render loader
#include "asset_pipeline/model_import.h"    // FBX and USD
#include "tinygltf.hpp"

#include <glm/gtc/type_ptr.hpp>
#include <spdlog/spdlog.h>

#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <utility>

namespace schizo::editor {
namespace {

bool from_obj(const std::string& path, std::vector<glm::vec3>& out, std::string& why) {
    // utf8_path: non-ASCII filenames (Cyrillic etc.) fail with a narrow ifstream.
    // The whole file in one read, then parsed in place with from_chars: no
    // stream or string per line (a per-line istringstream made a 30 MB model
    // take 100+ ms, and far longer when several files parse side by side --
    // they all queue on the locale and the heap).
    std::ifstream f(utf8_path(path), std::ios::binary);
    if (!f.is_open()) { why = "it cannot be opened"; return false; }
    std::string buf;
    f.seekg(0, std::ios::end);
    const std::streamoff size = f.tellg();
    if (size <= 0) { why = "it is empty"; return false; }
    buf.resize(static_cast<size_t>(size));
    f.seekg(0, std::ios::beg);
    f.read(buf.data(), size);
    buf.resize(static_cast<size_t>(f.gcount()));

    const char* p   = buf.data();
    const char* end = p + buf.size();
    auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
    auto skip_blank = [&](const char* q) { while (q < end && blank(*q)) ++q; return q; };
    auto read_float = [&](const char*& q) {
        q = skip_blank(q);
        if (q < end && *q == '+') ++q;
        float v = 0.0f;
        auto r = std::from_chars(q, end, v);
        if (r.ec == std::errc()) q = r.ptr;
        return v;
    };

    std::vector<glm::vec3> positions;
    std::vector<int> verts;
    while (p < end) {
        const char* eol = static_cast<const char*>(std::memchr(p, '\n', static_cast<size_t>(end - p)));
        if (!eol) eol = end;
        if (eol - p >= 2 && p[1] == ' ' && (p[0] == 'v' || p[0] == 'f')) {
            const char* q = p + 2;
            if (p[0] == 'v') {
                glm::vec3 v;
                v.x = read_float(q); v.y = read_float(q); v.z = read_float(q);
                positions.push_back(v);
            } else {
                // Face: each "vertex/uv/normal" spec, just the position
                // index, fan-triangulated.
                verts.clear();
                while (true) {
                    while (q < eol && blank(*q)) ++q;
                    if (q >= eol) break;
                    const char* spec_end = q;
                    while (spec_end < eol && !blank(*spec_end)) ++spec_end;
                    int vi = 0;
                    const char* num = (*q == '+') ? q + 1 : q;
                    std::from_chars(num, spec_end, vi);   // stops at the '/' (0 when it is not a number)
                    q = spec_end;
                    if (vi > 0) vi -= 1;
                    else if (vi < 0) vi += static_cast<int>(positions.size());
                    else continue;
                    if (vi < 0 || vi >= static_cast<int>(positions.size())) continue;
                    verts.push_back(vi);
                }
                for (size_t i = 1; i + 1 < verts.size(); ++i) {
                    out.push_back(positions[verts[0]]);
                    out.push_back(positions[verts[i]]);
                    out.push_back(positions[verts[i + 1]]);
                }
            }
        }
        p = eol + 1;
    }
    return true;
}

bool from_gltf(const std::string& path, const std::string& ext, std::vector<glm::vec3>& out, std::string& why) {
    tinygltf::Model model;
    tinygltf::TinyGLTF loader;
    std::string warn;
    if (!(ext == ".glb" ? loader.LoadBinaryFromFile(&model, &why, &warn, path) : loader.LoadASCIIFromFile(&model, &why, &warn, path)))
        return false;
    for (const auto& placed : model.PlacedMeshes()) {
        const glm::mat4 place = glm::make_mat4(placed.place.data());
        for (const auto& prim : model.meshes[placed.mesh].primitives) {
            const std::vector<float> at = model.Floats(prim, "POSITION", 3);
            const size_t first = out.size();
            for (const uint32_t i : model.Triangles(prim, at.size() / 3))
                out.push_back(glm::vec3(place * glm::vec4(at[i * 3], at[i * 3 + 1], at[i * 3 + 2], 1.0f)));
            if (placed.mirrored())   // a mirror turns the corners round, and with them the side one stands on
                for (size_t t = first; t + 2 < out.size(); t += 3) std::swap(out[t + 1], out[t + 2]);
        }
    }
    return true;
}

}  // namespace

bool collider_triangles(const std::string& path, std::vector<glm::vec3>& out) {
    out.clear();
    if (path.empty()) return false;
    const std::string disk = resolve_asset_path(path);
    std::string ext;
    if (const size_t dot = disk.find_last_of('.'); dot != std::string::npos) ext = disk.substr(dot);
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    std::string why;
    bool read = false;
    if (ext == ".obj") {
        read = from_obj(disk, out, why);
    } else if (ext == ".gltf" || ext == ".glb") {
        read = from_gltf(disk, ext, out, why);
    } else if (schizo::assets::can_import_model(disk)) {
        schizo::assets::ImportedScene model;
        read = schizo::assets::import_model(disk, model, &why);
        for (const auto& m : model.meshes) {
            const auto* v = reinterpret_cast<const schizo::assets::ImportedVertex*>(m.vertices.data());
            for (const uint32_t i : m.indices) out.push_back({v[i].px, v[i].py, v[i].pz});
        }
    } else {
        why = "'" + ext + "' is not a model file a collider can be made from";
    }
    if (read && !out.empty()) return true;
    out.clear();
    if (auto logger = spdlog::get("editor"))
        logger->warn("MeshCollider: '{}' was not read: {}", path, read ? "there are no triangles in it, or it is cut off" : why);
    return false;
}

}  // namespace schizo::editor
