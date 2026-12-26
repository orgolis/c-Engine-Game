#ifndef TINYGLTF_HEADER_ONLY_DEFINITION
#define TINYGLTF_HEADER_ONLY_DEFINITION

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <map>
#include <cstring>
#include <exception>
#include <fstream>
#include <filesystem>
#include <utility>

// Open a file whose name is UTF-8 (the project's convention). A narrow
// std::ifstream goes through the ANSI codepage on Windows and fails for
// non-ASCII filenames (e.g. Cyrillic); constructing the path from UTF-8 uses
// the wide Win32 API. Shared by the ASCII + binary loaders below. A name that is
// not UTF-8 (an old exporter's) is the name of no file.
namespace tinygltf { namespace detail {
inline std::filesystem::path utf8_path(const std::string& s) {
    try {
#if defined(__cpp_char8_t)
        return std::filesystem::path(
            std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
#else
        return std::filesystem::u8path(s);
#endif
    } catch (const std::exception&) { return {}; }
}

// The name of a file in a glTF is a URI: "My%20model.bin" is "My model.bin".
inline std::string file_of_uri(const std::string& uri) {
    auto hex = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    std::string s;
    for (size_t i = 0; i < uri.size(); ++i) {
        const int hi = uri[i] == '%' && i + 2 < uri.size() ? hex(uri[i + 1]) : -1;
        const int lo = hi >= 0 ? hex(uri[i + 2]) : -1;
        if (lo < 0) { s += uri[i]; continue; }
        s += static_cast<char>(hi * 16 + lo);
        i += 2;
    }
    return s;
}

// "data:image/png;base64,iVBO...": the file itself, written into the glTF as text.
// False when `uri` is the name of a file.
inline bool bytes_of_uri(const std::string& uri, std::vector<uint8_t>& out, std::string* mime = nullptr) {
    if (uri.rfind("data:", 0) != 0) return false;
    const size_t comma = uri.find(',');
    if (mime) *mime = uri.substr(5, std::min(uri.find(';'), comma) - 5);
    out.clear();
    if (comma == std::string::npos) return true;
    out.reserve((uri.size() - comma) / 4 * 3);
    uint32_t bits = 0;
    int have = 0;
    for (size_t i = comma + 1; i < uri.size(); ++i) {
        const char c = uri[i];
        const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (v < 0) continue;   // '=' at the end
        bits = bits << 6 | static_cast<uint32_t>(v);
        have += 6;
        if (have >= 8) { have -= 8; out.push_back(static_cast<uint8_t>(bits >> have)); }
    }
    return true;
}
}}  // namespace tinygltf::detail
#include <sstream>
#include <cmath>
#include <algorithm>
#include <memory>

#ifndef TINYGLTF_NOEXCEPTION
#define TINYGLTF_NOEXCEPTION 0
#endif

// ============================================================================
// tinygltf - Tiny glTF 2.0 Loader
// ============================================================================
// Simplified glTF 2.0 loader for loading models exported from Blender
// Supports both .gltf (JSON with separate bin) and .glb (binary container)
// ============================================================================

namespace tinygltf {

// Forward declarations
class Model;
class Node;
class Mesh;
class Primitive;
class Accessor;
class BufferView;
class Buffer;
class Asset;

// JSON parsing utility
class json {
public:
    enum Type {
        NULL_TYPE,
        OBJECT_TYPE,
        ARRAY_TYPE,
        STRING_TYPE,
        NUMBER_TYPE,
        BOOLEAN_TYPE
    };

    Type type;
    std::string string_value;
    double number_value = 0.0;
    bool bool_value = false;
    std::map<std::string, json> object_value;
    std::vector<json> array_value;

    json() : type(NULL_TYPE) {}
    explicit json(Type t) : type(t) {}

    bool Has(const std::string& key) const {
        return object_value.find(key) != object_value.end();
    }

    const json& Get(const std::string& key) const {
        static json null_json;
        auto it = object_value.find(key);
        return it != object_value.end() ? it->second : null_json;
    }

    double GetNumberAsDouble(const std::string& key, double default_value = 0.0) const {
        if (Has(key)) {
            const auto& v = Get(key);
            if (v.type == NUMBER_TYPE) return v.number_value;
        }
        return default_value;
    }

    int GetNumberAsInt(const std::string& key, int default_value = 0) const {
        return static_cast<int>(GetNumberAsDouble(key, default_value));
    }

    std::string GetStringAsString(const std::string& key, const std::string& default_value = "") const {
        if (Has(key)) {
            const auto& v = Get(key);
            if (v.type == STRING_TYPE) return v.string_value;
        }
        return default_value;
    }

    const std::vector<json>& GetArrayAsArray(const std::string& key) const {
        static std::vector<json> empty;
        if (Has(key)) {
            const auto& v = Get(key);
            if (v.type == ARRAY_TYPE) return v.array_value;
        }
        return empty;
    }
};

// Basic value structures
struct Value {
    json json_value;
    std::string string_value;
    int int_value = 0;
    double number_value = 0.0;

    bool Has(const std::string& key) const { return json_value.Has(key); }
    const Value& Get(const std::string& key) const {
        static Value null_val;
        return null_val;
    }
};

// Model component structures
struct Accessor {
    int bufferView = -1;
    int byteOffset = 0;
    int componentType = 0; // 5120-BYTE, 5121-UNSIGNED_BYTE, etc
    int count = 0;
    bool normalized = false; // whole numbers that stand for 0 .. 1 (or -1 .. 1)
    std::string type; // "SCALAR", "VEC2", "VEC3", "VEC4", "MAT2", "MAT3", "MAT4"
    std::vector<double> maxValues;
    std::vector<double> minValues;
    std::vector<uint8_t> sparse; // For sparse accessors
};

struct BufferView {
    int buffer = 0;
    int byteOffset = 0;
    int byteLength = 0;
    int byteStride = 0;
    int target = 0; // 34962=ARRAY_BUFFER, 34963=ELEMENT_ARRAY_BUFFER
};

struct Buffer {
    std::vector<uint8_t> data;
    int byteLength = 0;
    std::string name;
    std::string uri;
};

struct Primitive {
    std::map<std::string, int> attributes; // "POSITION", "NORMAL", etc -> accessor index
    int indices = -1;
    int material = -1;
    int mode = 4; // 4=TRIANGLES (default)
};

struct Mesh {
    std::string name;
    std::vector<Primitive> primitives;
};

struct Node {
    std::string name;
    int mesh = -1;
    int parent = -1;
    int skin = -1;   // index into Model::skins (-1 = not a skinned-mesh node)
    std::vector<int> children;
    std::vector<float> translation = {0, 0, 0};
    std::vector<float> rotation = {0, 0, 0, 1};
    std::vector<float> scale = {1, 1, 1};
    std::vector<float> matrix;
};

// Skinning: a Skin binds a mesh to a joint (bone) hierarchy.
struct Skin {
    std::string name;
    int inverseBindMatrices = -1;  // accessor of MAT4[jointCount] (mesh->bone space)
    int skeleton = -1;             // common root node (optional)
    std::vector<int> joints;       // node indices, one per joint
};

// Keyframe animation (samplers + channels targeting node TRS).
struct AnimationSampler {
    int input  = -1;                     // accessor of keyframe times (SCALAR float)
    int output = -1;                     // accessor of values (VEC3 / VEC4)
    std::string interpolation = "LINEAR";
};
struct AnimationChannelTarget {
    int node = -1;
    std::string path;                    // "translation" | "rotation" | "scale" | "weights"
};
struct AnimationChannel {
    int sampler = -1;
    AnimationChannelTarget target;
};
struct Animation {
    std::string name;
    std::vector<AnimationSampler> samplers;
    std::vector<AnimationChannel> channels;
};

struct Scene {
    std::vector<int> nodes;
};

struct Asset {
    std::string version = "2.0";
    std::string generator;
};

// Image source. Either inline (bufferView+mimeType, .glb-embedded) or external (uri).
struct Image {
    std::string name;
    std::string uri;       // Empty if inline-embedded
    std::string mimeType;  // "image/png", "image/jpeg" — when bufferView is set
    int bufferView = -1;
    int width  = 0;        // Filled by stb_image after decode (caller-side)
    int height = 0;
};

// Sampler — glTF only carries filter/wrap modes, no image binding here.
struct Sampler {
    int magFilter = 9729;  // LINEAR
    int minFilter = 9729;  // LINEAR
    int wrapS     = 10497; // REPEAT
    int wrapT     = 10497; // REPEAT
};

// Texture = (image, sampler) pair.
struct Texture {
    int source  = -1; // index into Model::images
    int sampler = -1; // index into Model::samplers (-1 = default)
    std::string name;
};

struct TextureInfo {
    int index   = -1; // index into Model::textures
    int texCoord = 0; // TEXCOORD_<n> attribute selector
    // KHR_texture_transform: where the picture lies. Files with small numbers for
    // the points (KHR_mesh_quantization) stretch the picture back with it.
    float offset[2] = {0.0f, 0.0f};
    float stretch[2] = {1.0f, 1.0f};
    float turn = 0.0f;
};

struct NormalTextureInfo : TextureInfo {
    float scale = 1.0f;
};

struct OcclusionTextureInfo : TextureInfo {
    float strength = 1.0f;
};

struct PbrMetallicRoughness {
    std::vector<float> baseColorFactor = {1.0f, 1.0f, 1.0f, 1.0f}; // RGBA
    TextureInfo baseColorTexture;
    float metallicFactor  = 1.0f;
    float roughnessFactor = 1.0f;
    TextureInfo metallicRoughnessTexture;
};

struct Material {
    std::string name;
    PbrMetallicRoughness pbrMetallicRoughness;
    NormalTextureInfo normalTexture;
    OcclusionTextureInfo occlusionTexture;
    TextureInfo emissiveTexture;
    std::vector<float> emissiveFactor = {0.0f, 0.0f, 0.0f};
    std::string alphaMode = "OPAQUE";
    float alphaCutoff = 0.5f;
    bool doubleSided = false;
    // The material's "extensions" object as parsed (KHR_materials_* ...), by name:
    // gltf_pbr_extensions.h reads the ones the surface model has (0.9.2).
    std::map<std::string, json> extensions;
};

struct Model {
    Asset asset;
    std::vector<Accessor> accessors;
    std::vector<BufferView> bufferViews;
    std::vector<Buffer> buffers;
    std::vector<Mesh> meshes;
    std::vector<Node> nodes;
    std::vector<Scene> scenes;
    std::vector<Image> images;
    std::vector<Sampler> samplers;
    std::vector<Texture> textures;
    std::vector<Material> materials;
    std::vector<Skin> skins;
    std::vector<Animation> animations;
    int scene = 0;
    std::string path;

    /// The first element of an accessor and the way to the next one. Null when there is
    /// none, or less than it says: the file is cut off.
    const uint8_t* Elements(int accessor, size_t& stride) const {
        if (accessor < 0 || accessor >= static_cast<int>(accessors.size())) return nullptr;
        const Accessor& a = accessors[accessor];
        if (a.count <= 0 || a.byteOffset < 0 || a.bufferView < 0 || a.bufferView >= static_cast<int>(bufferViews.size())) return nullptr;
        const BufferView& view = bufferViews[a.bufferView];
        if (view.byteOffset < 0 || view.buffer < 0 || view.buffer >= static_cast<int>(buffers.size())) return nullptr;
        const std::vector<uint8_t>& data = buffers[view.buffer].data;
        const size_t element = static_cast<size_t>(GetAccessorComponentCount(a)) * GetAccessorComponentSize(a);
        stride = view.byteStride > 0 ? static_cast<size_t>(view.byteStride) : element;
        const size_t first = static_cast<size_t>(view.byteOffset) + a.byteOffset;
        return first + (static_cast<size_t>(a.count) - 1) * stride + element <= data.size() ? data.data() + first : nullptr;
    }

    /// The numbers of an accessor, `components` floats for each element, whatever the file
    /// keeps them in. Empty when it has another number of components.
    std::vector<float> Floats(int accessor, size_t components) const {
        size_t stride = 0;
        const uint8_t* from = Elements(accessor, stride);
        if (!from) return {};
        const Accessor& a = accessors[accessor];
        if (GetAccessorComponentCount(a) != static_cast<int>(components)) return {};
        std::vector<float> out(static_cast<size_t>(a.count) * components);
        for (size_t i = 0; i < static_cast<size_t>(a.count); ++i) {
            const uint8_t* p = from + i * stride;
            float* to = &out[i * components];
            switch (a.componentType) {
                case 5126: std::memcpy(to, p, components * sizeof(float)); break;
                case 5120: Widen<int8_t>(p, components, a.normalized ? 127.0f : 0.0f, to); break;
                case 5121: Widen<uint8_t>(p, components, a.normalized ? 255.0f : 0.0f, to); break;
                case 5122: Widen<int16_t>(p, components, a.normalized ? 32767.0f : 0.0f, to); break;
                case 5123: Widen<uint16_t>(p, components, a.normalized ? 65535.0f : 0.0f, to); break;
                case 5125: Widen<uint32_t>(p, components, 0.0f, to); break;
                default: return {};
            }
        }
        return out;
    }
    /// The same for a primitive's attribute. Empty when it has none of that name.
    std::vector<float> Floats(const Primitive& p, const std::string& attribute, size_t components) const {
        const auto it = p.attributes.find(attribute);
        return it != p.attributes.end() ? Floats(it->second, components) : std::vector<float>{};
    }

    /// Where a primitive's points lie in its material's picture, two numbers for each: the
    /// set the picture is laid out on, moved, turned and stretched as the material says. The
    /// colour's picture decides for all of the material's, or the first there is. Empty
    /// without any.
    std::vector<float> PicturePlaces(const Primitive& p) const {
        TextureInfo info;
        if (p.material >= 0 && p.material < static_cast<int>(materials.size())) {
            const Material& m = materials[p.material];
            for (const TextureInfo* t : {&m.pbrMetallicRoughness.baseColorTexture, static_cast<const TextureInfo*>(&m.normalTexture),
                                         &m.pbrMetallicRoughness.metallicRoughnessTexture, &m.emissiveTexture,
                                         static_cast<const TextureInfo*>(&m.occlusionTexture)})
                if (t->index >= 0) { info = *t; break; }
        }
        std::vector<float> uv = Floats(p, "TEXCOORD_" + std::to_string(info.texCoord), 2);
        if (uv.empty() && info.texCoord != 0) uv = Floats(p, "TEXCOORD_0", 2);
        if (info.offset[0] != 0.0f || info.offset[1] != 0.0f || info.stretch[0] != 1.0f || info.stretch[1] != 1.0f || info.turn != 0.0f) {
            const float c = std::cos(info.turn), s = std::sin(info.turn);
            for (size_t i = 0; i + 1 < uv.size(); i += 2) {
                const float u = uv[i] * info.stretch[0], v = uv[i + 1] * info.stretch[1];
                uv[i]     = c * u + s * v + info.offset[0];
                uv[i + 1] = c * v - s * u + info.offset[1];
            }
        }
        return uv;
    }

    /// The colours of a primitive's points: red, green, blue and how solid, linear, 0..1. The
    /// format allows whole numbers only as parts of 1, so those of a file that forgot to say
    /// so are read as such too. Empty without any, and when every one of them is white.
    std::vector<float> CornerColors(const Primitive& p, size_t points) const {
        const auto it = p.attributes.find("COLOR_0");
        if (it == p.attributes.end() || it->second < 0 || it->second >= static_cast<int>(accessors.size())) return {};
        const Accessor& a = accessors[it->second];
        const size_t parts = static_cast<size_t>(GetAccessorComponentCount(a));
        if ((parts != 3 && parts != 4) || static_cast<size_t>(a.count) != points) return {};
        const std::vector<float> in = Floats(it->second, parts);
        if (in.size() != points * parts) return {};
        const float whole = a.normalized ? 1.0f : a.componentType == 5121 ? 255.0f : a.componentType == 5123 ? 65535.0f : 1.0f;
        std::vector<float> out(points * 4, 1.0f);
        bool white = true;
        for (size_t i = 0; i < points; ++i)
            for (size_t k = 0; k < parts; ++k) {
                const float v = in[i * parts + k] / whole;
                out[i * 4 + k] = v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f;   // (0 for what is not a number too)
                white = white && out[i * 4 + k] == 1.0f;
            }
        return white ? std::vector<float>{} : out;
    }

    /// A primitive as it is drawn. Without triangles everything in it is empty.
    struct Shape {
        std::vector<float>    position, normal;   // three numbers for each point
        std::vector<float>    uv;                 // two, or empty
        std::vector<float>    tangent;            // four, or empty
        std::vector<float>    color;              // four: linear, 0..1; empty when it has none, or all are white
        std::vector<uint32_t> corners;            // three for each triangle
        std::vector<uint32_t> from;               // which of the file's points each one is
        size_t points() const { return from.size(); }
    };
    /// A file may leave the normals out: then its triangles are flat, and a point is there once
    /// for each direction the triangles around it face.
    Shape ShapeOf(const Primitive& p) const {
        Shape s;
        s.position = Floats(p, "POSITION", 3);
        const size_t points = s.position.size() / 3;
        s.corners = Triangles(p, points);
        if (s.corners.empty()) return {};
        s.normal  = Floats(p, "NORMAL", 3);
        s.uv      = PicturePlaces(p);
        s.tangent = Floats(p, "TANGENT", 4);
        s.color   = CornerColors(p, points);
        if (s.uv.size() != points * 2) s.uv.clear();
        if (s.tangent.size() != points * 4) s.tangent.clear();
        if (s.normal.size() == points * 3) {
            s.from.resize(points);
            for (size_t i = 0; i < points; ++i) s.from[i] = static_cast<uint32_t>(i);
            return s;
        }
        Shape flat;
        constexpr uint32_t kNone = ~0u;
        std::vector<uint32_t> last(points, kNone), before;   // of a point of the file: the latest of ours, and the one before each
        for (size_t i = 0; i + 2 < s.corners.size(); i += 3) {
            const float *a = &s.position[s.corners[i] * 3], *b = &s.position[s.corners[i + 1] * 3], *c = &s.position[s.corners[i + 2] * 3];
            const float e[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, f[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
            float n[3] = {e[1] * f[2] - e[2] * f[1], e[2] * f[0] - e[0] * f[2], e[0] * f[1] - e[1] * f[0]};
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (length > 0.0f) for (float& x : n) x /= length;
            else n[1] = 1.0f;
            for (int k = 0; k < 3; ++k) {
                const uint32_t point = s.corners[i + static_cast<size_t>(k)];
                uint32_t same = last[point];
                for (int tries = 0; same != kNone; same = tries < 64 ? before[same] : kNone, ++tries) {
                    const float* m = &flat.normal[same * 3];
                    if (m[0] * n[0] + m[1] * n[1] + m[2] * n[2] > 0.99999f) break;
                }
                if (same != kNone) { flat.corners.push_back(same); continue; }
                before.push_back(last[point]);
                last[point] = static_cast<uint32_t>(flat.from.size());
                flat.corners.push_back(last[point]);
                flat.from.push_back(point);
                flat.position.insert(flat.position.end(), &s.position[point * 3], &s.position[point * 3] + 3);
                flat.normal.insert(flat.normal.end(), n, n + 3);
                if (!s.uv.empty()) flat.uv.insert(flat.uv.end(), &s.uv[point * 2], &s.uv[point * 2] + 2);
                if (!s.color.empty()) flat.color.insert(flat.color.end(), &s.color[point * 4], &s.color[point * 4] + 4);
            }
        }
        return flat;
    }

    /// A place in the file: 16 numbers, column by column.
    using Matrix = std::array<float, 16>;
    static Matrix Under(const Matrix& above, const Matrix& own) {
        Matrix m{};
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                for (int k = 0; k < 4; ++k) m[c * 4 + r] += above[k * 4 + r] * own[c * 4 + k];
        return m;
    }
    /// A node's own transform, below its parent's.
    static Matrix OwnPlace(const Node& n) {
        Matrix m{};
        if (n.matrix.size() == 16) {
            std::copy(n.matrix.begin(), n.matrix.end(), m.begin());
            return m;
        }
        const float x = n.rotation[0], y = n.rotation[1], z = n.rotation[2], w = n.rotation[3];
        const float turn[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y),
                               2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x),
                               2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)};
        for (int c = 0; c < 3; ++c)
            for (int r = 0; r < 3; ++r) m[c * 4 + r] = turn[c * 3 + r] * n.scale[c];
        for (int r = 0; r < 3; ++r) m[12 + r] = n.translation[r];
        m[15] = 1.0f;
        return m;
    }

    /// The nodes as a tree: what each hangs on, where it stands, and whether the scene shows it.
    struct Tree {
        std::vector<int>    parent;   // -1: on nothing
        std::vector<Matrix> place;    // with the transforms of everything above it
        std::vector<char>   shown;    // it, or something above it, is in the file's scene
        std::vector<int>    order;    // every node, what it hangs on before it
    };
    Tree NodeTree() const {
        const int count = static_cast<int>(nodes.size());
        Tree t;
        t.parent.assign(nodes.size(), -1);
        t.place.resize(nodes.size());
        t.shown.assign(nodes.size(), 0);
        for (int n = 0; n < count; ++n)
            for (const int c : nodes[n].children)
                if (c >= 0 && c < count) t.parent[c] = n;
        if (!scenes.empty())
            for (const int n : scenes[scene >= 0 && scene < static_cast<int>(scenes.size()) ? scene : 0].nodes)
                if (n >= 0 && n < count) t.shown[n] = 1;
        // Upward from each node to the first one that is done, then down again. In a broken
        // file a node can be above itself: the way up ends where it comes round.
        std::vector<char> state(nodes.size(), 0);   // 1: on the way up, 2: done
        std::vector<int> way;
        for (int first = 0; first < count; ++first) {
            int n = first;
            for (; n >= 0 && state[n] == 0; n = t.parent[n]) { state[n] = 1; way.push_back(n); }
            if (n >= 0 && state[n] == 1) { t.parent[way.back()] = -1; n = -1; }
            for (; !way.empty(); way.pop_back()) {
                const int at = way.back();
                const Matrix own = OwnPlace(nodes[at]);
                t.place[at] = n >= 0 ? Under(t.place[n], own) : own;
                if (n >= 0 && t.shown[n]) t.shown[at] = 1;
                t.order.push_back(at);
                state[at] = 2;
                n = at;
            }
        }
        return t;
    }

    /// Where a mesh of the file is shown.
    struct PlacedMesh {
        int    node = -1;   // -1: the file has no nodes for its meshes
        int    mesh = -1;
        Matrix place{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        /// A mirror turns the triangles' corners round.
        bool mirrored() const {
            const Matrix& m = place;
            return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[4] * (m[1] * m[10] - m[2] * m[9]) + m[8] * (m[1] * m[6] - m[2] * m[5]) < 0.0f;
        }
    };
    /// Everything the file shows, once for each node with a mesh, in the nodes' order. The
    /// picture, the collider and the cooked file all take their places from here. Files that
    /// break the rules are shown as far as possible: all nodes when the scene names none with
    /// a mesh, all meshes when there is no such node.
    std::vector<PlacedMesh> PlacedMeshes() const {
        const Tree tree = NodeTree();
        std::vector<PlacedMesh> out;
        for (const bool all : {false, true}) {
            if (!out.empty()) break;
            for (size_t n = 0; n < nodes.size(); ++n) {
                if (nodes[n].mesh < 0 || nodes[n].mesh >= static_cast<int>(meshes.size()) || !(all || tree.shown[n])) continue;
                PlacedMesh p;
                p.node  = static_cast<int>(n);
                p.mesh  = nodes[n].mesh;
                p.place = tree.place[n];
                // A mesh with bones stands where they put it, wherever its own node is.
                if (nodes[n].skin >= 0 && nodes[n].skin < static_cast<int>(skins.size())) {
                    const Skin& skin = skins[nodes[n].skin];
                    const int joint = skin.joints.empty() ? -1 : skin.joints[0];
                    if (joint >= 0 && joint < static_cast<int>(nodes.size())) {
                        const std::vector<float> bind = Floats(skin.inverseBindMatrices, 16);
                        p.place = tree.place[joint];
                        if (bind.size() >= 16) {
                            Matrix m;
                            std::copy(bind.begin(), bind.begin() + 16, m.begin());
                            p.place = Under(p.place, m);
                        }
                    }
                }
                out.push_back(p);
            }
        }
        if (out.empty())
            for (size_t m = 0; m < meshes.size(); ++m) {
                PlacedMesh p;
                p.mesh = static_cast<int>(m);
                out.push_back(p);
            }
        return out;
    }

    /// The triangles of a primitive, three corners each: from its list of indices, or its
    /// `points` in their order when it has none. A triangle with a corner beyond the points
    /// is left out. Empty for lines and points, and when the list is cut off.
    std::vector<uint32_t> Triangles(const Primitive& p, size_t points) const {
        std::vector<uint32_t> list, out;
        if (p.mode < 4 || p.mode > 6) return out;
        if (p.indices < 0) {
            for (size_t i = 0; i < points; ++i) list.push_back(static_cast<uint32_t>(i));
        } else {
            size_t stride = 0;
            const uint8_t* from = Elements(p.indices, stride);
            if (!from) return out;
            const Accessor& a = accessors[p.indices];
            const size_t size = static_cast<size_t>(GetAccessorComponentSize(a));
            list.resize(static_cast<size_t>(a.count));
            for (size_t i = 0; i < list.size(); ++i) std::memcpy(&list[i], from + i * stride, size);
        }
        out.reserve(p.mode == 4 ? list.size() : list.size() * 3);
        for (size_t i = 0; i + 2 < list.size(); i += p.mode == 4 ? 3 : 1) {     // 4 = a list, 5 = a strip, 6 = a fan
            uint32_t a = list[p.mode == 6 ? 0 : i], b = list[i + 1], c = list[i + 2];
            if (p.mode == 5 && i % 2 == 1) std::swap(a, b);                     // every second one of a strip is turned round
            if (a < points && b < points && c < points) out.insert(out.end(), {a, b, c});
        }
        return out;
    }

    static int GetAccessorComponentCount(const Accessor& accessor) {
        if (accessor.type == "SCALAR") return 1;
        if (accessor.type == "VEC2") return 2;
        if (accessor.type == "VEC3") return 3;
        if (accessor.type == "VEC4") return 4;
        if (accessor.type == "MAT2") return 4;
        if (accessor.type == "MAT3") return 9;
        if (accessor.type == "MAT4") return 16;
        return 1;
    }

   static int GetAccessorComponentSize(const Accessor& accessor) {
        switch (accessor.componentType) {
            case 5120: return 1; // BYTE
            case 5121: return 1; // UNSIGNED_BYTE
            case 5122: return 2; // SHORT
            case 5123: return 2; // UNSIGNED_SHORT
            case 5125: return 4; // UNSIGNED_INT
            case 5126: return 4; // FLOAT
            default: return 1;
        }
    }

private:
    // `most` is the number that stands for 1, 0 when the numbers stand for themselves.
    template <class Whole>
    static void Widen(const uint8_t* p, size_t components, float most, float* to) {
        for (size_t c = 0; c < components; ++c) {
            Whole v;
            std::memcpy(&v, p + c * sizeof v, sizeof v);
            to[c] = most > 0.0f ? std::max(static_cast<float>(v) / most, -1.0f) : static_cast<float>(v);
        }
    }
};

// ============================================================================
// Simple JSON Parser (minimal implementation)
// ============================================================================

class JsonParser {
public:
    static bool Parse(const std::string& json_str, tinygltf::json& out_json) {
        size_t pos = 0;
        return ParseValue(json_str, pos, out_json);
    }

private:
    static bool ParseValue(const std::string& str, size_t& pos, tinygltf::json& out_value) {
        SkipWhitespace(str, pos);
        
        if (pos >= str.length()) return false;

        char c = str[pos];
        if (c == '{') {
            out_value.type = tinygltf::json::OBJECT_TYPE;
            return ParseObject(str, pos, out_value);
        } else if (c == '[') {
            out_value.type = tinygltf::json::ARRAY_TYPE;
            return ParseArray(str, pos, out_value);
        } else if (c == '"') {
            out_value.type = tinygltf::json::STRING_TYPE;
            return ParseString(str, pos, out_value.string_value);
        } else if (c == 't' || c == 'f') {
            out_value.type = tinygltf::json::BOOLEAN_TYPE;
            if (str.substr(pos, 4) == "true") {
                out_value.bool_value = true;
                pos += 4;
                return true;
            } else if (str.substr(pos, 5) == "false") {
                out_value.bool_value = false;
                pos += 5;
                return true;
            }
            return false;
        } else if (c == 'n') {
            if (str.substr(pos, 4) == "null") {
                out_value.type = tinygltf::json::NULL_TYPE;
                pos += 4;
                return true;
            }
            return false;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            out_value.type = tinygltf::json::NUMBER_TYPE;
            return ParseNumber(str, pos, out_value.number_value);
        }
        return false;
    }

    static bool ParseObject(const std::string& str, size_t& pos, tinygltf::json& out_object) {
        pos++; // skip '{'
        SkipWhitespace(str, pos);

        if (pos < str.length() && str[pos] == '}') {
            pos++;
            return true;
        }

        while (pos < str.length()) {
            SkipWhitespace(str, pos);
            
            std::string key;
            if (!ParseString(str, pos, key)) return false;

            SkipWhitespace(str, pos);
            if (pos >= str.length() || str[pos] != ':') return false;
            pos++; // skip ':'

            tinygltf::json value;
            if (!ParseValue(str, pos, value)) return false;

            out_object.object_value[key] = value;

            SkipWhitespace(str, pos);
            if (pos >= str.length()) return false;

            if (str[pos] == '}') {
                pos++;
                return true;
            } else if (str[pos] == ',') {
                pos++;
                continue;
            }
            return false;
        }
        return false;
    }

    static bool ParseArray(const std::string& str, size_t& pos, tinygltf::json& out_array) {
        pos++; // skip '['
        SkipWhitespace(str, pos);

        if (pos < str.length() && str[pos] == ']') {
            pos++;
            return true;
        }

        while (pos < str.length()) {
            tinygltf::json value;
            if (!ParseValue(str, pos, value)) return false;
            out_array.array_value.push_back(value);

            SkipWhitespace(str, pos);
            if (pos >= str.length()) return false;

            if (str[pos] == ']') {
                pos++;
                return true;
            } else if (str[pos] == ',') {
                pos++;
                continue;
            }
            return false;
        }
        return false;
    }

    static bool ParseString(const std::string& str, size_t& pos, std::string& out_string) {
        if (pos >= str.length() || str[pos] != '"') return false;
        pos++; // skip opening quote

        out_string.clear();
        while (pos < str.length()) {
            char c = str[pos];
            if (c == '"') {
                pos++; // skip closing quote
                return true;
            } else if (c == '\\') {
                if (pos + 1 >= str.length()) return false;
                pos++;
                char escape_char = str[pos];
                switch (escape_char) {
                    case '"': out_string += '"'; break;
                    case '\\': out_string += '\\'; break;
                    case '/': out_string += '/'; break;
                    case 'b': out_string += '\b'; break;
                    case 'f': out_string += '\f'; break;
                    case 'n': out_string += '\n'; break;
                    case 'r': out_string += '\r'; break;
                    case 't': out_string += '\t'; break;
                    default: out_string += escape_char;
                }
            } else {
                out_string += c;
            }
            pos++;
        }
        return false;
    }

    static bool ParseNumber(const std::string& str, size_t& pos, double& out_number) {
        size_t start = pos;
        if (pos < str.length() && str[pos] == '-') pos++;
        
        while (pos < str.length() && str[pos] >= '0' && str[pos] <= '9') pos++;
        if (pos < str.length() && str[pos] == '.') {
            pos++;
            while (pos < str.length() && str[pos] >= '0' && str[pos] <= '9') pos++;
        }
        if (pos < str.length() && (str[pos] == 'e' || str[pos] == 'E')) {
            pos++;
            if (pos < str.length() && (str[pos] == '+' || str[pos] == '-')) pos++;
            while (pos < str.length() && str[pos] >= '0' && str[pos] <= '9') pos++;
        }

        try {
            out_number = std::stod(str.substr(start, pos - start));
            return true;
        } catch (...) {
            return false;
        }
    }

    static void SkipWhitespace(const std::string& str, size_t& pos) {
        while (pos < str.length() && (str[pos] == ' ' || str[pos] == '\t' || str[pos] == '\n' || str[pos] == '\r')) {
            pos++;
        }
    }
};

// ============================================================================
// TinyGLTF Loader Class
// ============================================================================

class TinyGLTF {
public:
    /// Only what the file says about itself: nodes, meshes, accessors with their smallest and
    /// largest values. No numbers of its points and no pictures, so a large file is not read.
    bool without_data = false;

    bool LoadASCIIFromFile(Model* model, std::string* err, std::string* warn, const std::string& filename) {
        std::ifstream ifs(detail::utf8_path(filename), std::ios::binary);
        if (!ifs) {
            if (err) *err = "Cannot open file: " + filename;
            return false;
        }

        std::stringstream ss;
        ss << ifs.rdbuf();
        std::string json_str = ss.str();

        tinygltf::json json_data;
        if (!JsonParser::Parse(json_str, json_data)) {
            if (err) *err = "Failed to parse JSON";
            return false;
        }

        return LoadFromJson(model, json_data, filename, err, warn);
    }

    bool LoadBinaryFromFile(Model* model, std::string* err, std::string* warn, const std::string& filename) {
        std::ifstream ifs(detail::utf8_path(filename), std::ios::binary);
        if (!ifs) {
            if (err) *err = "Cannot open file: " + filename;
            return false;
        }

        ifs.seekg(0, std::ios::end);
        const uint64_t file_size = static_cast<uint64_t>(ifs.tellg());
        ifs.seekg(0, std::ios::beg);
        if (file_size < 20) {
            if (err) *err = "the file is cut off";
            return false;
        }

        // Read glTF binary header
        uint32_t magic;
        ifs.read(reinterpret_cast<char*>(&magic), 4);
        if (magic != 0x46546C67) { // 'glTF'
            if (err) *err = "Invalid glTF binary file";
            return false;
        }

        uint32_t version;
        ifs.read(reinterpret_cast<char*>(&version), 4);
        if (version != 2) {
            if (err) *err = "Only glTF 2.0 is supported";
            return false;
        }

        uint32_t length;
        ifs.read(reinterpret_cast<char*>(&length), 4);

        // Read JSON chunk
        uint32_t chunkLength;
        uint32_t chunkType;
        ifs.read(reinterpret_cast<char*>(&chunkLength), 4);
        ifs.read(reinterpret_cast<char*>(&chunkType), 4);

        if (chunkType != 0x4E4F534A) { // 'JSON'
            if (err) *err = "First chunk is not JSON";
            return false;
        }

        if (chunkLength > file_size - 20) {
            if (err) *err = "the file is cut off";
            return false;
        }
        std::vector<char> json_data_raw(chunkLength);
        ifs.read(json_data_raw.data(), chunkLength);
        std::string json_str(json_data_raw.begin(), json_data_raw.end());

        tinygltf::json json_data;
        if (!JsonParser::Parse(json_str, json_data)) {
            if (err) *err = "Failed to parse glTF JSON";
            return false;
        }

        // Read BIN chunk. NOTE: model->buffers is still empty here (they are
        // parsed by LoadFromJson below), so we must inject the BIN data AFTER
        // the JSON is parsed — otherwise .glb geometry is silently dropped.
        std::vector<uint8_t> bin_data;
        const uint64_t bin_at = 20 + static_cast<uint64_t>(chunkLength) + 8;
        if (!without_data && bin_at <= file_size) {
            ifs.read(reinterpret_cast<char*>(&chunkLength), 4);
            ifs.read(reinterpret_cast<char*>(&chunkType), 4);
            if (chunkType == 0x004E4942) { // 'BIN\0'
                if (chunkLength > file_size - bin_at) {
                    if (err) *err = "the file is cut off";
                    return false;
                }
                bin_data.resize(chunkLength);
                ifs.read(reinterpret_cast<char*>(bin_data.data()), chunkLength);
            }
        }

        if (!LoadFromJson(model, json_data, filename, err, warn)) return false;

        // GLB keeps all geometry in the BIN chunk; buffer[0] has an empty uri,
        // so LoadFromJson leaves its data empty — fill it from the BIN chunk.
        if (!bin_data.empty() && !model->buffers.empty() &&
            model->buffers[0].data.empty()) {
            model->buffers[0].data = std::move(bin_data);
        }
        return true;
    }

private:
    static void ReadTexture(const tinygltf::json& from, const char* name, TextureInfo& out) {
        if (!from.Has(name)) return;
        const auto& t = from.Get(name);
        out.index    = t.GetNumberAsInt("index", -1);
        out.texCoord = t.GetNumberAsInt("texCoord", 0);
        const auto& place = t.Get("extensions").Get("KHR_texture_transform");
        if (place.type != json::OBJECT_TYPE) return;
        out.texCoord = place.GetNumberAsInt("texCoord", out.texCoord);
        out.turn     = static_cast<float>(place.GetNumberAsDouble("rotation", 0.0));
        const auto &offset = place.GetArrayAsArray("offset"), &scale = place.GetArrayAsArray("scale");
        for (size_t i = 0; i < 2 && i < offset.size(); ++i) out.offset[i] = static_cast<float>(offset[i].number_value);
        for (size_t i = 0; i < 2 && i < scale.size(); ++i) out.stretch[i] = static_cast<float>(scale[i].number_value);
    }

    bool LoadFromJson(Model* model, const tinygltf::json& json_data, const std::string& filename, std::string* err, std::string* warn) {
        model->path = filename;

        // Triangles that are packed (gltfpack -c, "Compression" in Blender's export): without
        // unpacking them the file is only an empty shell. Say what to do instead.
        for (const auto& needs : json_data.GetArrayAsArray("extensionsRequired"))
            for (const char* packed : {"KHR_draco_mesh_compression", "EXT_meshopt_compression", "KHR_meshopt_compression"})
                if (needs.string_value == packed) {
                    if (err) *err = std::string("its triangles are packed (") + packed + "), which cannot be read. Export it without compression; "
                                    "smaller numbers (KHR_mesh_quantization, gltfpack without -c) are fine";
                    return false;
                }

        // Parse asset
        if (json_data.Has("asset")) {
            const auto& asset_json = json_data.Get("asset");
            model->asset.version = asset_json.GetStringAsString("version", "2.0");
        }

        // Parse buffers
        if (json_data.Has("buffers")) {
            const auto& buffers_json = json_data.GetArrayAsArray("buffers");
            for (const auto& buf_json : buffers_json) {
                Buffer buffer;
                buffer.name = buf_json.GetStringAsString("name", "");
                buffer.uri = buf_json.GetStringAsString("uri", "");
                buffer.byteLength = buf_json.GetNumberAsInt("byteLength", 0);
                
                if (without_data) {
                } else if (detail::bytes_of_uri(buffer.uri, buffer.data)) {
                    buffer.uri.clear();
                } else if (!buffer.uri.empty()) {   // a file beside this one
                    buffer.uri = detail::file_of_uri(buffer.uri);
                    std::string bin_path = filename.substr(0, filename.find_last_of("/\\") + 1) + buffer.uri;
                    std::ifstream bin_file(detail::utf8_path(bin_path), std::ios::binary);
                    if (!bin_file) {
                        if (err) *err = "its file '" + buffer.uri + "' is not there";
                        return false;
                    }
                    bin_file.seekg(0, std::ios::end);
                    size_t file_size = bin_file.tellg();
                    bin_file.seekg(0, std::ios::beg);
                    buffer.data.resize(file_size);
                    bin_file.read(reinterpret_cast<char*>(buffer.data.data()), file_size);
                    if (buffer.byteLength > 0 && file_size < static_cast<size_t>(buffer.byteLength)) {
                        if (err) *err = "its file '" + buffer.uri + "' is cut off";
                        return false;
                    }
                }
                model->buffers.push_back(buffer);
            }
        }

        // Parse buffer views
        if (json_data.Has("bufferViews")) {
            const auto& views_json = json_data.GetArrayAsArray("bufferViews");
            for (const auto& view_json : views_json) {
                BufferView view;
                view.buffer = view_json.GetNumberAsInt("buffer", 0);
                view.byteOffset = view_json.GetNumberAsInt("byteOffset", 0);
                view.byteLength = view_json.GetNumberAsInt("byteLength", 0);
                view.byteStride = view_json.GetNumberAsInt("byteStride", 0);
                view.target = view_json.GetNumberAsInt("target", 0);
                model->bufferViews.push_back(view);
            }
        }

        // Parse accessors
        if (json_data.Has("accessors")) {
            const auto& accessors_json = json_data.GetArrayAsArray("accessors");
            for (const auto& acc_json : accessors_json) {
                Accessor accessor;
                accessor.bufferView = acc_json.GetNumberAsInt("bufferView", -1);
                accessor.byteOffset = acc_json.GetNumberAsInt("byteOffset", 0);
                accessor.componentType = acc_json.GetNumberAsInt("componentType", 5126);
                accessor.count = acc_json.GetNumberAsInt("count", 0);
                accessor.normalized = acc_json.Get("normalized").bool_value;
                accessor.type = acc_json.GetStringAsString("type", "SCALAR");
                for (const auto& v : acc_json.GetArrayAsArray("min")) accessor.minValues.push_back(v.number_value);
                for (const auto& v : acc_json.GetArrayAsArray("max")) accessor.maxValues.push_back(v.number_value);
                model->accessors.push_back(accessor);
            }
        }

        // Parse meshes
        if (json_data.Has("meshes")) {
            const auto& meshes_json = json_data.GetArrayAsArray("meshes");
            for (const auto& mesh_json : meshes_json) {
                Mesh mesh;
                mesh.name = mesh_json.GetStringAsString("name", "");
                
                if (mesh_json.Has("primitives")) {
                    const auto& prims_json = mesh_json.GetArrayAsArray("primitives");
                    for (const auto& prim_json : prims_json) {
                        Primitive primitive;
                        primitive.indices = prim_json.GetNumberAsInt("indices", -1);
                        primitive.material = prim_json.GetNumberAsInt("material", -1);
                        primitive.mode = prim_json.GetNumberAsInt("mode", 4);

                        if (prim_json.Has("attributes")) {
                            const auto& attr_json = prim_json.Get("attributes");
                            for (const auto& attr_pair : attr_json.object_value) {
                                primitive.attributes[attr_pair.first] = static_cast<int>(attr_pair.second.number_value);
                            }
                        }
                        mesh.primitives.push_back(primitive);
                    }
                }
                model->meshes.push_back(mesh);
            }
        }

        // Parse nodes
        if (json_data.Has("nodes")) {
            const auto& nodes_json = json_data.GetArrayAsArray("nodes");
            for (const auto& node_json : nodes_json) {
                Node node;
                node.name = node_json.GetStringAsString("name", "");
                node.mesh = node_json.GetNumberAsInt("mesh", -1);
                node.skin = node_json.GetNumberAsInt("skin", -1);

                if (node_json.Has("matrix")) {
                    const auto& m = node_json.GetArrayAsArray("matrix");
                    if (m.size() >= 16) {
                        node.matrix.resize(16);
                        for (int i = 0; i < 16; ++i) node.matrix[i] = (float)m[i].number_value;
                    }
                }
                if (node_json.Has("translation")) {
                    const auto& trans = node_json.GetArrayAsArray("translation");
                    if (trans.size() >= 3) {
                        node.translation = {(float)trans[0].number_value, (float)trans[1].number_value, (float)trans[2].number_value};
                    }
                }
                if (node_json.Has("rotation")) {
                    const auto& rot = node_json.GetArrayAsArray("rotation");
                    if (rot.size() >= 4) {
                        node.rotation = {(float)rot[0].number_value, (float)rot[1].number_value, (float)rot[2].number_value, (float)rot[3].number_value};
                    }
                }
                if (node_json.Has("scale")) {
                    const auto& scl = node_json.GetArrayAsArray("scale");
                    if (scl.size() >= 3) {
                        node.scale = {(float)scl[0].number_value, (float)scl[1].number_value, (float)scl[2].number_value};
                    }
                }
                if (node_json.Has("children")) {
                    const auto& children = node_json.GetArrayAsArray("children");
                    for (const auto& child : children) {
                        node.children.push_back(static_cast<int>(child.number_value));
                    }
                }

                model->nodes.push_back(node);
            }
        }

        // Parse scenes
        if (json_data.Has("scenes")) {
            const auto& scenes_json = json_data.GetArrayAsArray("scenes");
            for (const auto& scene_json : scenes_json) {
                Scene scene;
                if (scene_json.Has("nodes")) {
                    const auto& scene_nodes = scene_json.GetArrayAsArray("nodes");
                    for (const auto& node_idx : scene_nodes) {
                        scene.nodes.push_back(static_cast<int>(node_idx.number_value));
                    }
                }
                model->scenes.push_back(scene);
            }
        }

        if (json_data.Has("scene")) {
            model->scene = json_data.GetNumberAsInt("scene", 0);
        }

        // Parse images
        if (json_data.Has("images")) {
            const auto& imgs_json = json_data.GetArrayAsArray("images");
            for (const auto& img_json : imgs_json) {
                Image image;
                image.name       = img_json.GetStringAsString("name", "");
                image.uri        = img_json.GetStringAsString("uri", "");
                image.mimeType   = img_json.GetStringAsString("mimeType", "");
                image.bufferView = img_json.GetNumberAsInt("bufferView", -1);
                // Written into the file as text: like one in a .glb from here on.
                Buffer inside;
                if (detail::bytes_of_uri(image.uri, inside.data, &image.mimeType)) {
                    BufferView view;
                    view.buffer     = static_cast<int>(model->buffers.size());
                    view.byteLength = static_cast<int>(inside.data.size());
                    image.uri.clear();
                    image.bufferView = static_cast<int>(model->bufferViews.size());
                    model->buffers.push_back(std::move(inside));
                    model->bufferViews.push_back(view);
                } else {
                    image.uri = detail::file_of_uri(image.uri);
                }
                model->images.push_back(image);
            }
        }

        // Parse samplers
        if (json_data.Has("samplers")) {
            const auto& samps_json = json_data.GetArrayAsArray("samplers");
            for (const auto& s_json : samps_json) {
                Sampler s;
                s.magFilter = s_json.GetNumberAsInt("magFilter", 9729);
                s.minFilter = s_json.GetNumberAsInt("minFilter", 9729);
                s.wrapS     = s_json.GetNumberAsInt("wrapS", 10497);
                s.wrapT     = s_json.GetNumberAsInt("wrapT", 10497);
                model->samplers.push_back(s);
            }
        }

        // Parse textures (image + sampler index pairs)
        if (json_data.Has("textures")) {
            const auto& tex_json = json_data.GetArrayAsArray("textures");
            for (const auto& t_json : tex_json) {
                Texture t;
                t.source  = t_json.GetNumberAsInt("source", -1);
                t.sampler = t_json.GetNumberAsInt("sampler", -1);
                t.name    = t_json.GetStringAsString("name", "");
                model->textures.push_back(t);
            }
        }

        // Parse materials
        if (json_data.Has("materials")) {
            const auto& mats_json = json_data.GetArrayAsArray("materials");
            for (const auto& m_json : mats_json) {
                Material mat;
                mat.name        = m_json.GetStringAsString("name", "");
                mat.alphaMode   = m_json.GetStringAsString("alphaMode", "OPAQUE");
                mat.alphaCutoff = static_cast<float>(m_json.GetNumberAsDouble("alphaCutoff", 0.5));

                // doubleSided
                if (m_json.Has("doubleSided")) {
                    const auto& v = m_json.Get("doubleSided");
                    if (v.type == json::BOOLEAN_TYPE) mat.doubleSided = v.bool_value;
                }

                // pbrMetallicRoughness
                if (m_json.Has("pbrMetallicRoughness")) {
                    const auto& pbr = m_json.Get("pbrMetallicRoughness");
                    auto& out = mat.pbrMetallicRoughness;

                    if (pbr.Has("baseColorFactor")) {
                        const auto& f = pbr.GetArrayAsArray("baseColorFactor");
                        out.baseColorFactor.clear();
                        for (const auto& v : f) out.baseColorFactor.push_back(static_cast<float>(v.number_value));
                        while (out.baseColorFactor.size() < 4) out.baseColorFactor.push_back(1.0f);
                    }
                    out.metallicFactor  = static_cast<float>(pbr.GetNumberAsDouble("metallicFactor",  1.0));
                    out.roughnessFactor = static_cast<float>(pbr.GetNumberAsDouble("roughnessFactor", 1.0));

                    ReadTexture(pbr, "baseColorTexture", out.baseColorTexture);
                    ReadTexture(pbr, "metallicRoughnessTexture", out.metallicRoughnessTexture);
                }

                ReadTexture(m_json, "normalTexture", mat.normalTexture);
                ReadTexture(m_json, "occlusionTexture", mat.occlusionTexture);
                ReadTexture(m_json, "emissiveTexture", mat.emissiveTexture);
                mat.normalTexture.scale       = static_cast<float>(m_json.Get("normalTexture").GetNumberAsDouble("scale", 1.0));
                mat.occlusionTexture.strength = static_cast<float>(m_json.Get("occlusionTexture").GetNumberAsDouble("strength", 1.0));
                if (m_json.Has("extensions")) {
                    const auto& ex = m_json.Get("extensions");
                    if (ex.type == json::OBJECT_TYPE) mat.extensions = ex.object_value;
                }
                if (m_json.Has("emissiveFactor")) {
                    const auto& f = m_json.GetArrayAsArray("emissiveFactor");
                    mat.emissiveFactor.clear();
                    for (const auto& v : f) mat.emissiveFactor.push_back(static_cast<float>(v.number_value));
                    while (mat.emissiveFactor.size() < 3) mat.emissiveFactor.push_back(0.0f);
                }

                model->materials.push_back(mat);
            }
        }

        // Parse skins (joint hierarchy + inverse-bind matrices)
        if (json_data.Has("skins")) {
            const auto& skins_json = json_data.GetArrayAsArray("skins");
            for (const auto& s_json : skins_json) {
                Skin skin;
                skin.name                = s_json.GetStringAsString("name", "");
                skin.inverseBindMatrices = s_json.GetNumberAsInt("inverseBindMatrices", -1);
                skin.skeleton            = s_json.GetNumberAsInt("skeleton", -1);
                const auto& joints = s_json.GetArrayAsArray("joints");
                for (const auto& j : joints)
                    skin.joints.push_back(static_cast<int>(j.number_value));
                model->skins.push_back(skin);
            }
        }

        // Parse animations (samplers + channels targeting node TRS)
        if (json_data.Has("animations")) {
            const auto& anims_json = json_data.GetArrayAsArray("animations");
            for (const auto& a_json : anims_json) {
                Animation anim;
                anim.name = a_json.GetStringAsString("name", "");
                for (const auto& s_json : a_json.GetArrayAsArray("samplers")) {
                    AnimationSampler samp;
                    samp.input         = s_json.GetNumberAsInt("input", -1);
                    samp.output        = s_json.GetNumberAsInt("output", -1);
                    samp.interpolation = s_json.GetStringAsString("interpolation", "LINEAR");
                    anim.samplers.push_back(samp);
                }
                for (const auto& c_json : a_json.GetArrayAsArray("channels")) {
                    AnimationChannel chan;
                    chan.sampler = c_json.GetNumberAsInt("sampler", -1);
                    if (c_json.Has("target")) {
                        const auto& t = c_json.Get("target");
                        chan.target.node = t.GetNumberAsInt("node", -1);
                        chan.target.path = t.GetStringAsString("path", "");
                    }
                    anim.channels.push_back(chan);
                }
                model->animations.push_back(anim);
            }
        }

        return true;
    }
};

} // namespace tinygltf

#endif // TINYGLTF_HEADER_ONLY_DEFINITION
