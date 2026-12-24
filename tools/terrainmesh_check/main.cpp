// ============================================================================
// terrainmesh_check -- the ground of the terrains on a real graphics card
// (editor/terrain_meshes.h).
//
// Flies over two terrains, sculpts and digs, switches one of them off and takes
// it away, with two frames at a time as in the editor. Every frame the card
// copies all it is to draw, and that is read: each point has the height the
// ground has now, and the pieces cover the ground once. The validation layers
// must have nothing to say, above all not that a mesh was destroyed too early.
// ============================================================================
#include "terrain_meshes.h"

#include "jobs/job_system.h"
#include "scene.h"
#include "terrain_component.h"
#include "vk_mem_alloc.h"
#include "vulkan/vulkan_device.h"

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

// What the card has copied of one mesh, in memory this program can read.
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
    // One frame: `make(cmd)` says what is drawn, and the card copies all of it. The copies of the frame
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
        const std::vector<const Mesh*> drawn = make(cmd[i]);
        VkDeviceSize all = 0;
        for (const Mesh* m : drawn) all += m->vertex_count() * sizeof(SceneVertex) + m->index_count() * sizeof(std::uint32_t);
        need(copied[i], std::max<VkDeviceSize>(all, 16));
        VkDeviceSize at = 0;
        for (const Mesh* m : drawn)
            for (const auto& [from, size] : {std::pair<VkBuffer, VkDeviceSize>{m->get_vertex_buffer(), m->vertex_count() * sizeof(SceneVertex)},
                                             std::pair<VkBuffer, VkDeviceSize>{m->get_index_buffer(), m->index_count() * sizeof(std::uint32_t)}}) {
                const VkBufferCopy region{0, at, size};
                vkCmdCopyBuffer(cmd[i], from, copied[i].buffer, 1, &region);
                at += size;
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
        look(drawn, copied[i].at);
    }
};

// What the card has of one terrain against the ground: how far the worst point is off it, and which part of
// it the triangles cover. A skirt stands, so it covers nothing, and its foot is no point of the ground.
struct Seen { double off = 0.0, covered = 0.0; std::size_t triangles = 0; };
Seen look_at(const TerrainComponent& t, const std::vector<const Mesh*>& meshes, const std::uint8_t*& at) {
    Seen s;
    const float half = t.GetSize() * 0.5f, cell = t.CellSize();
    for (const Mesh* m : meshes) {
        const auto* v = reinterpret_cast<const SceneVertex*>(at);
        at += m->vertex_count() * sizeof(SceneVertex);
        const auto* idx = reinterpret_cast<const std::uint32_t*>(at);
        at += m->index_count() * sizeof(std::uint32_t);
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

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== terrainmesh_check ===\n\n");
    Card card;
    RenderConfig cfg{};
    cfg.window_width = 64; cfg.window_height = 64;
    cfg.enable_validation = true;
    cfg.app_name = "terrainmesh_check";
    try { card.device.initialize(cfg); }
    catch (const std::exception& e) {
        std::printf("SKIP terrainmesh_check: no Vulkan device (%s)\n", e.what());
        return 0;
    }
    const std::uint32_t before = VulkanDevice::validation_message_count();
    gws::jobs::JobSystem::instance().init();
    static std::size_t destroyed = 0;
    Mesh::set_destroy_listener([](void*, const Mesh*) { ++destroyed; }, nullptr);
    card.open();
    {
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
                return all;
            }, read, [&](const std::vector<const Mesh*>& drawn, const std::uint8_t* at) {
                const std::size_t of_a = meshes.of(large->GetId()).size();
                seen_a = look_at(*a, {drawn.begin(), drawn.begin() + static_cast<std::ptrdiff_t>(of_a)}, at);
                seen_b = look_at(*b, {drawn.begin() + static_cast<std::ptrdiff_t>(of_a), drawn.end()}, at);
            });
        };
        const auto right = [&](const Seen& s) { return s.off < 2e-3 && std::abs(s.covered - 1.0) < 1e-4; };
        const auto say = [](const Seen& s) { return std::to_string(s.triangles) + " triangles, " + std::to_string(s.off) + " m off at most, " + std::to_string(s.covered * 100.0) + " % covered"; };

        frame(true);
        check(right(seen_a) && right(seen_b), "the first frame shows all of the ground (" + say(seen_a) + "; " + say(seen_b) + ")");
        check(meshes.counts().missing == 0 && meshes.counts().terrains == 2 && meshes.counts().drawn == made, "and nothing is missing (" + std::to_string(made) + " pieces)");
        frame(false);
        check(meshes.counts().made == 0, "a second look from the same place makes nothing");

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
        b->Refit(100, 500.0f);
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
    }
    card.close();
    Mesh::set_destroy_listener(nullptr, nullptr);

    const std::uint32_t said = VulkanDevice::validation_message_count() - before;
    if (card.device.validation_enabled()) check(said == 0, "the validation layers had nothing to say (" + std::to_string(said) + " messages)");
    else std::printf("  NOTE validation layers not installed: what they would say is not checked\n");
    card.device.shutdown();
    gws::jobs::JobSystem::instance().shutdown();
    std::printf("\n%d passed, %d failed\n%s terrainmesh_check\n", g_pass, g_fail, g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
