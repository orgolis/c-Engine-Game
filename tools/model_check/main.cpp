// ====================
// model_check — headless custom-model load + culling verification
// ====================
//
// Reproduces the editor's model path end-to-end without a window:
//   1. Loads each given model file through the editor's OWN AssetMeshCache
//      (the one the draw list is made with), reporting meshes / draw items /
//      materials / bounding boxes — a null here is exactly the "model falls
//      back to a cube" bug.
//   2. Runs the NEW cull_draw_items_frustum (sphere fast-path + compaction)
//      over each model's draw list from a typical editor camera and reports
//      kept/culled — a full cull of an on-screen model = false-cull bug.
//   3. Loads the plate of modelimport_check in every format (OBJ, glTF, FBX,
//      USD, USDZ), on this thread and on a worker as the editor does: its size,
//      its picture on the graphics card, and that it follows its file. A Mesh
//      collider of the same file has the same shape, and a file that is cut
//      off is refused by both.
//   4. Builds the ray-traced scene of a model with several materials: one thing
//      for the rays, and a record with its own colour and triangles for each part.
//      Then the memory of it: only what rays can reach is in it, each structure is copied to
//      its real size and rays still hit the same, one goes with its mesh, one that is not used
//      goes after a while, and without a user of rays all of it goes. And the graphics memory
//      by what it is for adds up to all of it. The large pictures of caustics, water, fog
//      and glass are there only while a scene has any.
//   5. Makes room for more materials than any fixed number.
//   6. Makes the small depth picture the hidden test reads, from pictures of odd sizes:
//      a gap of one pixel is in the part of it that covers that pixel.
//   7. Draws a sheet from behind: nothing of it is there, and with two sides it is, with
//      its normal turned to the eye. The same alone and many at once, and mirrored.
//
//   model_check [model files...]        (default: scans assets/models)

#include "vulkan/vulkan_water_pass.h"   // before what brings in windows.h, which has another "near"
#include "scene_render_bridge.h"   // AssetMeshCache + build path (editor header)
#include "asset_path_util.h"       // utf8_path
#include "graph_preview.h"         // the material graph on one object
#include "collider_mesh.h"         // the triangles a Mesh collider takes from a file
#include "mesh_tangents.h"
#include "vulkan/vulkan_device.h"
#include "vulkan/vulkan_rt_scene.h"
#include "vulkan/vulkan_scene_material.h"
#include "vulkan/culling.h"
#include "vulkan/camera_depth.h"
#include "vulkan/vulkan_g_buffer.h"
#include "vulkan/vulkan_hzb_culler.h"
#include "vulkan/vulkan_caustics_pass.h"
#include "vulkan/vulkan_froxel_fog_pass.h"
#include "vulkan/vulkan_lighting_pass.h"
#include "vulkan/vulkan_transparent_pass.h"
#include "vulkan/target_formats.h"
#include "vulkan/two_sided.h"
#include "profiler/gpumem.h"
#include "profiler/live_switches.h"
#include "vk_mem_alloc.h"
#include "asset_pipeline/model_import.h"
#include "jobs/job_system.h"
#include "../modelimport_check/test_models.h"   // the plate in every format
#include "ray_hits_spirv.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/packing.hpp>

using namespace gws::renderer::gpu;
namespace fs = std::filesystem;

/// How many triangles a Mesh collider made of this file has.
static size_t collider_tris(const std::string& path) {
    std::vector<glm::vec3> corners;
    return schizo::editor::collider_triangles(path, corners) ? corners.size() / 3 : 0;
}

/// The box around everything a model draws, where it draws it.
static AABB drawn_box(const Scene& s) {
    AABB all{glm::vec3(1e30f), glm::vec3(-1e30f)};
    for (const DrawItem& d : s.draw_items) {
        const AABB& b = d.mesh->bounding_box();
        for (int i = 0; i < 8; ++i) {
            const glm::vec3 corner(i & 1 ? b.max.x : b.min.x, i & 2 ? b.max.y : b.min.y, i & 4 ? b.max.z : b.min.z);
            const glm::vec3 at = glm::vec3(d.model * glm::vec4(corner, 1.0f));
            all.min = glm::min(all.min, at);
            all.max = glm::max(all.max, at);
        }
    }
    return all;
}

/// Runs commands on the graphics card and waits for them.
template <class Record>
static void run_now(VulkanDevice& device, const Record& record) {
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool        = device.get_command_pool();
    ai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device.get_device(), &ai, &cmd);
    VkCommandBufferBeginInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    record(cmd);
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers    = &cmd;
    vkQueueSubmit(device.get_graphics_queue(), 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(device.get_graphics_queue());
    vkFreeCommandBuffers(device.get_device(), device.get_command_pool(), 1, &cmd);
}

/// The first `size` bytes of a buffer on the graphics card.
static std::vector<uint8_t> read_back(VulkanDevice& device, VkBuffer from, VkDeviceSize size) {
    std::vector<uint8_t> out(static_cast<size_t>(size));
    VkDevice vk = device.get_device();
    VkBufferCreateInfo bi{};
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size  = size;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    vkCreateBuffer(vk, &bi, nullptr, &buffer);
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(vk, buffer, &req);
    VkMemoryAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = device.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkDeviceMemory memory = VK_NULL_HANDLE;
    vkAllocateMemory(vk, &ai, nullptr, &memory);
    vkBindBufferMemory(vk, buffer, memory, 0);
    run_now(device, [&](VkCommandBuffer cmd) {
        VkBufferCopy region{};
        region.size = size;
        vkCmdCopyBuffer(cmd, from, buffer, 1, &region);
    });
    void* at = nullptr;
    if (vkMapMemory(vk, memory, 0, size, 0, &at) == VK_SUCCESS) std::memcpy(out.data(), at, out.size());
    vkFreeMemory(vk, memory, nullptr);
    vkDestroyBuffer(vk, buffer, nullptr);
    return out;
}

/// The memory by what it is for (profiler/gpumem.h): nothing is counted twice, and nothing is missing.
static int check_memory(VulkanDevice& device, const char* when) {
    gws::gpumem::end_frame();
    const gws::gpumem::FrameGpu g = gws::gpumem::last_frame();
    int64_t all = g.unused.bytes();
    for (const auto& k : g.kinds) all += k.bytes();
    VmaTotalStatistics vma{};
    vmaCalculateStatistics(device.allocator(), &vma);
    const int64_t unused = static_cast<int64_t>(vma.total.statistics.blockBytes - vma.total.statistics.allocationBytes);
    const bool ok = all == g.live_bytes && g.unused.bytes() == unused && g.live_bytes > 0;
    std::printf("[%s] the graphics memory by what it is for, %s, is all of it: %s\n", ok ? "OK  " : "FAIL", when, gws::gpumem::kinds_report().c_str());
    if (!ok) std::printf("       sum %lld, live %lld; unused in VMA's blocks %lld, VMA says %lld\n", (long long)all, (long long)g.live_bytes,
                         (long long)g.unused.bytes(), (long long)unused);
    return ok ? 0 : 1;
}

/// Vulkan in software (Mesa's lavapipe, which CI has): all of its memory is the CPU's, and a
/// structure for rays does not get smaller when it is copied to its real size.
static bool in_software(VulkanDevice& device) {
    VkPhysicalDeviceProperties p{};
    vkGetPhysicalDeviceProperties(device.get_physical_device(), &p);
    return p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
}

/// The large pictures of caustics, water, fog and glass exist only while a scene has any of it.
static int check_targets(VulkanDevice& device, VkDescriptorSetLayout layout) {
    int failures = 0;
    constexpr double MB = 1024.0 * 1024.0;
    GBufferConfig config{};
    config.width = 1920;
    config.height = 1080;
    config.material_set_layout = layout;
    const auto picture = VulkanGBuffer::create(&device, config);
    const auto light = picture ? VulkanLightingPass::create(&device, LightingConfig{}, picture.get()) : nullptr;
    if (!light) { std::printf("[FAIL] a picture to draw into\n"); return 1; }
    const VkImageView hdr = light->get_output_view(), depth = picture->get_depth_view();
    constexpr VkFormat kHdr = kLitFormat;
    const auto targets = [software = in_software(device)]() -> int64_t {
        gws::gpumem::end_frame();
        if (software) return gws::gpumem::last_frame().live_bytes;
        return gws::gpumem::last_frame().kinds[size_t(gws::gpumem::Kind::Targets)].bytes();
    };
    // `room` is what the editor calls once a frame, told whether the scene has any of it.
    const auto check = [&](const char* what, double at_least, const std::function<void(bool)>& room, uint32_t frames = 1200) {
        using clock = std::chrono::steady_clock;
        const auto ms = [](clock::time_point from) { return std::chrono::duration<double, std::milli>(clock::now() - from).count(); };
        const int64_t none = targets();
        room(false);
        const bool stays = targets() == none;
        auto from = clock::now();
        room(true);
        const double made = ms(from);
        const int64_t with = targets();
        for (uint32_t i = 1; i < frames; ++i) room(false);
        const bool waits = targets() == with;
        from = clock::now();
        room(false);
        const double let_go = ms(from);
        const bool gone = targets() == none;
        room(true);
        const bool again = targets() == with;
        const double size = double(with - none) / MB;
        const bool ok = stays && waits && gone && again && size > at_least;
        std::printf("[%s] %s: %.1f MB, there only while the scene has any and for a while after (made in %.1f ms, let go in %.1f)\n", ok ? "OK  " : "FAIL", what, size, made, let_go);
        failures += ok ? 0 : 1;
    };
    const auto caustics = VulkanCausticsPass::create(&device, 2048, layout);
    if (caustics) {
        caustics->set_screen(depth, config.width, config.height);
        check("caustics", 140.0, [&](bool any) { caustics->make_room(any); }, VulkanCausticsPass::kUnusedFrames);
    } else ++failures;
    const auto water = caustics ? VulkanWaterPass::create(&device, picture.get(), hdr, kHdr, hdr, caustics->sampler(), config.width, config.height) : nullptr;
    if (water)   // it knows by itself whether there is water: the switch stands for some
        check("water", 14.0, [&](bool any) { gws::live::set(gws::live::KeepTargets, any); water->make_room(); });
    else ++failures;
    gws::live::set(gws::live::KeepTargets, false);
    const auto fog = caustics ? VulkanFroxelFogPass::create(&device, picture.get(), hdr, kHdr, depth, caustics->sampler(), light->get_light_buffer(),
                                                            config.width, config.height) : nullptr;
    if (fog) check("fog", 20.0, [&](bool any) { fog->make_room(any); });
    else ++failures;
    const auto glass = VulkanTransparentPass::create(&device, hdr, kHdr, depth, VK_FORMAT_D32_SFLOAT, config.width, config.height, layout);
    if (glass) check("glass", 50.0, [&](bool any) { glass->make_room(any); });
    else ++failures;
    return failures + check_memory(device, "with those pictures");
}

/// What rays meet of a model with several materials. Each part used to be the whole model
/// for them, once more for every material: a reflection had wrong colours, and glass was solid.
static int check_rays(VulkanDevice& device, MaterialPool* pool) {
    const auto rays = VulkanRtScene::create(&device);
    if (!rays) {
        std::printf("[--  ] this graphics card has no ray tracing: what rays meet is not checked\n");
        return 0;
    }
    // Three faces: a red one, one of glass, a green one of two triangles.
    std::vector<SceneVertex> points(12);
    for (size_t i = 0; i < points.size(); ++i) points[i].position = {float(i / 4), float(i % 4 / 2), float(i % 2)};
    const std::vector<uint32_t> corners = {0, 1, 2, 4, 5, 6, 8, 9, 10, 9, 10, 11};
    std::vector<Submesh> parts(3);
    for (uint32_t p = 0; p < 3; ++p) {
        parts[p].material_index = p;
        parts[p].lods.push_back({p * 3, p == 2 ? 6u : 3u, 0.0f});
    }
    const auto mesh = Mesh::create(&device, points, corners, parts);
    MaterialUniforms colour[2];
    colour[0].base_color_factor = {1, 0, 0, 1};
    colour[1].base_color_factor = {0, 1, 0, 1};
    std::unique_ptr<Material> material[2];
    for (int i = 0; i < 2; ++i) material[i] = Material::create(pool, colour[i], nullptr, nullptr, nullptr, nullptr, nullptr);

    // The model twice, without its glass, and once more its last part alone.
    std::vector<DrawItem> draws;
    for (const auto& [part, x] : {std::pair{0u, 0.0f}, {2u, 0.0f}, {0u, 5.0f}, {2u, 5.0f}, {2u, 10.0f}}) {
        DrawItem d{};
        d.mesh          = mesh.get();
        d.material      = material[part / 2].get();
        d.model         = glm::translate(glm::mat4(1.0f), glm::vec3(x, 0, 0));
        d.submesh_index = part;
        draws.push_back(d);
    }
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("[%s] %s\n", ok ? "OK  " : "FAIL", what);
        failures += ok ? 0 : 1;
    };
    const auto update = [&] { run_now(device, [&](VkCommandBuffer cmd) { rays->update(cmd, draws.data(), draws.size()); }); };
    struct Record { uint64_t points, corners; float colour[4], metallic, roughness; uint32_t corner_count, point_count; float glow[4]; };
    static_assert(sizeof(Record) == 64);
    const auto records = [&] {
        std::vector<Record> r(rays->get_record_count());
        if (!r.empty()) std::memcpy(r.data(), read_back(device, rays->get_instance_data_buffer(), r.size() * sizeof(Record)).data(), r.size() * sizeof(Record));
        return r;
    };
    update();
    check(rays->get_instance_count() == 3 && rays->get_record_count() == 5, "a model with two materials is one thing for the rays, with a record for each of its parts");
    std::vector<Record> r = records();
    if (r.size() == 5) {
        const auto is = [&](const Record& x, int green, uint32_t first) {
            return x.colour[0] == float(1 - green) && x.colour[1] == float(green) && x.corner_count == (green ? 6u : 3u) && x.point_count == 12 &&
                   x.points == r[0].points && x.corners == r[0].corners + first * sizeof(uint16_t);   // few vertices: indices of two bytes
        };
        check(is(r[0], 0, 0) && is(r[1], 1, 6) && is(r[2], 0, 0) && is(r[3], 1, 6) && is(r[4], 1, 6), "each record has its part's colour and its part's triangles");
    }
    update();
    check(rays->last_update_skipped(), "nothing is done again when nothing has changed");
    draws[1].material = material[0].get();
    update();
    r = records();
    check(!rays->last_update_skipped() && r.size() == 5 && r[1].colour[0] == 1.0f && r[1].colour[1] == 0.0f && r[3].colour[1] == 1.0f, "a part with another material has another colour, and no other part has");

    // The corners' colours lie behind the vertices, where the rays look for them.
    std::vector<schizo::assets::VertexColor> colors(points.size());
    for (size_t i = 0; i < colors.size(); ++i) colors[i] = {uint16_t(i * 5000), uint16_t(65535 - i * 5000), uint16_t(i), 65535};
    const auto colored = Mesh::create(&device, points, corners, parts, 0, nullptr, true, colors);
    const auto behind = [&](const Mesh& m, size_t count) {
        const auto all = read_back(device, m.get_vertex_buffer(), sizeof(CardVertex) * points.size() + count * 8);
        std::vector<schizo::assets::VertexColor> c(count);
        std::memcpy(c.data(), all.data() + sizeof(CardVertex) * points.size(), count * 8);
        return c;
    };
    check(behind(*colored, colors.size()) == colors && behind(*mesh, 1)[0] == schizo::assets::kWhiteCorner, "the colours lie behind the vertices, and one white where there are none");
    for (auto& d : draws) d.mesh = colored.get();
    draws[0].mesh = mesh.get();
    draws[1].mesh = mesh.get();
    update();
    r = records();
    check(r.size() == 5 && r[0].glow[3] == 4.0f && r[2].glow[3] == 5.0f && r[4].glow[3] == 5.0f, "a ray knows which of the two has colours");

    // Two sides: beside the colours in the same number.
    colour[1].sheen.w = 1.0f;
    const auto both = Material::create(pool, colour[1], nullptr, nullptr, nullptr, nullptr, nullptr);
    draws[0].material = both.get();
    draws[4].material = both.get();
    update();
    r = records();
    check(r.size() == 5 && r[0].glow[3] == 6.0f && r[1].glow[3] == 4.0f && r[4].glow[3] == 7.0f, "and which has two sides");
    return failures;
}

/// 64 x 64 rays down on the ray-traced scene: what each met, and how far away.
class RayHits {
public:
    explicit RayHits(VulkanDevice& device) : device_(device) {
        VkDevice vk = device.get_device();
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size  = kBytes;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VmaAllocationCreateInfo ai{};
        ai.usage = VMA_MEMORY_USAGE_AUTO;
        vmaCreateBuffer(device.allocator(), &bi, &ai, &hits_, &memory_, nullptr);
        VkDescriptorSetLayoutBinding b[2]{};
        b[0] = {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        b[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 2;
        li.pBindings    = b;
        vkCreateDescriptorSetLayout(vk, &li, nullptr, &set_layout_);
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1;
        pl.pSetLayouts    = &set_layout_;
        vkCreatePipelineLayout(vk, &pl, nullptr, &layout_);
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = sizeof(kRayHits);
        mi.pCode    = kRayHits;
        VkShaderModule shader = VK_NULL_HANDLE;
        vkCreateShaderModule(vk, &mi, nullptr, &shader);
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage        = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, shader, "main", nullptr};
        ci.layout       = layout_;
        vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline_);
        vkDestroyShaderModule(vk, shader, nullptr);
        const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets       = 1;
        pi.poolSizeCount = 2;
        pi.pPoolSizes    = sizes;
        vkCreateDescriptorPool(vk, &pi, nullptr, &pool_);
        VkDescriptorSetAllocateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        si.descriptorPool     = pool_;
        si.descriptorSetCount = 1;
        si.pSetLayouts        = &set_layout_;
        vkAllocateDescriptorSets(vk, &si, &set_);
    }
    ~RayHits() {
        VkDevice vk = device_.get_device();
        vkDestroyDescriptorPool(vk, pool_, nullptr);
        vkDestroyPipeline(vk, pipeline_, nullptr);
        vkDestroyPipelineLayout(vk, layout_, nullptr);
        vkDestroyDescriptorSetLayout(vk, set_layout_, nullptr);
        vmaDestroyBuffer(device_.allocator(), hits_, memory_);
    }
    struct Hit { uint32_t record; float away; };
    std::vector<Hit> trace(VkAccelerationStructureKHR scene) {
        VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        as.accelerationStructureCount = 1;
        as.pAccelerationStructures    = &scene;
        const VkDescriptorBufferInfo out{hits_, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            w[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w[i].dstSet          = set_;
            w[i].dstBinding      = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType  = i == 0 ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        }
        w[0].pNext       = &as;
        w[1].pBufferInfo = &out;
        vkUpdateDescriptorSets(device_.get_device(), 2, w, 0, nullptr);
        run_now(device_, [&](VkCommandBuffer cmd) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set_, 0, nullptr);
            vkCmdDispatch(cmd, 64, 1, 1);
        });
        const auto bytes = read_back(device_, hits_, kBytes);
        std::vector<Hit> hits(64 * 64);
        std::memcpy(hits.data(), bytes.data(), bytes.size());
        return hits;
    }
private:
    static constexpr VkDeviceSize kBytes = 64 * 64 * 8;
    VulkanDevice&         device_;
    VkBuffer              hits_       = VK_NULL_HANDLE;
    VmaAllocation         memory_     = nullptr;
    VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE;
    VkPipelineLayout      layout_     = VK_NULL_HANDLE;
    VkPipeline            pipeline_   = VK_NULL_HANDLE;
    VkDescriptorPool      pool_       = VK_NULL_HANDLE;
    VkDescriptorSet       set_        = VK_NULL_HANDLE;
};

/// Hilly ground of n x n squares, `size` metres wide round the origin, in two halves.
static std::unique_ptr<Mesh> hilly_ground(VulkanDevice& device, uint32_t n, float size) {
    std::vector<SceneVertex> points(size_t(n + 1) * (n + 1));
    for (uint32_t z = 0; z <= n; ++z)
        for (uint32_t x = 0; x <= n; ++x) {
            const float px = (float(x) / float(n) - 0.5f) * size, pz = (float(z) / float(n) - 0.5f) * size;
            points[size_t(z) * (n + 1) + x].position = {px, 3.0f * std::sin(px * 0.3f) * std::cos(pz * 0.2f), pz};
        }
    std::vector<uint32_t> corners;
    corners.reserve(size_t(n) * n * 6);
    for (uint32_t z = 0; z < n; ++z)
        for (uint32_t x = 0; x < n; ++x) {
            const uint32_t a = z * (n + 1) + x, b = a + n + 1;
            corners.insert(corners.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    const uint32_t half = n / 2 * n * 6;
    std::vector<Submesh> parts(2);
    parts[0].lods.push_back({0, half, 0.0f});
    parts[1].material_index = 1;
    parts[1].lods.push_back({half, uint32_t(corners.size()) - half, 0.0f});
    return Mesh::create(&device, points, corners, parts, 0, nullptr, false);
}

/// The memory of the ray-traced scene: no more than the rays need, and none without them.
static int check_ray_memory(VulkanDevice& device) {
    auto rays = VulkanRtScene::create(&device);
    if (!rays) return 0;
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("[%s] %s\n", ok ? "OK  " : "FAIL", what);
        failures += ok ? 0 : 1;
    };
    constexpr double MB = 1024.0 * 1024.0;
    RayHits hits(device);
    auto ground = hilly_ground(device, 200, 60.0f);
    auto thing = hilly_ground(device, 60, 10.0f);
    std::vector<DrawItem> draws;
    const auto put = [&](const Mesh* mesh, glm::vec3 at) {
        for (uint32_t part = 0; part < 2; ++part) {
            DrawItem d{};
            d.mesh = mesh;
            d.model = glm::translate(glm::mat4(1.0f), at);
            d.submesh_index = part;
            draws.push_back(d);
        }
    };
    put(ground.get(), {0, 0, 0});
    put(thing.get(), {5, 12, 5});
    put(thing.get(), {0, 600, 0});       // towards the sun
    put(thing.get(), {0, -600, 0});      // away from it
    put(ground.get(), {3000, 0, 0});     // out of reach
    // A shadow distance of 100 m, and the sun straight above.
    RtReach reach;
    reach.radius = 100.0f;
    reach.spread = 0.028f;
    const auto update = [&](const RtReach& r) { run_now(device, [&](VkCommandBuffer cmd) { rays->update(cmd, draws.data(), draws.size(), r); }); };
    const auto same = [](const std::vector<RayHits::Hit>& a, const std::vector<RayHits::Hit>& b) {
        size_t met = 0;
        for (size_t i = 0; i < a.size(); ++i) {
            if (a[i].record != b[i].record || std::fabs(a[i].away - b[i].away) > 1e-3f) return false;
            met += a[i].record != 0 ? 1 : 0;
        }
        return met > a.size() / 2 && met < a.size();
    };

    update(reach);
    check(rays->get_instance_count() == 3 && rays->get_record_count() == 6 && rays->settled(),
          "what rays towards the sun can meet is in the ray-traced scene, also high above, and nothing else");
    const bool software = in_software(device);
    const VulkanRtScene::Holds first = rays->holds();
    const auto before = hits.trace(rays->get_tlas_handle());
    constexpr size_t kOnGround = 64 * 10 + 10;
    check(before[kOnGround].record == 1 && before[64 * 60 + 10].record == 2 && before[64 * 36 + 36].record >= 3, "rays meet the ground's two parts and what stands on it");
    int updates = 0;
    while (rays->holds().at_first_size > 0 && updates++ < 20) update(reach);
    const VulkanRtScene::Holds small = rays->holds();
    const auto after = hits.trace(rays->get_tlas_handle());
    std::printf("       %u structures, %.2f MB as built, %.2f MB copied to their real size, after %d updates\n", first.structures,
                double(first.structure_bytes) / MB, double(small.structure_bytes) / MB, updates);
    check(first.at_first_size == 2 && small.at_first_size == 0 && (small.structure_bytes < first.structure_bytes || software), "each structure is copied to its real size, which is smaller");
    check(same(before, after), "and every ray meets the same at the same distance");
    update(reach);
    check(rays->last_update_skipped(), "after that nothing is done again");
    for (int i = 0; i < 8; ++i) update(reach);
    check(rays->holds().going == 0 && check_memory(device, "with the ray-traced scene") == 0, "the large ones are gone some frames later");

    reach.from.x = 5.0f;
    update(reach);
    check(rays->last_update_skipped(), "a few steps change nothing");
    reach.from.x = 3000.0f;
    update(reach);
    check(rays->get_instance_count() == 1 && rays->holds().structures == 2, "far away it is the other ground, and what is not in reach waits for a while");
    for (int i = 0; i < 700; ++i) update(reach);
    check(rays->holds().structures == 1, "after ten seconds it is let go");
    reach.from.x = 0.0f;
    update(reach);
    check(rays->get_instance_count() == 3 && same(before, hits.trace(rays->get_tlas_handle())), "and back there it is again, with the same hits");

    // A mesh goes, and another comes, perhaps to the same address.
    draws.erase(draws.begin() + 2, draws.begin() + 8);
    thing.reset();
    check(rays->holds().structures == 1 && rays->holds().going >= 1, "a structure leaves with its mesh, and waits for the frames that may still use it");
    thing = hilly_ground(device, 60, 10.0f);
    put(thing.get(), {5, 12, 5});
    update(reach);
    check(rays->get_instance_count() == 2 && rays->holds().structures == 2, "a new mesh gets its own");
    for (int i = 0; i < 12; ++i) update(reach);
    check(rays->holds().going == 0 && rays->holds().at_first_size == 0, "and what was replaced is gone");

    // A lamp: only what is near it.
    RtReach lamp;
    lamp.lamps.push_back({{3000, 5, 0}, 20.0f});
    for (int i = 0; i < 1300; ++i) update(lamp);   // the sun is given up first, then what only it reached
    check(rays->get_instance_count() == 1 && rays->holds().structures == 1, "with a lamp instead of the sun it is what stands round the lamp");
    const float at = rt_lamp_reach(5.0f, 1.0f, 0.45f, 0.75f);
    check(std::fabs(5.0f / (1.0f + 0.45f * at + 0.75f * at * at) - 1.0f / 2000.0f) < 1e-5f, "a lamp reaches as far as its light can be seen");

    for (int i = 0; i < 125; ++i) update({});
    const VulkanRtScene::Holds none = rays->holds();
    gws::gpumem::end_frame();
    const int64_t left = gws::gpumem::last_frame().kinds[size_t(gws::gpumem::Kind::RayTracing)].bytes() +
                         gws::gpumem::last_frame().kinds[size_t(gws::gpumem::Kind::RayScratch)].bytes();
    std::printf("       without a user of rays %.1f KB are left\n", double(left) / 1024.0);
    check(none.structures == 0 && none.going == 0 && left > 0 && left < 256 * 1024 && rays->get_tlas_handle() != VK_NULL_HANDLE,
          "when nothing traces rays only an empty scene is left");
    check(hits.trace(rays->get_tlas_handle())[kOnGround].record == 0, "which rays may still ask");
    update(reach);
    check(rays->get_instance_count() == 2 && hits.trace(rays->get_tlas_handle())[kOnGround].record != 0, "and with rays again it is all there at once");

    // The switch to compare: everything, as large as it was built, for as long as its mesh is there.
    gws::live::set(gws::live::RtAll, true);
    for (int i = 0; i < 20; ++i) update(i < 10 ? reach : RtReach{});
    check(rays->get_instance_count() == 3 && rays->holds().structures == 2 && (rays->holds().structure_bytes > small.structure_bytes * 3 / 2 || software),
          "GWS_RT_ALL: everything is in it, at its first size");
    std::printf("       %.2f MB with GWS_RT_ALL\n", double(rays->holds().structure_bytes) / MB);
    gws::live::set(gws::live::RtAll, false);

    // More than one frame should build: over several, the first of them at once.
    draws.clear();
    std::unique_ptr<Mesh> large[3];
    for (auto& m : large) { m = hilly_ground(device, 1000, 60.0f); put(m.get(), {0, 0, 0}); }
    update(RtReach::all());
    const uint32_t at_once = rays->get_instance_count();
    const bool more = !rays->settled();
    const VkDeviceSize bytes = rays->holds().structure_bytes / std::max(at_once, 1u);
    int frames = 1;
    while (!rays->settled() && frames < 10) { update(RtReach::all()); ++frames; }
    check(at_once >= 1 && at_once < 3 && more && rays->get_instance_count() == 3, "a large scene is built over a few frames");
    for (int i = 0; i < 12; ++i) update(RtReach::all());
    std::printf("       two million triangles: %.1f MB as built, %.1f MB at their real size (three of them in %d frames)\n", double(bytes) / MB,
                double(rays->holds().structure_bytes) / 3.0 / MB, frames);
    for (auto& m : large) m.reset();
    draws.clear();
    for (int i = 0; i < 12; ++i) update(RtReach::all());
    check(rays->holds().structures == 0 && rays->holds().going == 0, "and gone with its meshes");
    return failures;
}

/// A map with more materials than any fixed number: each has a place of its own, and what is
/// given back is used again.
static int check_pool(VulkanDevice& device, VkDescriptorSetLayout layout) {
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("[%s] %s\n", ok ? "OK  " : "FAIL", what);
        failures += ok ? 0 : 1;
    };
    constexpr uint32_t kMany = 5000;      // more than the 4,096 allocations many cards allow, one for each before
    const auto pool = Material::create_pool(device, layout);
    std::vector<MaterialPool::Place> places(kMany);
    for (auto& p : places) p = pool->take();
    std::set<VkDescriptorSet> sets;
    std::set<const void*> rooms;
    for (const auto& p : places) { sets.insert(p.set); rooms.insert(p.memory); }
    bool apart = sets.size() == kMany && rooms.size() == kMany && !sets.count(VK_NULL_HANDLE);
    for (auto a = rooms.begin(), b = a == rooms.end() ? a : std::next(a); apart && b != rooms.end(); ++a, ++b)
        apart = static_cast<const char*>(*b) - static_cast<const char*>(*a) >= static_cast<std::ptrdiff_t>(sizeof(MaterialUniforms));
    check(apart && pool->in_use() == kMany, "five thousand materials, a set and a room for each");

    const size_t blocks = pool->blocks();
    for (uint32_t i = 0; i < kMany; i += 2) pool->give_back(places[i]);
    std::set<VkDescriptorSet> kept;
    for (const auto& p : places) if (p) kept.insert(p.set);
    bool own = kept.size() == kMany / 2;
    for (uint32_t i = 0; i < kMany; i += 2) { places[i] = pool->take(); own = own && places[i] && !kept.count(places[i].set); }
    check(own && pool->blocks() == blocks && pool->in_use() == kMany, "places given back are used again, and nobody's twice");
    for (auto& p : places) pool->give_back(p);
    check(pool->in_use() == 0, "and none is left over");
    // What was drawn a moment ago may still be with the card: its place is the last to be given out again.
    auto first = pool->take();
    const VkDescriptorSet was = first.set;
    pool->give_back(first);
    bool late = true;
    for (int i = 0; i < 200; ++i) { auto p = pool->take(); late = late && p && p.set != was; pool->give_back(p); }
    check(late, "one given back is not the next to be given out");
    return failures;
}

static int check_plates(VulkanDevice& device, MaterialPool* pool) {
    int failures = 0;
    std::error_code ec;
    const fs::path dir = fs::temp_directory_path(ec) / "gws_model_check" / fs::path(std::u8string(u8"Папка с моделями"));
    fs::remove_all(dir, ec);
    TextureManager textures(&device);
    const auto is_there = [](const Scene* s, float depth) {      // one plate, and where it belongs
        if (!s || s->draw_items.size() != 1) return false;
        const AABB b = drawn_box(*s);
        return glm::length(b.min - glm::vec3(-0.5f, 0, 0)) < 1e-3f && glm::length(b.max - glm::vec3(0.5f, 2, depth)) < 1e-3f;
    };
    for (const bool worker : {false, true}) {
        std::vector<std::string> files = testmodels::write_plates(dir);
        for (std::string& more : testmodels::write_gltf_ways(dir)) files.push_back(std::move(more));
        gws::tasks::TaskRunner tasks;
        tasks.start(4);
        schizo::editor::AssetMeshCache cache;
        if (worker) cache.set_task_runner(&tasks);
        const auto load = [&](const std::string& file) {
            const Scene* s = cache.get_or_load(file, &device, pool, &textures);
            while (cache.loads_in_flight()) {
                tasks.poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return worker ? cache.get_or_load(file, &device, pool, &textures) : s;
        };
        for (const std::string& file : files) {
            const Scene* s = load(file);
            const bool picture = s && s->textures.size() == 1 && s->textures[0] && s->textures[0].get() != textures.white();
            const bool ok = is_there(s, 0.0f) && picture;
            std::printf("[%s] %s, read on %s: %s\n", ok ? "OK  " : "FAIL", file.substr(file.find_last_of('/') + 1).c_str(), worker ? "a worker" : "this thread",
                        !s ? "NOT READ (the editor would show a cube)" : !is_there(s, 0.0f) ? "THE WRONG SIZE OR PLACE" : !picture ? "WITHOUT ITS PICTURE" : "1 x 2 m with its picture");
            failures += ok ? 0 : 1;
        }
        // The same mesh on three nodes, one of them a mirror, and without a material: the
        // graphics card has it once, and once more for the mirror.
        const std::string three = testmodels::utf8_name(dir / "three.gltf");
        std::string text = testmodels::gltf({}, {.nodes = R"([{"children":[1,2,3]},{"mesh":0},{"mesh":0,"translation":[2,0,0]},{"mesh":0,"scale":[-1,1,1],"translation":[4,0,0]}])"});
        const std::string names_one = R"(,"material":0)";
        text.erase(text.find(names_one), names_one.size());
        testmodels::write(dir / "three.gltf", text);
        {
            const Scene* s = load(three);
            bool ok = s && s->meshes.size() == 2 && s->draw_items.size() == 3 && glm::length(drawn_box(*s).max - glm::vec3(4.5f, 2, 0)) < 1e-3f;
            for (size_t i = 0; ok && i < 3; ++i) ok = s->draw_items[i].material != nullptr && (s->draw_items[i].mesh == s->draw_items[0].mesh) == (i < 2);
            std::printf("[%s] three.gltf, read on %s: %s\n", ok ? "OK  " : "FAIL", worker ? "a worker" : "this thread",
                        ok ? "one mesh on two nodes, and turned round for the third, a mirror" : "NOT THREE PLATES OF TWO MESHES");
            failures += ok ? 0 : 1;
        }
        // Pictures of the relief and of the glow that are not there are none, not white ones:
        // those would tilt the whole surface, and make it glow.
        {
            text = testmodels::gltf({});
            for (const auto& [a, b] : {std::pair{R"("textures":[{"source":0}],"images":[)", R"("textures":[{"source":1},{"source":0}],"images":[{"uri":"not here.png"},)"},
                                       {R"("materials":[{)", R"("materials":[{"normalTexture":{"index":1},"emissiveTexture":{"index":1},"emissiveFactor":[1,1,1],)"}})
                text.replace(text.find(a), std::strlen(a), b);
            testmodels::write(dir / "lost.gltf", text);
            const Scene* s = load(testmodels::utf8_name(dir / "lost.gltf"));
            const bool ok = is_there(s, 0.0f) && s->textures.size() == 2 && s->textures[0] && !s->textures[1] && glm::vec3(s->materials[0]->params().emissive_factor) == glm::vec3(0.0f);
            std::printf("[%s] lost.gltf, read on %s: %s\n", ok ? "OK  " : "FAIL", worker ? "a worker" : "this thread",
                        ok ? "a picture that is not there is none" : "A PICTURE THAT IS NOT THERE IS TAKEN FOR ONE");
            failures += ok ? 0 : 1;
        }
        const std::vector<std::string> broken = testmodels::write_gltf_broken(dir);
        for (const std::string& file : broken) {
            const bool ok = load(file) == nullptr;
            std::printf("[%s] %s, read on %s: %s\n", ok ? "OK  " : "FAIL", file.substr(file.find_last_of('/') + 1).c_str(), worker ? "a worker" : "this thread", ok ? "refused" : "TAKEN FOR A MODEL");
            failures += ok ? 0 : 1;
        }
        if (!worker) {      // what collides is what is drawn
            int wrong = 0;
            for (const std::string& file : files) {
                std::vector<glm::vec3> at;
                glm::vec3 lo(1e9f), hi(-1e9f);
                schizo::editor::collider_triangles(file, at);
                for (const glm::vec3& p : at) { lo = glm::min(lo, p); hi = glm::max(hi, p); }
                if (at.size() == 6 && glm::length(lo - glm::vec3(-0.5f, 0, 0)) < 1e-3f && glm::length(hi - glm::vec3(0.5f, 2, 0)) < 1e-3f) continue;
                std::printf("[FAIL] a collider of %s has %zu corners, or stands elsewhere\n", file.substr(file.find_last_of('/') + 1).c_str(), at.size());
                ++wrong;
            }
            for (const std::string& file : broken)
                if (collider_tris(file) != 0) { std::printf("[FAIL] a collider of %s\n", file.substr(file.find_last_of('/') + 1).c_str()); ++wrong; }
            if (wrong == 0) std::printf("[OK  ] a Mesh collider has the same shape in %zu files, and none in %zu that are cut off\n", files.size(), broken.size());
            failures += wrong;
        }
        // Exported again with another shape: the picture on the screen follows.
        for (const size_t i : {size_t{1}, size_t{2}, size_t{4}}) {   // OBJ, FBX, USD
            testmodels::How h;
            h.face = &testmodels::kSlanted;
            if (i == 2) h.unit = 0.01;
            testmodels::write(schizo::editor::utf8_path(files[i]), i == 1 ? testmodels::obj(h, "plate.mtl") : i == 2 ? testmodels::fbx(h) : testmodels::usda(h));
            size_t dropped = 0;
            for (int wait = 0; wait < 200 && dropped == 0; ++wait) {
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
                dropped = cache.poll_reload([&] { vkDeviceWaitIdle(device.get_device()); });
            }
            const bool ok = dropped == 1 && is_there(load(files[i]), 1.0f);
            std::printf("[%s] %s written again, read on %s: %s\n", ok ? "OK  " : "FAIL", files[i].substr(files[i].find_last_of('/') + 1).c_str(), worker ? "a worker" : "this thread",
                        dropped == 0 ? "NOTHING NOTICED" : ok ? "the new shape" : "NOT THE NEW SHAPE");
            failures += ok ? 0 : 1;
        }
        tasks.stop();
        cache.clear();
    }
    // A normal map lights the plate the same as OBJ and as glTF: the tangent along
    // the picture, and cross(normal, tangent) * w up in it.
    schizo::assets::ImportedScene plate;
    bool ok = schizo::assets::import_model(testmodels::write_plates(dir)[1], plate);
    if (ok) {
        std::vector<SceneVertex> v(plate.meshes[0].vertices.size() / sizeof(schizo::assets::ImportedVertex));
        const auto* from = reinterpret_cast<const schizo::assets::ImportedVertex*>(plate.meshes[0].vertices.data());
        for (size_t i = 0; i < v.size(); ++i) {
            v[i].position = {from[i].px, from[i].py, from[i].pz};
            v[i].normal = {from[i].nx, from[i].ny, from[i].nz};
            v[i].uv = {from[i].u, from[i].v};
        }
        std::vector<uint32_t> corners(plate.meshes[0].indices.begin(), plate.meshes[0].indices.end());
        gws::renderer::generate_tangents(v, corners);
        for (const SceneVertex& x : v) ok = ok && glm::length(x.tangent - glm::vec4(1, 0, 0, 1)) < 1e-3f;
    }
    std::printf("[%s] a normal map stands the right way up on an imported model\n", ok ? "OK  " : "FAIL");
    failures += ok ? 0 : 1;
    fs::remove_all(dir, ec);
    return failures;
}

/// The depth picture made smaller, level by level, for the test whether something is hidden.
/// Its parts share out the screen evenly for whoever reads it. With an odd size on the way
/// they did not: a gap was in the part beside it, or in none, and what showed through it was
/// taken for hidden.
static int check_depth_levels(VulkanDevice& device) {
    int failures = 0;
    VkDevice vk = device.get_device();
    for (const auto& [w, h] : {std::pair{1024u, 512u}, {1193u, 733u}, {1920u, 1032u}, {960u, 367u}, {641u, 479u}}) {
        const VkDeviceSize bytes = VkDeviceSize(w) * h * sizeof(float);
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size  = bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VkBuffer buffer = VK_NULL_HANDLE;
        vkCreateBuffer(vk, &bi, nullptr, &buffer);
        VkImageCreateInfo ii{};
        ii.sType       = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ii.imageType   = VK_IMAGE_TYPE_2D;
        ii.format      = VK_FORMAT_D32_SFLOAT;
        ii.extent      = {w, h, 1};
        ii.mipLevels   = 1;
        ii.arrayLayers = 1;
        ii.samples     = VK_SAMPLE_COUNT_1_BIT;
        ii.usage       = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        VkImage image = VK_NULL_HANDLE;
        vkCreateImage(vk, &ii, nullptr, &image);
        VkDeviceMemory memory[2] = {};
        const auto room = [&](const VkMemoryRequirements& req, VkMemoryPropertyFlags props, VkDeviceMemory& out) {
            VkMemoryAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            ai.allocationSize  = req.size;
            ai.memoryTypeIndex = device.find_memory_type(req.memoryTypeBits, props);
            vkAllocateMemory(vk, &ai, nullptr, &out);
        };
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(vk, buffer, &req);
        room(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, memory[0]);
        vkBindBufferMemory(vk, buffer, memory[0], 0);
        vkGetImageMemoryRequirements(vk, image, &req);
        room(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, memory[1]);
        vkBindImageMemory(vk, image, memory[1], 0);
        VkImageViewCreateInfo vi{};
        vi.sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        vi.image    = image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format   = ii.format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        VkImageView view = VK_NULL_HANDLE;
        vkCreateImageView(vk, &vi, nullptr, &view);

        // A wall, and in it gaps of one pixel: the corners, and here and there.
        std::vector<std::pair<uint32_t, uint32_t>> gaps = {{0, 0}, {w - 1, 0}, {0, h - 1}, {w - 1, h - 1}};
        for (uint32_t i = 0; i < 60; ++i) gaps.emplace_back((i * 7919u + 13u) % w, (i * 104729u + 7u) % h);
        void* at = nullptr;
        vkMapMemory(vk, memory[0], 0, bytes, 0, &at);
        auto* depth = static_cast<float*>(at);
        std::fill(depth, depth + size_t(w) * h, 0.5f);
        for (const auto& [x, y] : gaps) depth[size_t(y) * w + x] = 0.0f;
        vkUnmapMemory(vk, memory[0]);

        VulkanHzbCuller::Config cfg;
        cfg.depth_width  = w;
        cfg.depth_height = h;
        const auto culler = VulkanHzbCuller::create(&device, cfg);
        culler->set_depth_view(view);
        run_now(device, [&](VkCommandBuffer cmd) {
            VkImageMemoryBarrier b{};
            b.sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image            = image;
            b.subresourceRange = vi.subresourceRange;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
            copy.imageExtent      = ii.extent;
            vkCmdCopyBufferToImage(cmd, buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            b.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            b.newLayout     = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
            b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            culler->set_write_slot(0);
            culler->build_and_readback(cmd);
        });
        culler->pull_readback(0);
        const uint32_t pw = culler->readback_width(), ph = culler->readback_height();
        size_t missed = 0, open = 0;
        for (const auto& [x, y] : gaps) {
            const uint32_t cx = uint32_t((x + 0.5) / w * pw), cy = uint32_t((y + 0.5) / h * ph);
            if (culler->cpu_hzb()[size_t(cy) * pw + cx] != 0.0f) ++missed;
        }
        for (float d : culler->cpu_hzb()) open += d == 0.0f ? 1 : 0;
        const bool ok = missed == 0 && open <= gaps.size() * 3;    // (a gap at an edge counts for both sides)
        std::printf("[%s] a depth picture of %ux%u made %ux%u: %zu of %zu gaps not where they are, %zu parts open\n",
                    ok ? "OK  " : "FAIL", w, h, pw, ph, missed, gaps.size(), open);
        failures += ok ? 0 : 1;
        vkDestroyImageView(vk, view, nullptr);
        vkDestroyImage(vk, image, nullptr);
        vkDestroyBuffer(vk, buffer, nullptr);
        for (VkDeviceMemory m : memory) vkFreeMemory(vk, m, nullptr);
    }
    return failures;
}

/// The material graph is shown on the selected object and on nothing else.
static int check_graph_preview() {
    using namespace gws::renderer::gpu;
    int marks[3] = {};                                          // meshes are told apart by their address
    const auto mesh = [&](int i) { return reinterpret_cast<Mesh*>(&marks[i]); };
    const auto at = [](float x) { return glm::translate(glm::mat4(1.0f), glm::vec3(x, 0, 0)); };
    Scene car;                                                  // a body, and a wheel beside it
    for (int i = 0; i < 2; ++i) {
        DrawItem part;
        part.mesh = mesh(i);
        part.model = at(0.5f * i);
        car.draw_items.push_back(part);
    }
    const auto preview = [&](const glm::mat4& world, const Scene* model) {
        std::vector<DrawItem> draws;
        const auto add = [&](int i, const glm::mat4& m, bool terrain = false) {
            DrawItem d;
            d.mesh = mesh(i);
            d.model = m;
            d.is_terrain = terrain;
            draws.push_back(d);
        };
        for (const float x : {0.0f, 4.0f}) for (int i = 0; i < 2; ++i) add(i, at(x) * at(0.5f * i));    // two of them
        add(2, at(7.0f));                                       // a plain shape
        add(2, at(4.0f), true);                                 // a terrain where the second car is
        schizo::editor::preview_graph_on(world, model, draws);
        std::string which;
        for (const DrawItem& d : draws) which += d.use_graph_material ? '1' : '0';
        return which;
    };
    const bool ok = preview(at(4.0f), &car) == "001100" && preview(at(7.0f), nullptr) == "000010" && preview(at(9.0f), &car) == "000000";
    std::printf("[%s] a material graph is shown on one object: all parts of its model, and no other of the same kind\n", ok ? "OK  " : "FAIL");
    return ok ? 0 : 1;
}

/// What pack_surface of tools/normal_target.glsl wrote: the normal, and the roughness in w.
static glm::vec4 normal_and_roughness(uint32_t packed) {
    if (packed >> 30 == 0) return glm::vec4(0.0f);
    const auto part = [packed](int shift) { return static_cast<float>(packed >> shift & 1023u); };
    glm::vec2 p = (glm::vec2(part(0), part(10)) - 512.0f) / 511.0f;
    const float y = 1.0f - std::abs(p.x) - std::abs(p.y);
    if (y < 0.0f) p = (1.0f - glm::abs(glm::vec2(p.y, p.x))) * glm::vec2(p.x >= 0.0f ? 1.0f : -1.0f, p.y >= 0.0f ? 1.0f : -1.0f);
    return glm::vec4(glm::normalize(glm::vec3(p.x, y, p.y)), part(20) / 1023.0f);
}

/// A surface with two sides is there from behind too, and is lit as the side that is seen.
static int check_two_sides(VulkanDevice& device, MaterialPool* pool, VkDescriptorSetLayout layout) {
    int failures = 0;
    const auto check = [&](bool ok, const std::string& what) {
        std::printf("[%s] %s\n", ok ? "OK  " : "FAIL", what.c_str());
        failures += ok ? 0 : 1;
    };
    constexpr uint32_t kSize = 64;
    GBufferConfig config{};
    config.width = config.height = kSize;
    config.material_set_layout = layout;
    config.readable = true;
    const auto picture = VulkanGBuffer::create(&device, config);
    if (!picture) { check(false, "a picture to draw into"); return failures; }

    // A sheet that looks along +z, and a ball of 48 x 24 squares, whole and without its top.
    std::vector<SceneVertex> points;
    std::vector<uint32_t>    corners;
    for (const glm::vec2 c : {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(1, 1), glm::vec2(-1, 1)}) {
        SceneVertex v{};
        v.position = glm::vec3(c, 0);
        v.normal   = {0, 0, 1};
        v.tangent  = {1, 0, 0, 1};
        points.push_back(v);
    }
    const auto made = [&](const std::vector<uint32_t>& triangles) {
        std::vector<Submesh> parts(1);
        parts[0].lods.push_back({0, static_cast<uint32_t>(triangles.size()), 0.0f});
        mark_closed_parts(points, triangles, parts, {false});
        return Mesh::create(&device, points, triangles, parts);
    };
    const auto sheet = made({0, 1, 2, 0, 2, 3});
    points.clear();
    constexpr uint32_t kRound = 48, kHigh = 24;
    for (uint32_t y = 0; y <= kHigh; ++y)
        for (uint32_t x = 0; x < kRound; ++x) {
            const float up = glm::pi<float>() * float(y) / kHigh, a = glm::two_pi<float>() * float(x) / kRound;
            SceneVertex v{};
            v.normal   = y == 0 ? glm::vec3(0, 1, 0) : y == kHigh ? glm::vec3(0, -1, 0) : glm::vec3(std::sin(up) * std::cos(a), std::cos(up), std::sin(up) * std::sin(a));
            v.position = v.normal;
            v.tangent  = {-std::sin(a), 0, std::cos(a), 1};
            points.push_back(v);
        }
    for (uint32_t y = 0; y < kHigh; ++y)
        for (uint32_t x = 0; x < kRound; ++x) {
            const uint32_t a = y * kRound + x, b = y * kRound + (x + 1) % kRound;
            for (const uint32_t c : {a, b, b + kRound, a, b + kRound, a + kRound}) corners.push_back(c);
        }
    const auto ball = made(corners);
    corners.erase(corners.begin(), corners.begin() + kRound * 6 * 4);
    const auto bowl = made(corners);
    check(ball->submeshes()[0].closed && !bowl->submeshes()[0].closed && !sheet->submeshes()[0].closed, "a ball is closed, a bowl and a sheet are not");

    MaterialUniforms look;
    look.roughness_factor = 0.25f;   // what the picture says where something is drawn
    const auto one = Material::create(pool, look, nullptr, nullptr, nullptr, nullptr, nullptr);
    look.sheen.w = 1.0f;
    const auto two = Material::create(pool, look, nullptr, nullptr, nullptr, nullptr, nullptr);

    struct Seen { size_t pixels = 0, sideways = 0; glm::vec3 middle{0.0f}; uint32_t calls = 0, triangles = 0, backs = 0; };
    const auto draw = [&](const std::vector<DrawItem>& draws, const glm::vec3& eye) {
        const glm::mat4 view = glm::lookAt(eye, glm::vec3(eye.x, eye.y, 0.0f), glm::vec3(0, 1, 0));
        glm::mat4 proj = glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 100.0f);
        proj[1][1] *= -1.0f;   // as the cameras do: else the fronts would be the backs
        const Frustum   frustum = Frustum::from_matrix(proj * view);
        VkBufferCreateInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size  = VkDeviceSize{kSize} * kSize * 4;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VkBuffer buffer = VK_NULL_HANDLE;
        vkCreateBuffer(device.get_device(), &bi, nullptr, &buffer);
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device.get_device(), buffer, &req);
        VkMemoryAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize  = req.size;
        ai.memoryTypeIndex = device.find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkDeviceMemory memory = VK_NULL_HANDLE;
        vkAllocateMemory(device.get_device(), &ai, nullptr, &memory);
        vkBindBufferMemory(device.get_device(), buffer, memory, 0);
        Seen seen;
        run_now(device, [&](VkCommandBuffer cmd) {
            picture->begin_geometry_pass(cmd);
            picture->draw_items(cmd, view, camera_depth(proj), eye, draws.data(), draws.size(), &seen.calls, &seen.triangles, nullptr, nullptr, &frustum);
            picture->end_geometry_pass(cmd);
            VkImageMemoryBarrier b{};
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = picture->get_normal_image();
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {kSize, kSize, 1};
            vkCmdCopyImageToBuffer(cmd, picture->get_normal_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
        });
        seen.backs = picture->last_back_triangles();
        const auto bytes = read_back(device, buffer, bi.size);
        vkDestroyBuffer(device.get_device(), buffer, nullptr);
        vkFreeMemory(device.get_device(), memory, nullptr);
        for (uint32_t i = 0; i < kSize * kSize; ++i) {
            uint32_t packed = 0;
            std::memcpy(&packed, bytes.data() + size_t{i} * 4, 4);
            const glm::vec4 n = normal_and_roughness(packed);
            if (std::abs(n.w - 0.25f) > 0.01f) continue;
            ++seen.pixels;
            seen.sideways += n.x > 0.5f ? 1 : 0;
            if (i == kSize / 2 * kSize + kSize / 2) seen.middle = glm::vec3(n);
        }
        return seen;
    };
    const auto item = [](const Mesh& mesh, const Material& material, const glm::mat4& at = glm::mat4(1.0f)) {
        DrawItem d{};
        d.mesh     = &mesh;
        d.material = &material;
        d.model    = at;
        return d;
    };
    const auto towards = [](const Seen& s, float z) { return s.pixels > 200 && std::abs(s.middle.z - z) < 0.01f; };
    const glm::vec3 before(0, 0, 3), behind(0, 0, -3);
    const glm::mat4 mirror = glm::scale(glm::mat4(1.0f), glm::vec3(-1, 1, 1));
    const auto alone = ::gws::live::NoInstancing;
    const bool was = ::gws::live::on(alone);
    for (const bool many : {true, false}) {
        ::gws::live::g_slots[alone].set.store(!many);
        const std::string how = many ? " (drawn as one of many)" : " (drawn alone)";
        const Seen front = draw({item(*sheet, *one)}, before), nothing = draw({item(*sheet, *one)}, behind);
        check(towards(front, 1) && nothing.pixels == 0, "a sheet with one side is there from the front and not from behind" + how);
        const Seen same = draw({item(*sheet, *two)}, before), back = draw({item(*sheet, *two)}, behind);
        check(towards(same, 1) && same.pixels == front.pixels && towards(back, -1) && back.pixels == front.pixels,
              "one with two sides from both, its normal towards the eye" + how);
        const Seen other = draw({item(*sheet, *two, mirror)}, before), far_side = draw({item(*sheet, *two, mirror)}, behind);
        check(towards(other, 1) && towards(far_side, -1), "a mirrored one too" + how);
    }
    ::gws::live::g_slots[alone].set.store(was);

    // Side by side in one list: each by its own material.
    const auto beside = [](float x) { return glm::translate(glm::mat4(1.0f), glm::vec3(x, 0, 0)); };
    const Seen pair = draw({item(*sheet, *one, beside(-1.5f)), item(*sheet, *two, beside(0)), item(*sheet, *one, beside(1.5f)), item(*sheet, *two, beside(0.2f))}, {0, 0, -6});
    const Seen only = draw({item(*sheet, *two, beside(0)), item(*sheet, *two, beside(0.2f))}, {0, 0, -6});
    check(pair.pixels == only.pixels && pair.calls == 2 && only.calls == 1, "among sheets with one side each keeps its own, in a draw for each kind");

    // The clusters of a ball that show their backs are left out, two sides or not; those of a bowl are not.
    picture->set_cull_cluster_backs(true);
    const glm::vec3 above(0, 0.001f, 3);
    const Seen ball_one = draw({item(*ball, *one)}, above), ball_two = draw({item(*ball, *two)}, above), bowl_two = draw({item(*bowl, *two)}, above);
    check(ball_one.backs > 0 && ball_two.backs == ball_one.backs && ball_two.triangles == ball_one.triangles && ball_two.pixels == ball_one.pixels,
          "a closed ball with two sides costs what one with one side does: " + std::to_string(ball_two.triangles) + " triangles, " + std::to_string(ball_two.backs) + " left out");
    check(bowl_two.backs == 0 && bowl_two.pixels > 200, "and no back of a bowl is left out");

    // A sheet whose second level of detail looks another way, 3 m off: before the levels
    // change, in the middle of the change, and after it.
    points.clear();
    for (const glm::vec3 looks : {glm::vec3(0, 0, 1), glm::vec3(1, 0, 0)})
        for (const glm::vec2 c : {glm::vec2(-1, -1), glm::vec2(1, -1), glm::vec2(1, 1), glm::vec2(-1, 1)}) {
            SceneVertex v{};
            v.position = glm::vec3(c, 0);
            v.normal   = looks;
            v.tangent  = {0, 1, 0, 1};
            points.push_back(v);
        }
    for (const bool many : {true, false}) {
        ::gws::live::g_slots[alone].set.store(!many);
        Seen at[3];
        for (int i = 0; i < 3; ++i) {
            std::vector<Submesh> parts(1);
            parts[0].lods.push_back({0, 6, 0.0f});
            parts[0].lods.push_back({6, 6, i == 0 ? 10.0f : i == 1 ? 3.0f / 0.975f : 2.9f});
            const auto levels = Mesh::create(&device, points, {0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7}, parts);
            at[i] = draw({item(*levels, *one)}, before);
        }
        const float share = at[1].pixels > 0 ? float(at[1].sideways) / float(at[1].pixels) : 0.0f;
        check(at[0].pixels > 200 && at[0].sideways == 0 && at[0].triangles == 2 && at[2].pixels == at[0].pixels && at[2].sideways == at[2].pixels && at[2].triangles == 2,
              std::string("one level of detail is drawn before and after a change") + (many ? " (drawn as one of many)" : " (drawn alone)"));
        check(at[1].pixels == at[0].pixels && at[1].triangles == 4 && share > 0.4f && share < 0.6f,
              "and between them both share the pixels, with no hole: " + std::to_string(int(share * 100.0f + 0.5f)) + " % have the next");
    }
    ::gws::live::g_slots[alone].set.store(was);
    return failures;
}

/// A flat field gets simpler, the houses on it do not: every level of detail has to be
/// smaller than the one before, or it is not there.
static int check_levels() {
    std::vector<SceneVertex> points;
    std::vector<uint32_t> corners;
    const auto quad = [&](glm::vec3 at, glm::vec3 u, glm::vec3 v) {
        const uint32_t first = static_cast<uint32_t>(points.size());
        for (const glm::vec2 c : {glm::vec2(0, 0), glm::vec2(1, 0), glm::vec2(1, 1), glm::vec2(0, 1)}) {
            SceneVertex p{};
            p.position = at + u * c.x + v * c.y;
            p.normal = glm::normalize(glm::cross(u, v));
            points.push_back(p);
        }
        for (const uint32_t c : {0u, 1u, 2u, 0u, 2u, 3u}) corners.push_back(first + c);
    };
    for (int i = 0; i < 441; ++i) {                  // 20 x 20 squares that share their corners
        SceneVertex p{};
        p.position = {i % 21 * 5.0f, 0, i / 21 * 5.0f};
        p.normal = {0, 1, 0};
        points.push_back(p);
        const uint32_t at = static_cast<uint32_t>(i);
        if (i % 21 < 20 && i / 21 < 20) for (const uint32_t c : {at, at + 21, at + 22, at, at + 22, at + 1}) corners.push_back(c);
    }
    for (int i = 0; i < 100; ++i) {      // signs that stand alone: nothing to join
        const glm::vec3 at(i % 10 * 10.0f, 1.0f, i / 10 * 10.0f);
        quad(at, {4, 0, 0}, {0, 4, 0});
        quad(at + glm::vec3(0, 0, 3), {4, 0, 0}, {0, 4, 0});
    }
    std::vector<gws::renderer::gpu::Submesh> parts(1);
    gws::renderer::gpu::MeshLod full{};
    full.index_count = static_cast<uint32_t>(corners.size());
    parts[0].lods.push_back(full);
    gws::renderer::gpu::Mesh::generate_lods(points, corners, parts, {0.50f, 0.25f, 0.10f}, {16.0f, 40.0f, 90.0f});
    const auto& lods = parts[0].lods;
    bool ok = lods.size() > 1;
    std::string sizes;
    for (size_t i = 0; i < lods.size(); ++i) {
        sizes += (i ? ", " : "") + std::to_string(lods[i].index_count / 3);
        ok = ok && (i == 0 || lods[i].index_count * 10 <= lods[i - 1].index_count * 9);
    }
    std::printf("[%s] each level of detail is smaller than the one before: %s triangles\n", ok ? "OK  " : "FAIL", sizes.c_str());
    int failures = ok ? 0 : 1;

    // A flat wall of 32 x 32 squares with a dark spot in its middle that is only in the
    // colours of the corners. Every level has it.
    constexpr int n = 32;
    points.clear();
    corners.clear();
    std::vector<schizo::assets::VertexColor> colors;
    const auto shade = [](float x, float y) { return 0.2f + 0.8f * glm::smoothstep(4.0f, 12.0f, glm::length(glm::vec2(x - 16.0f, y - 16.0f))); };
    for (int y = 0; y <= n; ++y)
        for (int x = 0; x <= n; ++x) {
            SceneVertex p{};
            p.position = {x, y, 0};
            p.normal = {0, 0, 1};
            points.push_back(p);
            const auto c = static_cast<std::uint16_t>(65535.0f * shade(static_cast<float>(x), static_cast<float>(y)));
            colors.push_back({c, c, c, 65535});
            const uint32_t at = static_cast<uint32_t>(y * (n + 1) + x);
            if (x < n && y < n) for (const uint32_t k : {at, at + 1, at + n + 2, at, at + n + 2, at + n + 1}) corners.push_back(k);
        }
    parts.assign(1, {});
    full.index_count = static_cast<uint32_t>(corners.size());
    parts[0].lods.push_back(full);
    gws::renderer::gpu::Mesh::generate_lods(points, corners, parts, {0.50f, 0.25f, 0.10f}, {16.0f, 40.0f, 90.0f}, colors);
    float worst = 0.0f;
    for (const auto& lod : parts[0].lods)
        for (uint32_t t = lod.index_offset; t < lod.index_offset + lod.index_count; t += 3) {      // the middle of each triangle
            glm::vec2 middle(0.0f);
            float mean = 0.0f;
            for (int k = 0; k < 3; ++k) {
                middle += glm::vec2(points[corners[t + k]].position) / 3.0f;
                mean += colors[corners[t + k]][0] / 65535.0f / 3.0f;
            }
            worst = glm::max(worst, glm::abs(mean - shade(middle.x, middle.y)));
        }
    ok = parts[0].lods.size() > 1 && parts[0].lods.back().index_count * 2 <= full.index_count && worst < 0.05f;
    std::printf("[%s] shade in the corners of a flat wall is in all %zu levels (%u to %u triangles, at most %.2f off)\n", ok ? "OK  " : "FAIL",
                parts[0].lods.size(), full.index_count / 3, parts[0].lods.back().index_count / 3, worst);
    return failures + (ok ? 0 : 1);
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("=== model_check: custom-model load + culling + collider ===\n");

    std::vector<std::string> paths;
    for (int i = 1; i < argc; ++i) paths.push_back(argv[i]);
    if (paths.empty()) {
        std::error_code ec;
        auto is_model = [](std::string x) {
            for (char& c : x) c = static_cast<char>(::tolower(c));
            return x.ends_with(".glb") || x.ends_with(".gltf") || schizo::assets::can_import_model(x);
        };
        // Without Git LFS a model is a small text that names it: nothing to load.
        auto is_there = [](const fs::path& p) {
            std::string head(24, ' ');
            std::ifstream(p, std::ios::binary).read(head.data(), static_cast<std::streamsize>(head.size()));
            if (!head.starts_with("version https://git-lfs")) return true;
            std::printf("[skip] %s: only its Git LFS pointer is here\n", p.string().c_str());
            return false;
        };
        for (const char* folder : {"assets/models", "assets/test_fbx", "assets/test_usd"})
            for (const auto& e : fs::directory_iterator(folder, ec))
                if (e.is_regular_file() && is_model(e.path().string()) && is_there(e.path()))
                    paths.push_back(e.path().string());
        if (paths.empty()) {
            std::printf("model_check: no inputs and assets/models not found (run from repo root)\n");
            return 1;
        }
    }

    VulkanDevice device;
    RenderConfig cfg{};
    cfg.window_width = 64; cfg.window_height = 64;
    cfg.enable_validation = true;
    cfg.app_name = "model_check";
    try { device.initialize(cfg); }
    catch (const std::exception& e) {
        std::printf("model_check: device init failed: %s\n", e.what());
        return 1;
    }

    VkDescriptorSetLayout layout = Material::create_descriptor_set_layout(device.get_device());
    std::unique_ptr<MaterialPool> places = Material::create_pool(device, layout);
    MaterialPool* const pool = places.get();

    // Typical editor camera: a few units up/back, looking at the origin.
    const glm::mat4 view = glm::lookAt(glm::vec3(6.0f, 5.0f, 10.0f),
                                       glm::vec3(0.0f, 0.0f, 0.0f),
                                       glm::vec3(0.0f, 1.0f, 0.0f));
    const glm::mat4 proj = glm::perspective(glm::radians(45.0f), 16.0f / 9.0f, 0.1f, 1000.0f);
    const Frustum frustum = Frustum::from_matrix(proj * view);
    // The cull fans out across the job system above 2048 items; without it
    // only the serial path would ever be exercised here.
    gws::jobs::JobSystem::instance().init();

    schizo::editor::AssetMeshCache cache;
    int failures = argc > 1 ? 0 : check_graph_preview() + check_levels() + check_plates(device, pool) + check_rays(device, pool) + check_ray_memory(device) + check_targets(device, layout) + check_pool(device, layout) + check_depth_levels(device) + check_two_sides(device, pool, layout);

    for (const std::string& path : paths) {
        const auto* scene = cache.get_or_load(path, &device, pool);
        if (!scene) {
            std::printf("[LOAD FAIL] %s  -> get_or_load returned null (editor would show a CUBE)\n",
                        path.c_str());
            ++failures;
            continue;
        }

        // Report geometry + bounds.
        size_t total_lods = 0;
        const Mesh* first = nullptr;
        for (const auto& m : scene->meshes) {
            if (!m) continue;
            if (!first) first = m.get();
            for (const auto& sm : m->submeshes()) total_lods += sm.lods.size();
        }
        const AABB bb0 = first ? first->bounding_box() : AABB{};
        std::printf("[OK]   %-40s meshes=%zu draws=%zu mats=%zu lods=%zu bb=(%.1f,%.1f,%.1f)..(%.1f,%.1f,%.1f)\n",
                    fs::path(path).filename().string().c_str(),
                    scene->meshes.size(), scene->draw_items.size(),
                    scene->materials.size(), total_lods,
                    bb0.min.x, bb0.min.y, bb0.min.z, bb0.max.x, bb0.max.y, bb0.max.z);

        // Cull the model's draws at the origin with the editor-style camera.
        // A model sitting at the origin must never be fully culled.
        std::vector<DrawItem> draws = scene->draw_items;
        // Normalize: recenter + scale the model to a ~4-unit box at origin so
        // huge city models and tiny props all sit in view identically.
        if (first) {
            const AABB bb = drawn_box(*scene);
            const glm::vec3 c = bb.center();
            const float r = glm::max(bb.bounding_radius(), 1e-3f);
            const float s = 2.0f / r;
            const glm::mat4 norm =
                glm::scale(glm::mat4(1.0f), glm::vec3(s)) *
                glm::translate(glm::mat4(1.0f), -c);
            for (auto& d : draws) d.model = norm * d.model;
        }
        CullingStats stats{};
        cull_draw_items_frustum(draws, frustum, &stats);
        const bool all_culled = (stats.input_items > 0 && stats.output_items == 0);
        std::printf("       cull: %u -> %u (culled %u)%s\n",
                    stats.input_items, stats.output_items, stats.culled_frustum,
                    all_culled ? "   <-- FALSE CULL (model is on-screen!)" : "");
        if (all_culled) ++failures;

        // cull_draw_items_frustum_into (what the render graph and the editor's
        // shadow list use) must keep exactly what copy-then-cull keeps, in the
        // same order, on both sides of the parallel threshold, and append
        // rather than overwrite. A grid of copies, many off-screen.
        if (!draws.empty()) {
            for (const size_t target : {size_t{300}, size_t{6000}}) {
                std::vector<DrawItem> grid;
                grid.reserve(target);
                for (size_t k = 0; grid.size() < target; ++k) {
                    const glm::mat4 t = glm::translate(glm::mat4(1.0f),
                        glm::vec3(float(k % 41) * 3.0f - 60.0f, float((k / 41) % 7) * 3.0f - 9.0f,
                                  -float(k / 287) * 3.0f));
                    for (const auto& d : draws) {
                        if (grid.size() == target) break;
                        DrawItem g = d;
                        g.model = t * d.model;
                        grid.push_back(g);
                    }
                }
                std::vector<DrawItem> ref = grid;
                cull_draw_items_frustum(ref, frustum);
                std::vector<DrawItem> into;
                CullingStats s1{}, s2{};
                cull_draw_items_frustum_into(grid.data(), grid.size(), into, frustum, &s1);
                cull_draw_items_frustum_into(grid.data(), grid.size(), into, frustum, &s2);  // appends
                bool same = into.size() == ref.size() * 2 && s1.output_items == ref.size() &&
                            s2.output_items == ref.size() &&
                            s1.culled_frustum == grid.size() - ref.size();
                for (size_t i = 0; same && i < into.size(); ++i) {
                    const DrawItem& r = ref[i % ref.size()];
                    same = into[i].mesh == r.mesh && into[i].submesh_index == r.submesh_index &&
                           into[i].model == r.model;
                }
                std::printf("       cull_into n=%zu: %zu kept%s\n", grid.size(), ref.size(),
                            same ? " (matches copy-then-cull, appends)" : "   <-- MISMATCH with copy-then-cull");
                if (!same || ref.empty() || ref.size() == grid.size()) ++failures;
            }
        }

        // Physics mesh-collider load: must read the SAME file the renderer just
        // loaded, the same way — a mismatch = model renders but has no collider.
        std::string low = path; for (char& ch : low) ch = static_cast<char>(::tolower(ch));
        if (!low.ends_with(".pak")) {
            const size_t tris = collider_tris(path);
            if (tris == 0) {
                std::printf("       collider: LOAD FAIL (renders but NO collider!)\n");
                ++failures;
            } else {
                std::printf("       collider: %zu triangles\n", tris);
            }

            // The renderer and the physics each read the file. If they ever disagree,
            // colliders stand somewhere the model is not, and nothing errors -- the
            // player just collides with thin air. Counted from index buffers, so this
            // compares what the renderer actually holds.
            size_t renderer_tris = 0;
            for (const DrawItem& d : scene->draw_items) renderer_tris += d.mesh->submeshes()[d.submesh_index].index_count() / 3;
            if (renderer_tris != tris) {
                std::printf("       collider: MISMATCH — renderer %zu tris vs collider %zu tris\n"
                            "                 (it would not match the visible mesh)\n",
                            renderer_tris, tris);
                ++failures;
            } else {
                std::printf("       collider: the same %zu triangles as the renderer\n",
                            renderer_tris);
            }
            if (low.ends_with(".glb") || low.ends_with(".gltf")) {   // and each in the same place
                std::vector<glm::vec3> solid;
                schizo::editor::collider_triangles(path, solid);
                const auto parsed = GltfLoader::parse(path);
                const std::vector<SceneVertex> drawn = parsed ? GltfLoader::corners(*parsed) : std::vector<SceneVertex>{};
                const float near_enough = 1e-5f * glm::length(drawn_box(*scene).max - drawn_box(*scene).min) + 1e-6f;
                size_t elsewhere = drawn.size() == solid.size() ? 0 : std::max(drawn.size(), solid.size());
                for (size_t i = 0; elsewhere == 0 && i < solid.size(); ++i) elsewhere = glm::length(drawn[i].position - solid[i]) < near_enough ? 0 : i + 1;
                if (elsewhere == 0) {
                    std::printf("       collider: every one of them where the picture has it\n");
                } else {
                    std::printf("       collider: MISMATCH — corner %zu is somewhere else than in the picture\n", elsewhere);
                    ++failures;
                }
            }
        }
    }
    if (!paths.empty()) failures += check_memory(device, "with the models");

    // Destroy all loaded scenes (their Vulkan meshes/materials/textures) BEFORE
    // the device — otherwise their destructors run at function-scope exit after
    // shutdown() and hit a dead VkDevice ("Invalid device" loader error).
    cache.clear();
    places.reset();
    vkDestroyDescriptorSetLayout(device.get_device(), layout, nullptr);
    device.shutdown();

    std::printf(failures == 0 ? "model_check: ALL OK\n"
                              : "model_check: %d FAILURES\n", failures);
    return failures == 0 ? 0 : 1;
}
