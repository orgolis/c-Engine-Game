#include "skinned_gltf_loader.h"

#include "gltf_material.h"
#include "two_sided.h"
#include "../../include/mesh_tangents.h"
#include "tinygltf.hpp"
#include <stb_image.h>

#include <spdlog/spdlog.h>
#include <glm/gtc/epsilon.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <utility>
#include <cstdint>

namespace gws::renderer::gpu {
namespace {

using schizo::renderer::Skeleton;
using schizo::renderer::AnimationClip;
using schizo::renderer::BoneTransform;
using schizo::renderer::Bone;
using schizo::renderer::UniformTrack;
using schizo::renderer::Keyframe;

// glTF node local transform → BoneTransform (TRS, or decomposed matrix).
BoneTransform node_local(const tinygltf::Node& n) {
    BoneTransform t;
    if (n.matrix.size() == 16) {
        glm::mat4 M = glm::make_mat4(n.matrix.data());
        glm::vec3 s(glm::length(glm::vec3(M[0])),
                    glm::length(glm::vec3(M[1])),
                    glm::length(glm::vec3(M[2])));
        if (glm::determinant(glm::mat3(M)) < 0.0f) s.x = -s.x;   // a mirror
        t.position = glm::vec3(M[3]);
        glm::mat3 R(glm::vec3(M[0]) / (std::abs(s.x) > 1e-6f ? s.x : 1.0f),
                    glm::vec3(M[1]) / (s.y > 1e-6f ? s.y : 1.0f),
                    glm::vec3(M[2]) / (s.z > 1e-6f ? s.z : 1.0f));
        t.rotation = glm::normalize(glm::quat_cast(R));
        t.scale    = s;
    } else {
        t.position = glm::vec3(n.translation[0], n.translation[1], n.translation[2]);
        // glm::quat ctor is (w, x, y, z); glTF stores (x, y, z, w).
        t.rotation = glm::quat(n.rotation[3], n.rotation[0], n.rotation[1], n.rotation[2]);
        t.scale    = glm::vec3(n.scale[0], n.scale[1], n.scale[2]);
    }
    return t;
}

// A glTF animation sampler evaluated exactly at time t, as the spec has it:
// STEP holds a key, LINEAR interpolates (slerp for rotations), CUBICSPLINE is a
// Hermite curve through the keys with their in- and out-tangents (the output
// holds in-tangent, value, out-tangent per key). `comps` 3 (a vector) or 4 (a
// quaternion, x y z w). Returns false when the data does not fit the sampler.
enum class SamplerMode { Linear, Step, Cubic };
bool eval_sampler(const std::vector<float>& in, const std::vector<float>& out, SamplerMode mode, int comps, float t,
                  glm::vec4& result) {
    const size_t n = in.size();
    const size_t stride = mode == SamplerMode::Cubic ? static_cast<size_t>(comps) * 3 : static_cast<size_t>(comps);
    const size_t voff = mode == SamplerMode::Cubic ? static_cast<size_t>(comps) : 0;
    if (n == 0 || out.size() < n * stride) return false;
    auto get = [&](size_t k, size_t off) {
        glm::vec4 v(0.0f, 0.0f, 0.0f, comps == 4 ? 1.0f : 0.0f);
        for (int c = 0; c < comps; ++c) v[c] = out[k * stride + off + static_cast<size_t>(c)];
        return v;
    };
    if (t <= in.front() || n == 1) { result = get(0, voff); return true; }
    if (t >= in.back()) { result = get(n - 1, voff); return true; }
    const size_t i = static_cast<size_t>(std::upper_bound(in.begin(), in.end(), t) - in.begin()) - 1;
    const float dt = in[i + 1] - in[i];
    const float s = dt > 1e-9f ? (t - in[i]) / dt : 0.0f;
    if (mode == SamplerMode::Step) { result = get(i, voff); return true; }
    if (mode == SamplerMode::Linear) {
        const glm::vec4 a = get(i, voff), b = get(i + 1, voff);
        if (comps == 4) {
            const glm::quat q = glm::slerp(glm::quat(a.w, a.x, a.y, a.z), glm::quat(b.w, b.x, b.y, b.z), s);
            result = glm::vec4(q.x, q.y, q.z, q.w);
        } else {
            result = a + (b - a) * s;
        }
        return true;
    }
    const glm::vec4 v0 = get(i, voff), b0 = get(i, voff + static_cast<size_t>(comps)), v1 = get(i + 1, voff), a1 = get(i + 1, 0);
    const float s2 = s * s, s3 = s2 * s;
    result = (2 * s3 - 3 * s2 + 1) * v0 + (s3 - 2 * s2 + s) * dt * b0 + (-2 * s3 + 3 * s2) * v1 + (s3 - s2) * dt * a1;
    return true;
}
SamplerMode sampler_mode(const std::string& interpolation) {
    if (interpolation == "STEP") return SamplerMode::Step;
    if (interpolation == "CUBICSPLINE") return SamplerMode::Cubic;
    return SamplerMode::Linear;
}
// The rate a channel is kept at: its own when its keys are evenly spaced at 60 a
// second or fewer and it is not a spline (then its keys are kept exactly), else 60.
float channel_rate(const std::vector<float>& in, SamplerMode mode) {
    constexpr float kMax = 60.0f;
    if (in.size() < 2 || mode == SamplerMode::Cubic) return kMax;
    const float h = (in.back() - in.front()) / static_cast<float>(in.size() - 1);
    if (h < 1.0f / kMax - 1e-5f || h <= 0.0f) return kMax;
    if (std::abs(in.front() - std::round(in.front() / h) * h) > h * 0.01f) return kMax;   // keys on the rate's grid from 0
    for (size_t k = 1; k < in.size(); ++k)
        if (std::abs((in[k] - in[k - 1]) - h) > h * 0.01f) return kMax;
    return 1.0f / h;
}

// The nodes a model needs as bones, and what the skin of each mesh makes of them.
class Bones {
public:
    Bones(const tinygltf::Model& model, Skeleton& skeleton, std::vector<glm::mat4>& inverse_bind)
        : model_(model), tree_(model.NodeTree()), skeleton_(skeleton), inverse_bind_(inverse_bind),
          bone_of_(model.nodes.size(), -1), needed_(model.nodes.size(), 0), animated_(model.nodes.size(), 0) {
        const auto mark = [](std::vector<char>& list, int node) {
            if (node >= 0 && node < static_cast<int>(list.size())) list[node] = 1;
        };
        for (const auto& skin : model.skins)
            for (const int joint : skin.joints) mark(needed_, joint);
        for (const auto& clip : model.animations)
            for (const auto& ch : clip.channels)
                if (ch.target.path != "weights") mark(animated_, ch.target.node);
        for (size_t n = 0; n < needed_.size(); ++n)
            if (animated_[n] || !glm::all(glm::epsilonEqual(own(n)[0], glm::vec4(1, 0, 0, 0), 1e-6f)) ||
                !glm::all(glm::epsilonEqual(own(n)[1], glm::vec4(0, 1, 0, 0), 1e-6f)) ||
                !glm::all(glm::epsilonEqual(own(n)[2], glm::vec4(0, 0, 1, 0), 1e-6f)) ||
                !glm::all(glm::epsilonEqual(own(n)[3], glm::vec4(0, 0, 0, 1), 1e-6f)))
                needed_[n] = 1;
    }

    const tinygltf::Model::Tree& tree() const { return tree_; }
    /// The bone a node is, -1 when it is none.
    int of(int node) const { return node >= 0 && node < static_cast<int>(bone_of_.size()) ? bone_of_[node] : -1; }

    /// The node as a bone, after everything above it that moves it.
    int add(int node) {
        std::vector<int> chain;
        for (int n = node; n >= 0 && bone_of_[n] < 0; n = tree_.parent[n])
            if (n == node || needed_[n]) chain.push_back(n);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            int above = tree_.parent[*it];
            while (above >= 0 && bone_of_[above] < 0) above = tree_.parent[above];
            bone_of_[*it] = new_bone(name(*it), above >= 0 ? name(above) : "", node_local(model_.nodes[*it]));
        }
        return bone_of_[node];
    }

    /// The bones of a skin, in the order its meshes name them. Two skins on one skeleton may
    /// have taken their measure from different poses: the second then gets bones of its own,
    /// that go wherever the first one's go.
    std::vector<int> of_skin(const tinygltf::Skin& skin) {
        const std::vector<float> file = model_.Floats(skin.inverseBindMatrices, 16);
        std::vector<int> bones;
        for (size_t p = 0; p < skin.joints.size(); ++p) {
            const int joint = skin.joints[p];
            if (joint < 0 || joint >= static_cast<int>(bone_of_.size())) { bones.push_back(0); continue; }
            const glm::mat4 bind = p * 16 + 16 <= file.size() ? glm::make_mat4(&file[p * 16]) : glm::mat4(1.0f);
            int bone = add(joint);
            if (bound_[bone] && !same(inverse_bind_[bone], bind)) {
                int twin = -1;
                for (const auto& [of, other] : twins_)
                    if (of == bone && same(inverse_bind_[other], bind)) twin = other;
                if (twin < 0) {
                    twin = new_bone(name(joint) + "~" + std::to_string(twins_.size() + 1), name(joint), BoneTransform{});
                    twins_.emplace_back(bone, twin);
                }
                bone = twin;
            }
            inverse_bind_[bone] = bind;
            bound_[bone] = 1;
            bones.push_back(bone);
        }
        return bones;
    }

    /// The skin's first joint with no other joint above it: what carries the body.
    int root_of(const tinygltf::Skin& skin) const {
        const std::set<int> joints(skin.joints.begin(), skin.joints.end());
        for (const int joint : skin.joints) {
            if (of(joint) < 0) continue;
            int above = tree_.parent[joint];
            while (above >= 0 && !joints.count(above)) above = tree_.parent[above];
            if (above < 0) return of(joint);
        }
        return 0;
    }

    /// The bone a mesh without a skin goes with, and how its points lie among the bound ones.
    int carrying(int node, glm::mat4& to_bound) {
        int on = node, top = node;
        while (on >= 0 && bone_of_[on] < 0 && !animated_[on]) { top = on; on = tree_.parent[on]; }
        if (on < 0) on = top;   // on no bone: it stands still, and is one of its own
        glm::mat4 below(1.0f);
        for (int n = node; n != on; n = tree_.parent[n]) below = own(n) * below;
        const int bone = add(on);
        if (!bound_[bone]) {   // bound where it rests; one that rests scaled to nothing (a flash), as if it stood at the origin
            if (has_inverse(place(on))) inverse_bind_[bone] = glm::inverse(place(on));
            bound_[bone] = 1;
        }
        to_bound = has_inverse(inverse_bind_[bone]) ? glm::inverse(inverse_bind_[bone]) * below : below;
        return bone;
    }

private:
    glm::mat4 own(size_t node) const { return glm::make_mat4(tinygltf::Model::OwnPlace(model_.nodes[node]).data()); }
    glm::mat4 place(int node) const { return glm::make_mat4(tree_.place[node].data()); }
    std::string name(int node) const {
        const std::string& base = model_.nodes[node].name;
        return (base.empty() ? std::string("joint") : base) + "__" + std::to_string(node);
    }
    int new_bone(const std::string& called, const std::string& above, const BoneTransform& at) {
        const int bone = skeleton_.AddBone(called, above, at);
        inverse_bind_.emplace_back(1.0f);
        bound_.push_back(0);
        return bone;
    }
    static bool has_inverse(const glm::mat4& m) {
        const float sizes = glm::length(m[0]) * glm::length(m[1]) * glm::length(m[2]);
        return sizes > 0.0f && std::abs(glm::determinant(glm::mat3(m))) > 1e-6f * sizes;
    }
    static bool same(const glm::mat4& a, const glm::mat4& b) {
        float most = 1.0f, apart = 0.0f;
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r) {
                most  = std::max(most, std::abs(a[c][r]));
                apart = std::max(apart, std::abs(a[c][r] - b[c][r]));
            }
        return apart <= 1e-5f * most;
    }

    const tinygltf::Model&           model_;
    const tinygltf::Model::Tree      tree_;
    Skeleton&                        skeleton_;
    std::vector<glm::mat4>&          inverse_bind_;   // for each bone
    std::vector<char>                bound_;          // ... whether it has one yet
    std::vector<int>                 bone_of_;        // for each node, -1: none
    std::vector<char>                needed_;         // a joint, or it moves what is below it
    std::vector<char>                animated_;
    std::vector<std::pair<int, int>> twins_;          // a bone, and one more in its place
};

// A picture of the file: inside it, or beside it. Empty when it cannot be read.
LoadedImage read_image(const tinygltf::Model& model, const tinygltf::Image& img, const std::string& folder) {
    std::vector<uint8_t> beside;
    const uint8_t* from = nullptr;
    size_t size = 0;
    if (img.bufferView >= 0 && img.bufferView < static_cast<int>(model.bufferViews.size())) {
        const auto& view = model.bufferViews[img.bufferView];
        if (view.buffer < 0 || view.buffer >= static_cast<int>(model.buffers.size()) || view.byteOffset < 0 || view.byteLength < 0) return {};
        const auto& data = model.buffers[view.buffer].data;
        if (static_cast<size_t>(view.byteOffset) + view.byteLength > data.size()) return {};
        from = data.data() + view.byteOffset;
        size = static_cast<size_t>(view.byteLength);
    } else if (!img.uri.empty()) {
        std::ifstream file(tinygltf::detail::utf8_path(folder + img.uri), std::ios::binary);
        beside.assign(std::istreambuf_iterator<char>(file), {});
        from = beside.data();
        size = beside.size();
    }
    LoadedImage out;
    int w = 0, h = 0, comp = 0;
    stbi_uc* px = size > 0 ? stbi_load_from_memory(from, static_cast<int>(size), &w, &h, &comp, STBI_rgb_alpha) : nullptr;
    if (!px) {
        spdlog::warn("[skinned-gltf] the picture '{}' was not read", img.uri.empty() ? img.name : img.uri);
        return out;
    }
    out.rgba.assign(px, px + static_cast<size_t>(w) * h * 4);
    out.width  = static_cast<uint32_t>(w);
    out.height = static_cast<uint32_t>(h);
    stbi_image_free(px);
    return out;
}

} // namespace

LoadedSkinnedModel load_skinned_gltf(const std::string& path) {
    LoadedSkinnedModel R;

    tinygltf::Model model;
    tinygltf::TinyGLTF loader;
    std::string err, warn;

    std::string ext;
    if (auto dot = path.find_last_of('.'); dot != std::string::npos) ext = path.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c){ return (char)std::tolower(c); });

    bool ok = (ext == ".glb")
        ? loader.LoadBinaryFromFile(&model, &err, &warn, path)
        : loader.LoadASCIIFromFile(&model, &err, &warn, path);
    if (!ok) { R.error = err.empty() ? ("cannot load " + path) : err; return R; }

    if (model.skins.empty())        { R.error = "no skin in glTF (not a rigged asset)"; return R; }
    if (model.skins[0].joints.empty()) { R.error = "skin has no joints"; return R; }

    // What the file shows: its meshes with bones, the first skin's first (they decide the
    // order of the bones), then the ones that hang on a bone.
    struct Shown { int node, mesh, skin; };
    std::vector<Shown> shown;
    {
        std::vector<Shown> others, plain;
        std::set<std::pair<int, int>> had;
        for (const auto& p : model.PlacedMeshes()) {
            const int skin = p.node < 0 ? 0 : model.nodes[p.node].skin;   // no nodes: the skin is the mesh's
            if (skin < 0 || skin >= static_cast<int>(model.skins.size())) plain.push_back({p.node, p.mesh, -1});
            else if (had.emplace(p.mesh, skin).second) (skin == 0 ? shown : others).push_back({p.node, p.mesh, skin});
        }
        // A skin that no node uses still has the file's first mesh.
        if (shown.empty() && others.empty() && !plain.empty()) { plain[0].skin = 0; shown.push_back(plain[0]); plain.erase(plain.begin()); }
        shown.insert(shown.end(), others.begin(), others.end());
        shown.insert(shown.end(), plain.begin(), plain.end());
    }
    if (shown.empty()) { R.error = "no mesh for skin"; return R; }

    R.skeleton = std::make_shared<Skeleton>();
    Bones bones(model, *R.skeleton, R.inverse_bind);
    bones.of_skin(model.skins[shown[0].skin]);
    R.root_bone = bones.root_of(model.skins[shown[0].skin]);

    // ---- the points, and the triangles of each material (-1: none is named) ----
    std::map<int, std::vector<uint32_t>> corners_of;
    std::vector<int> materials;   // in the order they turn up
    std::map<int, std::vector<int>> skins;
    for (const Shown& s : shown) {
        glm::mat4 place(1.0f);
        std::vector<int> of_joint;   // a mesh names bones by their place in its skin
        if (s.skin >= 0) {
            auto [it, fresh] = skins.try_emplace(s.skin);
            if (fresh) it->second = bones.of_skin(model.skins[s.skin]);
            of_joint = it->second;
        } else {
            of_joint = {bones.carrying(s.node, place)};
        }
        const glm::mat3 turn(place);
        const bool mirrored = glm::determinant(turn) < 0.0f;
        // For normals: the inverse transpose, but for its size. This way it is there for a flat part too.
        const glm::mat3 normals = glm::mat3(glm::cross(turn[1], turn[2]), glm::cross(turn[2], turn[0]), glm::cross(turn[0], turn[1])) * (mirrored ? -1.0f : 1.0f);
        const auto one_long = [](const glm::vec3& v, const glm::vec3& otherwise) {
            const float size = glm::length(v);
            return size > 0.0f ? v / size : otherwise;
        };
        for (const auto& prim : model.meshes[s.mesh].primitives) {
            const tinygltf::Model::Shape shape = model.ShapeOf(prim);
            if (shape.corners.empty()) continue;
            std::vector<float> joints, weights;
            if (s.skin >= 0) {
                joints  = model.Floats(prim, "JOINTS_0", 4);
                weights = model.Floats(prim, "WEIGHTS_0", 4);
            }
            std::vector<SkinnedVertex> points(shape.points());
            for (size_t i = 0; i < points.size(); ++i) {
                SkinnedVertex& v = points[i];
                v.position = glm::make_vec3(&shape.position[i * 3]);
                v.normal   = glm::make_vec3(&shape.normal[i * 3]);
                if (!shape.uv.empty()) v.uv = glm::make_vec2(&shape.uv[i * 2]);
                if (!shape.tangent.empty()) v.tangent = glm::make_vec4(&shape.tangent[i * 4]);
                const size_t in_file = static_cast<size_t>(shape.from[i]) * 4;
                for (int k = 0; k < 4; ++k) {
                    const float joint = in_file + 4 <= joints.size() ? joints[in_file + k] : 0.0f;
                    v.joints[k] = joint >= 0.0f && joint < static_cast<float>(of_joint.size())
                                  ? static_cast<uint32_t>(of_joint[static_cast<size_t>(joint)]) : 0u;
                }
                const glm::vec4 w = in_file + 4 <= weights.size() ? glm::make_vec4(&weights[in_file]) : glm::vec4(1, 0, 0, 0);
                const float sum = w.x + w.y + w.z + w.w;
                v.weights = sum > 1e-6f ? w / sum : glm::vec4(1, 0, 0, 0);
            }
            std::vector<uint32_t> corners = shape.corners;
            std::vector<uint32_t> copies;
            if (shape.tangent.empty()) gws::renderer::generate_tangents(points, corners, &copies);
            schizo::assets::add_vertex_colors(R.colors, R.vertices.size(), shape.points(), shape.color, copies);
            if (s.skin < 0) {
                for (SkinnedVertex& v : points) {
                    v.position = glm::vec3(place * glm::vec4(v.position, 1.0f));
                    v.normal   = one_long(normals * v.normal, {0, 1, 0});
                    v.tangent  = glm::vec4(one_long(turn * glm::vec3(v.tangent), {1, 0, 0}), mirrored ? -v.tangent.w : v.tangent.w);
                }
                if (mirrored)
                    for (size_t t = 0; t + 2 < corners.size(); t += 3) std::swap(corners[t + 1], corners[t + 2]);
            }
            const int material = prim.material < static_cast<int>(model.materials.size()) ? std::max(prim.material, -1) : -1;
            auto [it, fresh] = corners_of.try_emplace(material);
            if (fresh) materials.push_back(material);
            const uint32_t base = static_cast<uint32_t>(R.vertices.size());
            for (const uint32_t corner : corners) it->second.push_back(base + corner);
            R.vertices.insert(R.vertices.end(), points.begin(), points.end());
        }
    }
    if (!R.colors.empty()) R.colors.resize(R.vertices.size(), schizo::assets::kWhiteCorner);   // parts after it without any
    if (R.vertices.empty()) { R.error = "there are no triangles in it, or it is cut off"; return R; }
    R.skeleton->UpdateWorldTransforms();

    // ---- one part for each material ----
    const std::string folder = path.substr(0, path.find_last_of("/\\") + 1);
    std::map<int, int> image_of;   // the file's image -> ours
    auto image = [&](const tinygltf::TextureInfo& t) {
        if (t.index < 0 || t.index >= static_cast<int>(model.textures.size())) return -1;
        const int source = model.textures[t.index].source;
        if (source < 0 || source >= static_cast<int>(model.images.size())) return -1;
        auto [it, fresh] = image_of.try_emplace(source, -1);
        if (fresh) {
            LoadedImage read = read_image(model, model.images[source], folder);
            if (!read.empty()) { it->second = static_cast<int>(R.images.size()); R.images.push_back(std::move(read)); }
        }
        return it->second;
    };
    for (const int m : materials) {
        const std::vector<uint32_t>& corners = corners_of[m];
        Submesh part;
        part.material_index = static_cast<uint32_t>(R.materials.size());
        part.lods.push_back({static_cast<uint32_t>(R.indices.size()), static_cast<uint32_t>(corners.size()), 0.0f});
        R.submeshes.push_back(std::move(part));
        R.indices.insert(R.indices.end(), corners.begin(), corners.end());

        LoadedSkinnedMaterial made;
        if (m >= 0) {
            const tinygltf::Material& gm = model.materials[m];
            made.base_color         = image(gm.pbrMetallicRoughness.baseColorTexture);
            made.metallic_roughness = image(gm.pbrMetallicRoughness.metallicRoughnessTexture);
            made.normal             = image(gm.normalTexture);
            made.occlusion          = image(gm.occlusionTexture);
            made.emissive           = image(gm.emissiveTexture);
            made.look               = gltf_material(gm, made.emissive >= 0);
            made.see_through        = gltf_see_through(gm, made.look);
        } else {   // none is named: a neutral grey
            made.look.base_color_factor = glm::vec4(0.80f, 0.80f, 0.82f, 1.0f);
            made.look.roughness_factor  = 0.7f;
        }
        R.materials.push_back(made);
    }
    // Which parts are closed bodies: their backs are not drawn, two sides or not (two_sided.h).
    if (std::any_of(R.materials.begin(), R.materials.end(), [](const LoadedSkinnedMaterial& m) { return m.look.two_sided(); })) {
        std::vector<bool> open;
        for (const LoadedSkinnedMaterial& m : R.materials) open.push_back(see_through(m.look));   // a part has the material of its number
        mark_closed_parts(R.vertices, R.indices, R.submeshes, open);
    }

    // ---- animations (glTF samplers/channels → AnimationClip per animation) ----
    // An accessor is shared across many keyframes and often across channels.
    // Decode each one once for this import instead of copying it at every sample.
    std::map<int,std::vector<float>> samples;
    auto values = [&](int accessor) -> const std::vector<float>& {
        auto [it, inserted] = samples.try_emplace(accessor);
        if (inserted && accessor >= 0 && accessor < static_cast<int>(model.accessors.size()))
            it->second = model.Floats(accessor, static_cast<size_t>(tinygltf::Model::GetAccessorComponentCount(model.accessors[accessor])));
        return it->second;
    };
    size_t clip_bytes_new = 0, clip_bytes_old = 0;
    for (const auto& ga : model.animations) {
        auto clip = std::make_shared<AnimationClip>(ga.name.empty() ? "clip" : ga.name, 30.0f);
        struct Chans { int t = -1, r = -1, s = -1; };
        std::map<int, Chans> per_bone;  // bone id -> its T/R/S samplers
        for (const auto& ch : ga.channels) {
            const int bone = bones.of(ch.target.node);
            if (bone < 0) continue;                                 // nothing hangs on it
            if (ch.sampler < 0 || ch.sampler >= (int)ga.samplers.size()) continue;
            Chans& c = per_bone[bone];
            if      (ch.target.path == "translation") c.t = ch.sampler;
            else if (ch.target.path == "rotation")    c.r = ch.sampler;
            else if (ch.target.path == "scale")       c.s = ch.sampler;
        }
        for (auto& [bone, c] : per_bone) {
            const Bone* bb = R.skeleton->GetBone((uint16_t)bone);
            const BoneTransform bind = bb ? bb->local_transform : BoneTransform{};
            // Each channel on its own: resampled exactly onto a uniform rate (its
            // own when its keys already are), a channel that never moves kept as
            // one value, a missing one as the bind pose.
            auto vec_channel = [&](int samp, const glm::vec3& rest) {
                UniformTrack<glm::vec3> tr;
                tr.values.push_back(rest);
                if (samp < 0) return tr;
                const auto& sp = ga.samplers[samp];
                const auto& in = values(sp.input);
                const auto& out = values(sp.output);
                const SamplerMode mode = sampler_mode(sp.interpolation);
                if (in.empty()) return tr;
                tr.rate = channel_rate(in, mode);
                tr.step = mode == SamplerMode::Step;
                const size_t n = static_cast<size_t>(std::lround(in.back() * tr.rate)) + 1;
                std::vector<glm::vec3> v;
                v.reserve(n);
                glm::vec4 r;
                for (size_t k = 0; k < n; ++k)
                    v.push_back(eval_sampler(in, out, mode, 3, static_cast<float>(k) / tr.rate, r) ? glm::vec3(r) : rest);
                bool constant = true;
                for (const auto& x : v) constant = constant && glm::length(x - v[0]) <= 1e-6f * (1.0f + glm::length(v[0]));
                tr.values = constant ? std::vector<glm::vec3>{v[0]} : std::move(v);
                return tr;
            };
            UniformTrack<glm::quat> rot;
            rot.values.push_back(bind.rotation);
            if (c.r >= 0) {
                const auto& sp = ga.samplers[c.r];
                const auto& in = values(sp.input);
                const auto& out = values(sp.output);
                const SamplerMode mode = sampler_mode(sp.interpolation);
                if (!in.empty()) {
                    rot.rate = channel_rate(in, mode);
                    rot.step = mode == SamplerMode::Step;
                    const size_t n = static_cast<size_t>(std::lround(in.back() * rot.rate)) + 1;
                    std::vector<glm::quat> v;
                    v.reserve(n);
                    glm::vec4 r;
                    for (size_t k = 0; k < n; ++k) {
                        glm::quat q = eval_sampler(in, out, mode, 4, static_cast<float>(k) / rot.rate, r)
                                          ? glm::normalize(glm::quat(r.w, r.x, r.y, r.z)) : bind.rotation;
                        if (!v.empty() && glm::dot(q, v.back()) < 0.0f) q = -q;   // one hemisphere: no flips between samples
                        v.push_back(q);
                    }
                    bool constant = true;
                    for (const auto& q : v) constant = constant && std::abs(glm::dot(q, v[0])) >= 1.0f - 1e-7f;
                    rot.values = constant ? std::vector<glm::quat>{v[0]} : std::move(v);
                }
            }
            auto* track = clip->AddBoneAnimation((uint16_t)bone);
            track->SetChannels(vec_channel(c.t, bind.position), std::move(rot), vec_channel(c.s, bind.scale));
            clip_bytes_new += track->DataBytes();
            // (what the keys merged over every channel took, for the report)
            std::set<float> times;
            for (int samp : {c.t, c.r, c.s}) if (samp >= 0) for (float t : values(ga.samplers[samp].input)) times.insert(t);
            clip_bytes_old += times.size() * sizeof(Keyframe);
        }
        clip->UpdateDuration();
        // The clip lasts as long as its longest channel's keys (a channel that ends
        // early holds its last value).
        {
            float longest = clip->GetDuration();
            for (const auto& ch : ga.channels)
                if (ch.sampler >= 0 && ch.sampler < (int)ga.samplers.size()) {
                    const auto& in = values(ga.samplers[ch.sampler].input);
                    if (!in.empty()) longest = std::max(longest, in.back());
                }
            clip->SetDuration(longest);
        }
        clip->SetLooping(true);
        R.animations.push_back(clip);
    }

    R.valid = true;
    spdlog::info("[skinned-gltf] '{}' loaded: {} verts, {} bones, {} anim(s) ({} KB of motion; {} KB as merged keys), {} material(s), {} picture(s)",
                 path, R.vertices.size(), R.skeleton->GetBoneCount(), R.animations.size(), (clip_bytes_new + 1023) / 1024,
                 (clip_bytes_old + 1023) / 1024, R.materials.size(), R.images.size());
    return R;
}

} // namespace gws::renderer::gpu
