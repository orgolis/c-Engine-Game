// ============================================================================
// terraingpu_check -- the ground of the terrains on a real graphics card: its
// shape (editor/terrain_meshes.h) and its paint (editor/terrain_materials.h).
//
// Flies over two terrains, sculpts and digs, switches one of them off and takes
// it away, with two frames at a time as in the editor. Every frame the card
// copies all it is to draw, and that is read: each point has the height the
// ground has now, and the pieces cover the ground once. Then the same with a
// brush full of paint: what the card has of it is what the terrain has, and
// only what the brush has touched was sent. The validation layers must have
// nothing to say, above all not that something was destroyed too early.
// ============================================================================
#include "terrain_materials.h"
#include "terrain_meshes.h"

#include "jobs/job_system.h"
#include "material_asset_cache.h"
#include "scene.h"
#include "terrain_component.h"
#include "terrain_stamps.h"
#include "vk_mem_alloc.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_texture_manager.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

using namespace gws::renderer::gpu;
using schizo::editor::TerrainMaterials;
using schizo::editor::TerrainMeshes;
using schizo::scene::TerrainComponent;

namespace {

int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& what) {
    if (ok) ++g_pass; else ++g_fail;
    std::printf("  [%s] %s\n", ok ? "OK" : "FAIL", what.c_str());
}

void shape(TerrainComponent& t, float wild) {
    const int n = t.GetResolution();
    for (int z = 0; z <= n; ++z)
        for (int x = 0; x <= n; ++x)
            t.SetHeightAt(x, z, wild * (20.0f * std::sin(static_cast<float>(x) * 0.021f) * std::cos(static_cast<float>(z) * 0.017f) +
                                        0.4f * std::sin(static_cast<float>(x) * 1.1f + static_cast<float>(z) * 0.8f)));
    t.MarkDirty();
}

// What the card is to copy: all of a buffer, or of a picture that shaders read.
struct From {
    VkBuffer     buffer = VK_NULL_HANDLE;
    VkImage      image  = VK_NULL_HANDLE;
    std::uint32_t side  = 0;                 // of the picture
    VkDeviceSize size   = 0;
};
std::vector<From> all_of(const std::vector<const Mesh*>& meshes) {
    std::vector<From> out;
    for (const Mesh* m : meshes) {
        out.push_back({m->get_vertex_buffer(), VK_NULL_HANDLE, 0, m->vertex_count() * sizeof(GroundVertex)});
        out.push_back({m->get_index_buffer(), VK_NULL_HANDLE, 0, m->index_count() * std::uint64_t{m->index_size()}});
    }
    return out;
}

// The copies, in memory this program can read.
struct Copied {
    VkBuffer      buffer = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    const std::uint8_t* at = nullptr;
    VkDeviceSize  size = 0;
};

struct Card {
    VulkanDevice device;
    VkCommandBuffer cmd[2]{};
    VkFence         done[2]{};
    Copied          copied[2];
    std::uint64_t   frame = 0;

    void open() {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = device.get_command_pool();
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 2;
        vkAllocateCommandBuffers(device.get_device(), &ai, cmd);
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        for (VkFence& f : done) vkCreateFence(device.get_device(), &fi, nullptr, &f);
    }
    void close() {
        vkDeviceWaitIdle(device.get_device());
        for (Copied& c : copied) if (c.buffer) vmaDestroyBuffer(device.allocator(), c.buffer, c.memory);
        for (VkFence f : done) vkDestroyFence(device.get_device(), f, nullptr);
        vkFreeCommandBuffers(device.get_device(), device.get_command_pool(), 2, cmd);
    }
    void need(Copied& c, VkDeviceSize size) {
        if (c.size >= size) return;
        if (c.buffer) vmaDestroyBuffer(device.allocator(), c.buffer, c.memory);
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size  = size * 3 / 2;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        VmaAllocationInfo info{};
        vmaCreateBuffer(device.allocator(), &bi, &ai, &c.buffer, &c.memory, &info);
        c.at   = static_cast<const std::uint8_t*>(info.pMappedData);
        c.size = bi.size;
    }
    // One frame: `make(cmd)` says what is to be copied, and the card does it. The copies of the frame
    // before are still under way while this one is made. `read`: wait for it and look.
    template <class Make, class Look>
    void operator()(Make&& make, bool read, Look&& look) {
        const std::size_t i = frame++ % 2;
        vkWaitForFences(device.get_device(), 1, &done[i], VK_TRUE, UINT64_MAX);
        vkResetFences(device.get_device(), 1, &done[i]);
        vkResetCommandBuffer(cmd[i], 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd[i], &bi);
        const std::vector<From> parts = make(cmd[i]);
        VkDeviceSize all = 0;
        for (const From& p : parts) all += p.size;
        need(copied[i], std::max<VkDeviceSize>(all, 16));
        VkDeviceSize at = 0;
        for (const From& p : parts) {
            if (p.image) {
                turn(cmd[i], p.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
                VkBufferImageCopy region{};
                region.bufferOffset     = at;
                region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                region.imageExtent      = {p.side, p.side, 1};
                vkCmdCopyImageToBuffer(cmd[i], p.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, copied[i].buffer, 1, &region);
                turn(cmd[i], p.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            } else {
                const VkBufferCopy region{0, at, p.size};
                vkCmdCopyBuffer(cmd[i], p.buffer, copied[i].buffer, 1, &region);
            }
            at += p.size;
        }
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd[i], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        vkEndCommandBuffer(cmd[i]);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd[i];
        vkQueueSubmit(device.get_graphics_queue(), 1, &si, done[i]);
        if (!read) return;
        vkWaitForFences(device.get_device(), 1, &done[i], VK_TRUE, UINT64_MAX);
        vmaInvalidateAllocation(device.allocator(), copied[i].memory, 0, VK_WHOLE_SIZE);
        look(copied[i].at);
    }
    // As a pass that reads it in its fragment shaders would leave it.
    static void turn(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to) {
        const bool out = to == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask       = out ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask       = out ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout           = from;
        b.newLayout           = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image               = image;
        b.subresourceRange    = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd, out ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
                             out ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
};

// What the card has of one terrain against the ground: how far the worst point is off it, and which part of
// it the triangles cover. A skirt stands, so it covers nothing, and its foot is no point of the ground.
struct Seen { double off = 0.0, covered = 0.0; std::size_t triangles = 0; };
Seen look_at(const TerrainComponent& t, const std::vector<const Mesh*>& meshes, const std::uint8_t*& at) {
    Seen s;
    const float half = t.GetSize() * 0.5f, cell = t.CellSize();
    for (const Mesh* m : meshes) {
        const auto* v = reinterpret_cast<const GroundVertex*>(at);
        at += m->vertex_count() * sizeof(GroundVertex);
        std::vector<std::uint32_t> idx(m->index_count());
        if (m->index_size() == 2) std::copy_n(reinterpret_cast<const std::uint16_t*>(at), idx.size(), idx.begin());
        else                      std::copy_n(reinterpret_cast<const std::uint32_t*>(at), idx.size(), idx.begin());
        at += idx.size() * m->index_size();
        for (std::uint32_t i = 0; i + 2 < m->index_count(); i += 3) {
            if (std::max({idx[i], idx[i + 1], idx[i + 2]}) >= m->vertex_count()) { s.off = 1e9; continue; }
            const glm::vec3 a = v[idx[i]].position, b = v[idx[i + 1]].position, c = v[idx[i + 2]].position;
            const double area = 0.5 * (double(b.z - a.z) * (c.x - a.x) - double(b.x - a.x) * (c.z - a.z));
            if (std::abs(area) < 1e-6 * cell * cell) continue;
            s.covered += area;
            ++s.triangles;
            for (const glm::vec3& p : {a, b, c}) {
                const int x = static_cast<int>(std::lround((p.x + half) / cell)), z = static_cast<int>(std::lround((p.z + half) / cell));
                s.off = std::max(s.off, std::abs(double(p.y) - double(t.HeightAt(x, z)) * t.GetHeightScale()));
            }
        }
    }
    s.covered /= double(t.GetSize()) * t.GetSize();
    return s;
}

void the_shape(Card& card) {
    std::printf("The shape:\n");
    static std::size_t destroyed = 0;
    Mesh::set_destroy_listener([](void*, const Mesh*) { ++destroyed; }, nullptr);
    auto scene = std::make_shared<schizo::scene::Scene>();
    const auto large = scene->CreateEntity("Ground"), small = scene->CreateEntity("Beside it");
    const auto a = large->AddComponent<TerrainComponent>(1024, 2048.0f), b = small->AddComponent<TerrainComponent>(200, 300.0f);
    shape(*a, 1.0f);
    shape(*b, 0.5f);
    b->SetHeightScale(1.5f);
    small->GetTransform()->SetLocalPosition(glm::vec3(1300.0f, 20.0f, 0.0f));
    TerrainMeshes meshes;
    const auto place = [](const schizo::scene::Entity& e) { return e.GetTransform()->GetWorldMatrix(); };

    std::size_t made = 0, most_made = 0;
    glm::vec3 eye(0.0f, 60.0f, 0.0f);
    Seen seen_a, seen_b;
    const auto frame = [&](bool read) {
        card([&](VkCommandBuffer cmd) {
            meshes.frame(*scene, card.device, cmd, eye, place);
            made += meshes.counts().made;
            std::vector<const Mesh*> all = meshes.of(large->GetId());
            const auto& other = meshes.of(small->GetId());
            all.insert(all.end(), other.begin(), other.end());
            return all_of(all);
        }, read, [&](const std::uint8_t* at) {
            seen_a = look_at(*a, meshes.of(large->GetId()), at);
            seen_b = look_at(*b, meshes.of(small->GetId()), at);
        });
    };
    const auto right = [&](const Seen& s) { return s.off < 2e-3 && std::abs(s.covered - 1.0) < 1e-4; };
    const auto say = [](const Seen& s) { return std::to_string(s.triangles) + " triangles, " + std::to_string(s.off) + " m off at most, " + std::to_string(s.covered * 100.0) + " % covered"; };

    frame(true);
    check(right(seen_a) && right(seen_b), "the first frame shows all of the ground (" + say(seen_a) + "; " + say(seen_b) + ")");
    check(meshes.counts().missing == 0 && meshes.counts().terrains == 2 && meshes.counts().drawn == made, "and nothing is missing (" + std::to_string(made) + " pieces)");
    // It begins coarse, and is as fine as it gets a few frames later.
    int looked = 1;
    while (meshes.loading() && looked < 200) { frame(false); ++looked; }
    frame(true);
    check(!meshes.loading() && right(seen_a) && right(seen_b), "after " + std::to_string(looked) + " frames it is as fine as it should be (" + say(seen_a) + ")");
    frame(false);
    check(meshes.counts().made == 0, "another look from the same place makes nothing");

    bool ok_a = true, ok_b = true, few = true;
    std::size_t looks = 0, steps = 0;
    for (int i = 0; i < 240; ++i) {
        const float to = static_cast<float>(i) * 0.03f;
        eye = glm::vec3(900.0f * std::sin(to), 30.0f + 200.0f * std::abs(std::sin(to * 0.7f)), 900.0f * std::cos(to * 1.3f));
        const bool stroke = i % 3 == 0;
        if (stroke) {
            const int x = 40 + (i * 37) % 900, z = 60 + (i * 53) % 880;
            for (int k = z - 6; k <= z + 6; ++k) for (int j = x - 6; j <= x + 6; ++j) a->SetHeightAt(j, k, a->HeightAt(j, k) + 1.5f);
            a->MarkDirtyRect(x - 6, z - 6, x + 6, z + 6);
        }
        const std::size_t had = made;
        const bool read = i % 6 == 0 || i % 40 == 1;
        frame(read);
        if (!stroke && made > had) { ++steps; most_made = std::max(most_made, made - had); few = few && made - had <= TerrainMeshes::kMany; }
        if (!read) continue;
        ++looks;
        ok_a = ok_a && right(seen_a);
        ok_b = ok_b && right(seen_b);
    }
    check(ok_a && ok_b, "on a flight with brush strokes the card has the ground as it is, every time it was looked at (" + std::to_string(looks) + " times)");
    check(few && steps > 5, "new pieces come a few in a frame (" + std::to_string(most_made) + " at most, in " + std::to_string(steps) + " frames)");
    for (int i = 0; i < 40; ++i) frame(i == 39);
    check(meshes.counts().missing == 0 && right(seen_a), "once the eye stands still nothing is missing after a moment");
    check(made - destroyed == meshes.counts().drawn, "and only what is drawn is on the card (" + std::to_string(meshes.counts().drawn) + " pieces; " + std::to_string(made) + " were made on the way)");

    // A jump. Many are missing at once, and the ones from before are drawn until it is their turn.
    eye = glm::vec3(-900.0f, 20.0f, -900.0f);
    for (int i = 0; i < 40; ++i) frame(false);
    eye = glm::vec3(900.0f, 20.0f, 900.0f);
    const std::size_t before_jump = made;
    frame(true);
    const std::size_t still = meshes.counts().missing;
    check(made > before_jump && made - before_jump <= TerrainMeshes::kMany && still > 0 && right(seen_a),
          "after a jump the first " + std::to_string(made - before_jump) + " pieces come at once, and " + std::to_string(still) + " more bit by bit");

    // Dig.
    const bool sides = std::none_of(meshes.of(large->GetId()).begin(), meshes.of(large->GetId()).end(), [](const Mesh* m) { return m->is_double_sided(); });
    for (int z = 500; z < 520; ++z) for (int x = 500; x < 520; ++x) a->SetHole(x, z, true);
    a->MarkDirtyRect(500, 500, 520, 520);
    eye = glm::vec3(0.0f, 30.0f, 0.0f);
    for (int i = 0; i < 30; ++i) frame(i == 29);
    check(std::abs(seen_a.covered - (1.0 - 400.0 / (1024.0 * 1024.0))) < 1e-5 && seen_a.off < 2e-3, "a hole is one on the card too (" + say(seen_a) + ")");
    check(sides && std::all_of(meshes.of(large->GetId()).begin(), meshes.of(large->GetId()).end(), [](const Mesh* m) { return m->is_double_sided(); }),
          "and from then on the ground has an underside, everywhere");

    // Another size and another height, and in the same frame a stroke, which is a small part of the change.
    a->SetHeightScale(0.5f);
    a->SetHeightAt(300, 300, a->HeightAt(300, 300) + 1.0f);
    a->MarkDirtyRect(300, 300, 300, 300);
    frame(true);
    check(right(seen_b) && seen_a.off < 2e-3, "another height scale is there in the same frame");
    schizo::scene::refit_terrain(*b, 100, 500.0f);
    frame(true);
    check(right(seen_b), "and another number of cells and size too (" + say(seen_b) + ")");

    // Off, on, gone.
    small->SetActive(false);
    frame(false);
    check(meshes.counts().terrains == 1, "a terrain that is switched off is not drawn");
    small->SetActive(true);
    const std::size_t had = made;
    frame(true);
    check(made == had && right(seen_b), "switched on again it is there at once, and nothing has to be made");
    const std::uint32_t id = small->GetId();
    scene->RemoveEntity(small);
    for (int i = 0; i < 12; ++i) frame(false);
    check(meshes.of(id).empty() && made - destroyed == meshes.counts().drawn, "a deleted one leaves the card after a few frames");

    vkDeviceWaitIdle(card.device.get_device());
    meshes.clear();
    check(made == destroyed, "and at the end there is nothing left (" + std::to_string(made) + " made, " + std::to_string(destroyed) + " destroyed)");
    Mesh::set_destroy_listener(nullptr, nullptr);
}

void the_paint(Card& card) {
    std::printf("\nThe paint:\n");
    VkDevice vk = card.device.get_device();
    const VkDescriptorSetLayout of_grounds = TerrainMaterial::create_descriptor_set_layout(vk), of_materials = Material::create_descriptor_set_layout(vk);
    {
        const auto grounds = TerrainMaterial::create_pool(card.device, of_grounds), plain = Material::create_pool(card.device, of_materials);
        TextureManager textures(&card.device);
        schizo::editor::MaterialAssetCache files;
        TerrainMaterials materials;
        const TerrainMaterials::With with{card.device, grounds.get(), plain.get(), textures, files};

        const auto first = std::make_shared<schizo::scene::Scene>();
        const auto ground = first->CreateEntity("Ground");
        const auto t = ground->AddComponent<TerrainComponent>(64, 512.0f);
        t->ResizeSplat(512);
        const std::uint32_t id = ground->GetId();

        bool same = false;
        std::size_t sent = 0;
        const auto frame = [&](schizo::scene::Scene& scene, const TerrainComponent& shown) {
            card([&](VkCommandBuffer cmd) {
                materials.frame(scene, with, cmd);
                sent = materials.sent();
                std::vector<From> out;
                for (const Texture* p : materials.paint(id))
                    if (p) out.push_back({VK_NULL_HANDLE, p->image(), p->width(), VkDeviceSize{4} * p->width() * p->height()});
                return out;
            }, true, [&](const std::uint8_t* at) {
                const auto low = shown.SplatRGBA(0), high = shown.SplatRGBA(4);
                const auto pictures = materials.paint(id);
                same = pictures[0] && pictures[1] && static_cast<int>(pictures[0]->width()) == shown.SplatResolution() &&
                       std::memcmp(at, low.data(), low.size()) == 0 && std::memcmp(at + low.size(), high.data(), high.size()) == 0;
            });
        };
        frame(*first, *t);
        check(same && sent == 512u * 512u * 8u, "the first frame sends all of it (" + std::to_string(sent) + " bytes)");
        check(materials.of(id).ground && materials.of(id).plain, "and the ground has its two materials");
        frame(*first, *t);
        check(same && sent == 0, "a second one sends nothing");

        bool always = true;
        std::size_t most = 0;
        for (int i = 0; i < 90; ++i) {
            // Over the edges as well, with every layer, and sometimes at two places in one frame.
            for (int k = 0; k <= i % 3; ++k)
                t->PaintSplatLocal(270.0f * std::sin(static_cast<float>(i * 7 + k * 50)), 270.0f * std::cos(static_cast<float>(i * 5 + k * 31)), 12.0f, (i + k) % 8, 0.6f, 0.5f);
            frame(*first, *t);
            always = always && same;
            if (i % 3 == 0) most = std::max(most, sent);
        }
        check(always, "after each of 90 strokes the card has the paint as it is");
        check(most > 0 && most <= 27u * 27u * 8u, "and a stroke sends what it has touched (" + std::to_string(most) + " bytes at most)");

        const auto before = materials.of(id);
        t->SetTiling(3, 40.0f);
        t->SetLayerRoughness(2, 0.3f);
        frame(*first, *t);
        check(same && sent == 0 && materials.of(id).ground == before.ground && before.ground->params().tiling[0].w == 40.0f && before.ground->params().mrno[2].y == 0.3f,
              "another tiling or roughness is a number, and nothing is sent or made for it");
        t->SetLayerPath(1, "no/such/picture.png");
        frame(*first, *t);
        check(same && sent == 0 && materials.of(id).ground && materials.of(id).ground != before.ground && materials.of(id).plain == before.plain,
              "another texture makes another set, and no paint is sent for it");
        t->ResizeSplat(256);
        t->PaintSplatLocal(0.0f, 0.0f, 100.0f, 5, 1.0f, 0.2f);
        frame(*first, *t);
        check(same && sent == 256u * 256u * 8u, "paint of another size is sent as a whole");
        ground->SetActive(false);
        t->PaintSplatLocal(50.0f, 0.0f, 20.0f, 6, 1.0f, 0.2f);
        frame(*first, *t);
        check(!same && sent == 0, "nothing is sent for a terrain that is switched off");
        ground->SetActive(true);
        frame(*first, *t);
        check(same && sent > 0 && sent < 256u * 256u * 2u, "it is once it is there again");

        // The object gets another terrain, with as many changes behind it.
        ground->RemoveComponent(t);
        const auto o = ground->AddComponent<TerrainComponent>(64, 512.0f);
        o->ResizeSplat(256);
        o->PaintSplatLocal(0.0f, 0.0f, 60.0f, 2, 1.0f, 0.2f);
        while (o->SplatVersion() < t->SplatVersion()) o->PaintSplatLocal(10.0f, 5.0f, 9.0f, 4, 0.2f, 0.2f);
        int x0, z0, x1, z1;
        o->ConsumeSplatRect(x0, z0, x1, z1);
        check(ground->GetId() == id && o->SplatVersion() == t->SplatVersion() && o->SplatResolution() == t->SplatResolution(), "(another terrain in its place has the same number, version and size)");
        frame(*first, *o);
        check(same, "it shows its own paint, not that of the one before");
        for (int i = 0; i < 12; ++i) frame(*first, *o);
        vkDeviceWaitIdle(vk);
        materials.clear();
    }
    vkDestroyDescriptorSetLayout(vk, of_grounds, nullptr);
    vkDestroyDescriptorSetLayout(vk, of_materials, nullptr);
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== terraingpu_check ===\n\n");
    Card card;
    RenderConfig cfg{};
    cfg.window_width = 64; cfg.window_height = 64;
    cfg.enable_validation = true;
    cfg.app_name = "terraingpu_check";
    try { card.device.initialize(cfg); }
    catch (const std::exception& e) {
        std::printf("SKIP terraingpu_check: no Vulkan device (%s)\n", e.what());
        return 0;
    }
    const std::uint32_t before = VulkanDevice::validation_message_count();
    gws::jobs::JobSystem::instance().init();
    card.open();
    the_shape(card);
    the_paint(card);
    card.close();

    const std::uint32_t said = VulkanDevice::validation_message_count() - before;
    if (card.device.validation_enabled()) check(said == 0, "the validation layers had nothing to say (" + std::to_string(said) + " messages)");
    else std::printf("  NOTE validation layers not installed: what they would say is not checked\n");
    card.device.shutdown();
    gws::jobs::JobSystem::instance().shutdown();
    std::printf("\n%d passed, %d failed\n%s terraingpu_check\n", g_pass, g_fail, g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
