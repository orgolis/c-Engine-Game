#include "ready_model_file.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <type_traits>

namespace gws::renderer::gpu {
namespace {

struct Out {
    std::vector<unsigned char> to;
    void raw(const void* p, size_t n) { const auto* b = static_cast<const unsigned char*>(p); to.insert(to.end(), b, b + n); }
    template <class T> void one(const T& v) { static_assert(std::is_trivially_copyable_v<T>); raw(&v, sizeof v); }
    void count(size_t n) { one(static_cast<uint32_t>(n)); }
    template <class T> void all(const std::vector<T>& v) { count(v.size()); raw(v.data(), v.size() * sizeof(T)); }
    void text(const std::string& s) { count(s.size()); raw(s.data(), s.size()); }
    /// Things of a few bytes each, packed.
    template <class T> void points(const std::vector<T>& v) {
        static_assert(sizeof(T) % 4 == 0 && sizeof(T) <= 256);
        count(v.size());
        std::vector<unsigned char> packed(meshopt_encodeVertexBufferBound(v.size(), sizeof(T)));
        packed.resize(v.empty() ? 0 : meshopt_encodeVertexBuffer(packed.data(), packed.size(), v.data(), v.size(), sizeof(T)));
        all(packed);
    }
    void corners(const std::vector<uint32_t>& v, size_t of_points) {
        count(v.size());
        std::vector<unsigned char> packed(meshopt_encodeIndexBufferBound(v.size(), of_points));
        packed.resize(v.empty() ? 0 : meshopt_encodeIndexBuffer(packed.data(), packed.size(), v.data(), v.size()));
        all(packed);
    }
};

struct In {
    const unsigned char* at;
    const unsigned char* end;
    bool ok = true;

    size_t left() const { return static_cast<size_t>(end - at); }
    bool raw(void* p, size_t n) {
        if (!ok || n > left()) return ok = false;
        if (n) std::memcpy(p, at, n);
        at += n;
        return true;
    }
    template <class T> T one() { T v{}; raw(&v, sizeof v); return v; }
    bool yes() { return one<uint8_t>() != 0; }
    /// How many follow, of at least `bytes` each: never more than there is room for in the rest.
    size_t count(size_t bytes) {
        const size_t n = one<uint32_t>();
        if (ok && n > left() / bytes) ok = false;
        return ok ? n : 0;
    }
    template <class T> void all(std::vector<T>& v) { v.resize(count(sizeof(T))); raw(v.data(), v.size() * sizeof(T)); }
    void text(std::string& s) { s.resize(count(1)); raw(s.data(), s.size()); }
    /// The packed ones say how many they are; at most 256 times the bytes they take.
    template <class Unpack, class T> void packed(std::vector<T>& v, Unpack&& unpack) {
        const size_t n = one<uint32_t>(), bytes = count(1);
        if (!ok || (n == 0) != (bytes == 0) || n / 256 > bytes) { ok = false; return; }
        v.resize(n);
        if (n && !unpack(v, at, bytes)) ok = false;
        at += bytes;
    }
    template <class T> void points(std::vector<T>& v) {
        packed(v, [](std::vector<T>& to, const unsigned char* p, size_t n) { return meshopt_decodeVertexBuffer(to.data(), to.size(), sizeof(T), p, n) == 0; });
    }
    void corners(std::vector<uint32_t>& v, size_t of_points) {
        packed(v, [](std::vector<uint32_t>& to, const unsigned char* p, size_t n) {
            return to.size() % 3 == 0 && meshopt_decodeIndexBuffer(to.data(), to.size(), sizeof(uint32_t), p, n) == 0;
        });
        ok = ok && std::all_of(v.begin(), v.end(), [&](uint32_t i) { return i < of_points; });
    }
};

void write(Out& o, const SamplerDesc& s) {
    o.one(s.min_filter); o.one(s.mag_filter); o.one(s.mipmap_mode);
    o.one(s.address_u);  o.one(s.address_v);  o.one(s.address_w);
    o.one(s.max_anisotropy); o.one(s.min_lod); o.one(s.max_lod); o.one(s.border_color);
}
void read(In& i, SamplerDesc& s) {
    s.min_filter = i.one<VkFilter>();             s.mag_filter = i.one<VkFilter>();             s.mipmap_mode = i.one<VkSamplerMipmapMode>();
    s.address_u  = i.one<VkSamplerAddressMode>(); s.address_v  = i.one<VkSamplerAddressMode>(); s.address_w   = i.one<VkSamplerAddressMode>();
    s.max_anisotropy = i.one<float>(); s.min_lod = i.one<float>(); s.max_lod = i.one<float>(); s.border_color = i.one<VkBorderColor>();
}

}  // namespace

std::vector<unsigned char> to_bytes(const ReadyModel& model) {
    Out o;
    o.count(model.meshes.size());
    for (const ReadyMesh& m : model.meshes) {
        if (!m.vertices.empty() || m.indices.size() % 3 != 0) return {};
        o.points(m.card);
        o.points(m.colors);
        o.corners(m.indices, m.card.size());
        o.one(static_cast<uint8_t>(m.double_sided));
        o.count(m.submeshes.size());
        for (const Submesh& s : m.submeshes) {
            o.one(s.material_index);
            o.one(static_cast<uint8_t>(s.closed));
            o.one(static_cast<uint8_t>(s.corners_turned));
            o.all(s.lods);
            o.all(s.lod0_meshlets);
        }
    }
    o.count(model.pictures.size());
    for (const ReadyPicture& p : model.pictures) {
        o.text(p.file);
        o.one(static_cast<uint8_t>(p.settings.srgb));
        o.one(static_cast<uint8_t>(p.settings.gen_mips));
        o.one(static_cast<uint8_t>(p.settings.prefer_cooked));
        write(o, p.settings.sampler);
        if (!p.file.empty()) continue;                 // (read again from there)
        o.one(p.width); o.one(p.height); o.one(p.levels); o.one(p.blocks);
        o.all(p.data);
    }
    o.count(model.looks.size());
    for (const ReadyModel::Look& l : model.looks) {
        o.one(l.numbers);
        o.one(l.pictures);
        o.one(static_cast<uint8_t>(l.blend));
        o.text(l.name);
    }
    o.count(model.draws.size());
    for (const ReadyModel::Draw& d : model.draws) {
        o.one(d.mesh); o.one(d.part); o.one(d.look); o.one(d.at);
        o.one(static_cast<uint8_t>(d.blend));
    }
    return std::move(o.to);
}

std::unique_ptr<ReadyModel> from_bytes(const std::vector<unsigned char>& bytes) {
    In i{bytes.data(), bytes.data() + bytes.size()};
    auto model = std::make_unique<ReadyModel>();
    model->meshes.resize(i.count(8));
    for (ReadyMesh& m : model->meshes) {
        i.points(m.card);
        i.points(m.colors);
        i.corners(m.indices, m.card.size());
        m.double_sided = i.yes();
        m.submeshes.resize(i.count(8));
        for (Submesh& s : m.submeshes) {
            s.material_index = i.one<uint32_t>();
            s.closed         = i.yes();
            s.corners_turned = i.yes();
            i.all(s.lods);
            i.all(s.lod0_meshlets);
            const auto inside = [&](size_t first, size_t n) { return first <= m.indices.size() && n <= m.indices.size() - first; };
            for (const MeshLod& l : s.lods) i.ok = i.ok && inside(l.index_offset, l.index_count);
            for (const Meshlet& c : s.lod0_meshlets) i.ok = i.ok && inside(c.first_index, c.index_count);
        }
        if (!i.ok) return nullptr;
    }
    model->pictures.resize(i.count(8));
    for (ReadyPicture& p : model->pictures) {
        i.text(p.file);
        p.settings.srgb          = i.yes();
        p.settings.gen_mips      = i.yes();
        p.settings.prefer_cooked = i.yes();
        read(i, p.settings.sampler);
        if (!p.file.empty()) continue;
        p.width = i.one<uint32_t>(); p.height = i.one<uint32_t>(); p.levels = i.one<uint32_t>(); p.blocks = i.one<VkFormat>();
        i.all(p.data);
        if (p.blocks == VK_FORMAT_UNDEFINED) i.ok = i.ok && p.data.size() == uint64_t{4} * p.width * p.height;
        if (!i.ok) return nullptr;
    }
    model->looks.resize(i.count(sizeof(MaterialUniforms)));
    for (ReadyModel::Look& l : model->looks) {
        l.numbers  = i.one<MaterialUniforms>();
        l.pictures = i.one<std::array<int, 5>>();
        l.blend    = i.yes();
        i.text(l.name);
        for (const int p : l.pictures) i.ok = i.ok && p >= -1 && p < static_cast<int>(model->pictures.size());
    }
    model->draws.resize(i.count(sizeof(glm::mat4)));
    for (ReadyModel::Draw& d : model->draws) {
        d.mesh  = i.one<uint32_t>();
        d.part  = i.one<uint32_t>();
        d.look  = i.one<int>();
        d.at    = i.one<glm::mat4>();
        d.blend = i.yes();
        i.ok = i.ok && d.mesh < model->meshes.size() && d.part < model->meshes[d.mesh].submeshes.size() && d.look < static_cast<int>(model->looks.size());
    }
    return i.ok && i.left() == 0 && !model->draws.empty() ? std::move(model) : nullptr;
}

}  // namespace gws::renderer::gpu
