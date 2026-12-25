/**
 * @file vulkan_rt_scene.cpp
 * @brief Implementation of the BLAS/TLAS container.
 *
 * Vulkan reference for the build flow:
 *   - Per BLAS: query sizes via vkGetAccelerationStructureBuildSizesKHR,
 *     allocate a buffer of that size with AS_STORAGE usage, create the AS
 *     wrapping that buffer, then vkCmdBuildAccelerationStructuresKHR with
 *     the scratch buffer.
 *   - Per TLAS: same dance, but the geometry is an INSTANCES_KHR pointing
 *     at a buffer of VkAccelerationStructureInstanceKHR records.
 *
 * Synchronisation between BLAS build → TLAS build → ray query is handled
 * by memory barriers with srcAccess = ACCELERATION_STRUCTURE_WRITE,
 * dstAccess = ACCELERATION_STRUCTURE_READ.
 */

#include "profiler/profiler.h"
#include <algorithm>
#include <chrono>
#include "vulkan_rt_scene.h"
#include "vulkan_device.h"
#include "vulkan_rt_functions.h"
#include "vk_mem_alloc.h"
#include "vulkan_scene_mesh.h"

#include <vector>
#include "vulkan_scene_material.h"
#include "two_sided.h"
#include "vulkan_render_graph.h" // DrawItem

#include <spdlog/spdlog.h>
#include <cstring>
#include <atomic>
#include <cstdlib>
#include "jobs/job_system.h"
#include <cstdint>
#include <optional>
#include "profiler/live_switches.h"   // debug switches, changeable live

namespace gws::renderer::gpu {

namespace {

constexpr VkDeviceSize align(VkDeviceSize size, VkDeviceSize alignment) {
    return (size + alignment - 1) & ~(alignment - 1);
}

} // namespace

void AccelerationStructure::destroy(VkDevice device, const VulkanRtFunctions* fns) {
    if (handle != VK_NULL_HANDLE && fns != nullptr) {
        fns->destroyAccelerationStructure(device, handle, nullptr);
        handle = VK_NULL_HANDLE;
    }
    if (vma_alloc != nullptr) {
        vmaDestroyBuffer(vma, buffer, vma_alloc);
        buffer = VK_NULL_HANDLE;
        vma_alloc = nullptr;
    }
    if (buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(device, buffer, nullptr);
        buffer = VK_NULL_HANDLE;
    }
    if (memory != VK_NULL_HANDLE) {
        vkFreeMemory(device, memory, nullptr);
        memory = VK_NULL_HANDLE;
    }
    device_address = 0;
}

// ---- Construction ---------------------------------------------------------

std::unique_ptr<VulkanRtScene> VulkanRtScene::create(VulkanDevice* device) {
    GWS_PROFILE_ZONE("VulkanRtScene::create");
    if (device == nullptr) return nullptr;
    if (!device->has_ray_tracing()) {
        spdlog::warn("VulkanRtScene::create: device does not support ray tracing");
        return nullptr;
    }
    auto scene = std::unique_ptr<VulkanRtScene>(new VulkanRtScene());
    if (!scene->initialize(device)) return nullptr;
    spdlog::info("VulkanRtScene created");
    return scene;
}

bool VulkanRtScene::initialize(VulkanDevice* device) {
    device_ = device;
    fns_    = device->get_rt_functions();
    if (fns_ == nullptr) return false;
    Mesh::set_destroy_listener(&VulkanRtScene::on_mesh_destroyed, this);
    VkPhysicalDeviceAccelerationStructurePropertiesKHR asp{};
    asp.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
    VkPhysicalDeviceProperties2 p2{};
    p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    p2.pNext = &asp;
    vkGetPhysicalDeviceProperties2(device->get_physical_device(), &p2);
    if (asp.minAccelerationStructureScratchOffsetAlignment > 0)
        scratch_align_ = asp.minAccelerationStructureScratchOffsetAlignment;
    return true;
}

// A mesh is going: its structure leaves the cache now (nothing new is built
// on it) and is destroyed once the frames that may still trace through it
// have finished (update() retires them, as it does scratch buffers).
void VulkanRtScene::on_mesh_destroyed(void* self, const Mesh* mesh) {
    auto* rt = static_cast<VulkanRtScene*>(self);
    auto it = rt->blas_cache_.find(mesh);
    if (it == rt->blas_cache_.end()) return;
    for (const MeshStructures::Built& b : it->second.built)
        rt->retired_blas_.push_back(RetiredBlas{b.blas, rt->rt_frame_});
    rt->blas_cache_.erase(it);
}

void VulkanRtScene::destroy_structures(MeshStructures& of) {
    for (MeshStructures::Built& b : of.built) b.blas.destroy(device_->get_device(), fns_);
    of.built.clear();
}

void VulkanRtScene::clear() {
    if (device_ == nullptr) return;
    VkDevice vk = device_->get_device();

    // Block until any in-flight frame using the current handles has
    // retired. Without this, destroying a BLAS / TLAS that's still
    // referenced by an unfinished command buffer causes a GPU hang.
    vkDeviceWaitIdle(vk);

    for (auto& [_, structures] : blas_cache_) destroy_structures(structures);
    blas_cache_.clear();
    for (auto& r : retired_blas_) r.blas.destroy(vk, fns_);
    retired_blas_.clear();
    tlas_.destroy(vk, fns_);
    ++tlas_generation_;
    tlas_capacity_       = 0;
    last_instance_count_ = 0;
    last_record_count_   = 0;
    // Keep scratch + instance buffers — they're untyped and will be
    // reused on the next update. They can stay valid across scene loads.

    spdlog::info("VulkanRtScene: cleared (BLAS cache + TLAS)");
}

VulkanRtScene::~VulkanRtScene() {
    if (Mesh::destroy_listener_context() == this) Mesh::set_destroy_listener(nullptr, nullptr);
    if (device_ == nullptr) return;
    VkDevice vk = device_->get_device();

    for (auto& [_, structures] : blas_cache_) destroy_structures(structures);
    blas_cache_.clear();
    for (auto& r : retired_blas_) r.blas.destroy(vk, fns_);
    retired_blas_.clear();
    tlas_.destroy(vk, fns_);

    for (HostSlot& slot : instance_ring_)         destroy_host_slot(slot);
    for (HostSlot& slot : instance_data_staging_) destroy_host_slot(slot);
    destroy_buffer(instance_data_buffer_, instance_data_memory_);
    destroy_buffer(scratch_buffer_, scratch_memory_);
}

bool VulkanRtScene::ensure_host_slot(HostSlot& slot, VkDeviceSize size, VkBufferUsageFlags usage) {
    if (size <= slot.capacity && slot.mapped != nullptr) return true;
    // This slot was last written kHostRing updates ago; that frame has retired,
    // so replacing the buffer cannot pull it out from under the GPU.
    destroy_host_slot(slot);
    slot.capacity = align(size * 2, 256);
    if (!create_buffer(slot.capacity, usage,
                       VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                       slot.buffer, slot.memory)) {
        slot.capacity = 0;
        return false;
    }
    if (vkMapMemory(device_->get_device(), slot.memory, 0, slot.capacity, 0, &slot.mapped) != VK_SUCCESS) {
        destroy_host_slot(slot);
        return false;
    }
    return true;
}

void VulkanRtScene::destroy_host_slot(HostSlot& slot) {
    if (slot.mapped != nullptr && slot.memory != VK_NULL_HANDLE)
        vkUnmapMemory(device_->get_device(), slot.memory);
    slot.mapped = nullptr;
    destroy_buffer(slot.buffer, slot.memory);
    slot.capacity = 0;
}

// ---- Buffer helpers -------------------------------------------------------

bool VulkanRtScene::create_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                   VkMemoryPropertyFlags props,
                                   VkBuffer& out_buffer,
                                   VkDeviceMemory& out_memory) const {
    VkDevice vk = device_->get_device();
    VkBufferCreateInfo bi{};
    bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size        = size;
    bi.usage       = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(vk, &bi, nullptr, &out_buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(vk, out_buffer, &mr);

    // Buffers that participate in AS builds / instance records / scratch
    // need device addresses; that requires the device-address allocation
    // flag in addition to the standard memory type selection.
    VkMemoryAllocateFlagsInfo flags_info{};
    flags_info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    flags_info.flags = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
                          ? VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT
                          : 0;

    VkMemoryAllocateInfo ai{};
    ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.pNext           = &flags_info;
    ai.allocationSize  = mr.size;
    ai.memoryTypeIndex = device_->find_memory_type(mr.memoryTypeBits, props);
    if (vkAllocateMemory(vk, &ai, nullptr, &out_memory) != VK_SUCCESS) return false;
    vkBindBufferMemory(vk, out_buffer, out_memory, 0);
    return true;
}

VkDeviceAddress VulkanRtScene::buffer_device_address(VkBuffer buffer) const {
    VkBufferDeviceAddressInfo info{};
    info.sType  = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
    info.buffer = buffer;
    return fns_->getBufferDeviceAddress(device_->get_device(), &info);
}

void VulkanRtScene::destroy_buffer(VkBuffer& buffer, VkDeviceMemory& memory) const {
    VkDevice vk = device_->get_device();
    if (buffer != VK_NULL_HANDLE) { vkDestroyBuffer(vk, buffer, nullptr); buffer = VK_NULL_HANDLE; }
    if (memory != VK_NULL_HANDLE) { vkFreeMemory(vk, memory, nullptr); memory = VK_NULL_HANDLE; }
}

bool VulkanRtScene::ensure_scratch(VkDeviceSize size) {
    if (size <= scratch_capacity_) return true;
    // RETIRE, do not destroy. Builds already recorded into this frame's command
    // buffer still hold this buffer's device address; freeing it now means they
    // write into freed memory when the frame executes.
    if (scratch_buffer_ != VK_NULL_HANDLE) {
        retired_scratch_.push_back(RetiredBuffer{scratch_buffer_, scratch_memory_, rt_frame_});
        scratch_buffer_ = VK_NULL_HANDLE;
        scratch_memory_ = VK_NULL_HANDLE;
    }
    // Add headroom so we don't reallocate on every frame.
    scratch_capacity_ = align(size * 2, 256);
    if (!create_buffer(scratch_capacity_,
                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                       scratch_buffer_, scratch_memory_)) {
        return false;
    }
    scratch_address_ = buffer_device_address(scratch_buffer_);
    return true;
}

// ---- BLAS construction ----------------------------------------------------

void VulkanRtScene::flush_blas_builds(VkCommandBuffer cmd) {
    if (pending_blas_.empty()) return;
    GWS_PROFILE_ZONE("rt.flush_blas_builds");
    const auto aligned = [this](VkDeviceSize v) { return (v + scratch_align_ - 1) / scratch_align_ * scratch_align_; };
    // Batches share the scratch buffer one after another; inside a batch every
    // build has its own part of it, so the builds can run side by side. A batch
    // stops at 64 MB of scratch (or one build, if that alone is larger).
    constexpr VkDeviceSize kBatchScratch = 64ull << 20;
    size_t first = 0;
    while (first < pending_blas_.size()) {
        size_t last = first;
        VkDeviceSize total = 0;
        while (last < pending_blas_.size()) {
            const VkDeviceSize need = aligned(pending_blas_[last].scratch_size);
            if (last > first && total + need > kBatchScratch) break;
            total += need;
            ++last;
        }
        if (!ensure_scratch(total)) {
            spdlog::error("VulkanRtScene: no scratch for {} BLAS builds ({} bytes); they are skipped",
                          pending_blas_.size() - first, total);
            // Never built: out of the cache, so no TLAS points at them (and a
            // later frame tries again).
            for (size_t i = first; i < pending_blas_.size(); ++i) {
                const VkDeviceAddress gone = pending_blas_[i].blas;
                for (Object& o : objects_)
                    if (o.blas == gone) o.blas = 0;
                auto it = blas_cache_.find(pending_blas_[i].mesh);
                if (it == blas_cache_.end()) continue;
                auto& built = it->second.built;
                for (auto b = built.begin(); b != built.end(); ++b)
                    if (b->blas.device_address == gone) {
                        b->blas.destroy(device_->get_device(), fns_);
                        built.erase(b);
                        break;
                    }
            }
            break;
        }
        std::vector<VkAccelerationStructureBuildGeometryInfoKHR>     infos;
        std::vector<const VkAccelerationStructureBuildRangeInfoKHR*> range_ptrs;
        infos.reserve(last - first);
        range_ptrs.reserve(last - first);
        VkDeviceSize offset = 0;
        for (size_t i = first; i < last; ++i) {
            PendingBlas& pb = pending_blas_[i];
            pb.build.pGeometries               = pb.geoms.data();
            pb.build.geometryCount             = static_cast<uint32_t>(pb.geoms.size());
            pb.build.scratchData.deviceAddress = scratch_address_ + offset;
            offset += aligned(pb.scratch_size);
            infos.push_back(pb.build);
            range_ptrs.push_back(pb.ranges.data());
        }
        fns_->cmdBuildAccelerationStructures(cmd, static_cast<uint32_t>(infos.size()), infos.data(),
                                             range_ptrs.data());
        // Make these structures visible to the TLAS build -- and finish with the
        // scratch buffer before the next batch (or the TLAS) writes it
        // (SYNC-HAZARD-WRITE-AFTER-WRITE otherwise).
        VkMemoryBarrier mb{};
        mb.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        mb.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        first = last;
    }
    pending_blas_.clear();
}

void VulkanRtScene::collect_objects(const DrawItem* items, size_t count) {
    objects_.clear();
    records_.clear();
    for (size_t i = 0; i < count;) {
        const Mesh* mesh = items[i].mesh;
        size_t end = i + 1;
        if (mesh == nullptr) { i = end; continue; }
        // The draws behind it that are later parts of the same mesh in the same place.
        while (end < count && items[end].mesh == mesh && items[end].submesh_index > items[end - 1].submesh_index &&
               items[end].model == items[i].model)
            ++end;

        Object o;
        o.draw   = static_cast<uint32_t>(i);
        o.record = static_cast<uint32_t>(records_.size());
        const auto& submeshes = mesh->submeshes();
        if (submeshes.empty()) {   // a mesh that names no parts: all of it
            if (mesh->index_count() >= 3) records_.push_back({o.draw, {0, mesh->index_count()}});
        } else {
            for (size_t k = i; k < end; ++k) {
                if (items[k].submesh_index >= submeshes.size()) continue;
                const Submesh& sm = submeshes[items[k].submesh_index];
                if (sm.index_count() >= 3) records_.push_back({static_cast<uint32_t>(k), {sm.index_offset(), sm.index_count()}});
            }
        }
        o.parts = static_cast<uint32_t>(records_.size()) - o.record;
        i = end;
        if (o.parts == 0) continue;

        // Things often stand beside more of the same: then there is nothing to look up.
        const Object* last = objects_.empty() ? nullptr : &objects_.back();
        if (last != nullptr && items[last->draw].mesh == mesh && last->parts == o.parts &&
            std::equal(records_.begin() + o.record, records_.end(), records_.begin() + last->record,
                       [](const Record& x, const Record& y) { return x.part == y.part; })) {
            o.mesh = last->mesh;
            o.blas = last->blas;
        } else {
            o.blas = ensure_blas(mesh, records_.data() + o.record, o.parts, o.mesh);
        }
        if (o.blas == 0) records_.resize(o.record);   // it cannot have one: rays do not meet it
        else             objects_.push_back(o);
    }
}

VkDeviceAddress VulkanRtScene::ensure_blas(const Mesh* mesh, const Record* parts, uint32_t part_count,
                                           const MeshStructures*& of) {
    const VkBuffer current_vbo = mesh->get_vertex_buffer();

    // Cache lookup with stale-entry detection. A cached entry whose
    // `source_vbo` no longer matches the mesh's current vbo handle has
    // been invalidated by mesh destruction — the Mesh* pointer was reused
    // by the allocator. Drop it and rebuild.
    auto it = blas_cache_.find(mesh);
    if (it != blas_cache_.end() && it->second.source_vbo != current_vbo) {
        // Wait for the GPU to drain before destroying the old BLAS, since the
        // previous frame's lighting pass may still be using it via the TLAS.
        // Without this, we'd destroy a live AS and hang on the next ray query.
        vkDeviceWaitIdle(device_->get_device());
        destroy_structures(it->second);
        blas_cache_.erase(it);
        it = blas_cache_.end();
    }
    if (it != blas_cache_.end()) {
        of = &it->second;
        for (const MeshStructures::Built& b : it->second.built)
            if (std::equal(b.parts.begin(), b.parts.end(), parts, parts + part_count,
                           [](const Part& x, const Record& y) { return x == y.part; }))
                return b.blas.device_address;
    }

    VkDevice vk = device_->get_device();
    if (current_vbo == VK_NULL_HANDLE || mesh->get_index_buffer() == VK_NULL_HANDLE) {
        spdlog::warn("VulkanRtScene::ensure_blas: mesh has null vertex/index buffer; skipping");
        return 0;
    }
    const VkDeviceAddress vbo_addr = buffer_device_address(current_vbo);
    const VkDeviceAddress ibo_addr = buffer_device_address(mesh->get_index_buffer());
    if (vbo_addr == 0 || ibo_addr == 0) {
        // A zero device address indicates the buffer was created without
        // VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT — feeding that into a
        // BLAS build produces a GPU hang. Log and skip; the mesh just
        // won't cast RT shadows.
        spdlog::error(
            "VulkanRtScene::ensure_blas: mesh buffer missing device-address usage "
            "(vbo_addr=0x{:x} ibo_addr=0x{:x}). Skipping BLAS build.",
            vbo_addr, ibo_addr);
        return 0;
    }
    spdlog::debug("VulkanRtScene: building BLAS for {} part(s) of a mesh with {} tri in its buffer (every LOD "
                  "tier; the BLAS takes LOD 0)", part_count, mesh->index_count() / 3);

    // LOD 0 ONLY, and one geometry for each part.
    //
    // An index buffer holds EVERY LOD tier back to back, and this used to hand
    // the builder the whole thing. Every coarser tier is the same surface
    // rendered again at lower density, occupying the same space -- so the
    // acceleration structure contained several overlapping copies of one
    // object, and a ray leaving the visible surface could hit a copy of it.
    //
    // On terrain that is not subtle. A coarser tier samples the heightmap at a
    // wider step, so it cuts peaks off and fills hollows in: its triangles sit
    // metres above the visible ground in places. Shadow rays hit them and the
    // ground goes dark in broad, slope-following patches. Measured before the
    // fix: every terrain chunk's BLAS carried 1.4x its visible geometry.
    //
    // This is why raising the shadow-ray epsilon did not help -- the occluder
    // was never the surface the ray started on. It was a different surface
    // entirely, far beyond any self-intersection offset.
    std::vector<VkAccelerationStructureGeometryKHR>       geoms;
    std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
    std::vector<uint32_t>                                 max_prims;

    const auto make_geometry = [&](uint32_t index_offset, uint32_t index_count) {
        VkAccelerationStructureGeometryTrianglesDataKHR tri{};
        tri.sType                    = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        tri.vertexFormat             = VK_FORMAT_R32G32B32_SFLOAT;
        tri.vertexData.deviceAddress = vbo_addr;
        // Stride must match SceneVertex exactly; any mismatch makes the builder
        // walk past valid data into random memory.
        tri.vertexStride             = sizeof(SceneVertex);
        tri.maxVertex                = mesh->vertex_count() - 1;
        tri.indexType                = VK_INDEX_TYPE_UINT32;
        tri.indexData.deviceAddress  = ibo_addr;

        VkAccelerationStructureGeometryKHR g{};
        g.sType              = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        g.geometryType       = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        g.geometry.triangles = tri;
        g.flags              = VK_GEOMETRY_OPAQUE_BIT_KHR;
        geoms.push_back(g);

        VkAccelerationStructureBuildRangeInfoKHR r{};
        r.primitiveCount  = index_count / 3;
        // BYTE offset into the index buffer, not an index count.
        r.primitiveOffset = index_offset * static_cast<uint32_t>(sizeof(uint32_t));
        ranges.push_back(r);
        max_prims.push_back(r.primitiveCount);
    };

    for (uint32_t k = 0; k < part_count; ++k) make_geometry(parts[k].part.index_offset, parts[k].part.index_count);

    VkAccelerationStructureBuildGeometryInfoKHR build{};
    build.sType                      = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    build.type                       = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    build.flags                      = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    build.mode                       = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount              = static_cast<uint32_t>(geoms.size());
    build.pGeometries                = geoms.data();

    VkAccelerationStructureBuildSizesInfoKHR size_info{};
    size_info.sType                  = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    // One max-primitive count PER GEOMETRY -- passing a single value while
    // geometryCount > 1 under-sizes the structure and corrupts the build.
    fns_->getAccelerationStructureBuildSizes(
        vk, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
        &build, max_prims.data(), &size_info);

    GWS_PROFILE_ZONE("rt.build_blas");   // a mesh seen for the first time
    AccelerationStructure blas{};
    {
        // Sub-allocated (VMA): a dedicated vkAllocateMemory per BLAS was most of
        // a scene's first frame. VMA aligns to the buffer's requirements, which
        // for an AS-storage buffer include the 256-byte AS offset alignment.
        VkBufferCreateInfo bi{};
        bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size        = size_info.accelerationStructureSize;
        bi.usage       = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                         VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        VmaAllocationCreateInfo ai{};
        ai.usage         = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        ai.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        if (vmaCreateBufferWithAlignment(device_->allocator(), &bi, &ai, 256, &blas.buffer, &blas.vma_alloc,
                                         nullptr) == VK_SUCCESS) {
            blas.vma = device_->allocator();
        } else {
            blas.buffer = VK_NULL_HANDLE;
            blas.vma_alloc = nullptr;
        }
    }
    if (blas.buffer == VK_NULL_HANDLE &&
        !create_buffer(size_info.accelerationStructureSize,
                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                       VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                       blas.buffer, blas.memory)) {
        spdlog::error("VulkanRtScene: BLAS buffer allocation failed"); return 0;
    }
    VkAccelerationStructureCreateInfoKHR ci{};
    ci.sType   = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
    ci.buffer  = blas.buffer;
    ci.size    = size_info.accelerationStructureSize;
    ci.type    = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    if (fns_->createAccelerationStructure(vk, &ci, nullptr, &blas.handle) != VK_SUCCESS) {
        spdlog::error("VulkanRtScene: createAccelerationStructure(BLAS) failed");
        blas.destroy(vk, fns_);
        return 0;
    }

    VkAccelerationStructureDeviceAddressInfoKHR addr_info{};
    addr_info.sType                = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    addr_info.accelerationStructure = blas.handle;
    blas.device_address = fns_->getAccelerationStructureDeviceAddress(vk, &addr_info);

    build.dstAccelerationStructure = blas.handle;
    // Recorded later, with the rest of this frame's new structures (flush_blas_builds).
    PendingBlas pb;
    pb.mesh         = mesh;
    pb.blas         = blas.device_address;
    pb.geoms        = std::move(geoms);
    pb.ranges       = std::move(ranges);
    pb.build        = build;
    pb.scratch_size = size_info.buildScratchSize;
    pending_blas_.push_back(std::move(pb));

    MeshStructures& structures = blas_cache_[mesh];
    structures.source_vbo = current_vbo;
    structures.vertices   = vbo_addr;
    structures.indices    = ibo_addr;
    MeshStructures::Built& built = structures.built.emplace_back();
    for (uint32_t k = 0; k < part_count; ++k) built.parts.push_back(parts[k].part);
    built.blas = blas;
    of = &structures;
    return blas.device_address;
}

// ---- TLAS construction ----------------------------------------------------

void VulkanRtScene::rebuild_tlas(VkCommandBuffer cmd, const DrawItem* items) {
    VkDevice vk = device_->get_device();
    tlas_build_ok_ = false;
    last_instance_count_ = 0;

    // Always build a TLAS — even with 0 instances. An empty TLAS is a
    // valid acceleration structure that ray queries simply miss against.
    // This keeps the lighting pass's binding-13 descriptor pointing at a
    // live handle at all times (e.g. after File→New Scene produces an
    // empty scene). A dangling AS descriptor — even one the shader never
    // reads because rtShadowEnabled is 0 — can hang some drivers.

    // Ensure the instance buffer can hold N records (min 1 so the buffer
    // is always valid even for an empty scene). Each instance is
    // VkAccelerationStructureInstanceKHR (64 bytes).
    const size_t       alloc_count = std::max<size_t>(objects_.size(), 1);
    const VkDeviceSize required = sizeof(VkAccelerationStructureInstanceKHR) * alloc_count;
    HostSlot& inst_slot = instance_ring_[rt_frame_ % kHostRing];
    if (!ensure_host_slot(inst_slot, required,
                          VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                          VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)) {
        spdlog::error("VulkanRtScene: instance buffer allocation failed"); return;
    }

    // Fill the instance records.
    auto* dst = static_cast<VkAccelerationStructureInstanceKHR*>(inst_slot.mapped);
    uint32_t written = 0;
    for (const Object& o : objects_) {
        if (o.blas == 0) continue;
        const DrawItem& d = items[o.draw];

        // Built in ordinary memory, then stored whole. This used to assign the
        // fields one by one straight into `dst` -- mapped, host-coherent
        // memory, which is uncached or write-combined -- and four of them are
        // BITFIELDS (instanceCustomIndex:24 + mask:8, the SBT offset:24 +
        // flags:8). Assigning a bitfield is a read-modify-write, so every
        // instance READ from GPU-mapped memory several times, each read a
        // full round trip that write-combining cannot hide. At 15k instances
        // that was 8 ms a frame -- the whole of rt_scene_update -- to write
        // 1 MB. The neighbouring instance-data loop builds a local struct and
        // stores it whole, and took 0.18 ms for the same count.
        VkAccelerationStructureInstanceKHR inst{};
        // 3x4 row-major transform: write the model matrix's top three rows.
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 4; ++col) {
                inst.transform.matrix[row][col] = d.model[col][row];
            }
        }
        inst.instanceCustomIndex                    = o.record;   // + the geometry a ray hits
        inst.mask                                   = 0xFF;
        inst.instanceShaderBindingTableRecordOffset = 0;
        inst.flags                                  = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        inst.accelerationStructureReference         = o.blas;
        std::memcpy(&dst[written], &inst, sizeof inst);   // stores only, never a load
        ++written;
    }
    last_instance_count_ = written;
    // NOTE: do NOT early-out on written == 0 — we still build an empty
    // (but valid) TLAS so the descriptor binding never dangles.

    const VkDeviceAddress inst_addr = buffer_device_address(inst_slot.buffer);

    VkAccelerationStructureGeometryInstancesDataKHR insts{};
    insts.sType                  = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    insts.data.deviceAddress     = inst_addr;

    VkAccelerationStructureGeometryKHR geom{};
    geom.sType                   = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    geom.geometryType            = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    geom.geometry.instances      = insts;

    VkAccelerationStructureBuildGeometryInfoKHR build{};
    build.sType                  = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    build.type                   = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    build.flags                  = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    build.mode                   = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    build.geometryCount          = 1;
    build.pGeometries            = &geom;

    VkAccelerationStructureBuildSizesInfoKHR size_info{};
    size_info.sType              = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    fns_->getAccelerationStructureBuildSizes(
        vk, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
        &build, &written, &size_info);

    // Only destroy + recreate the TLAS if the required size exceeds our
    // current allocation. Steady-state frames reuse the same buffer +
    // handle, which is both fast and safe (no use-after-free races with
    // descriptor sets still pointing at the old handle).
    if (tlas_.handle == VK_NULL_HANDLE ||
        size_info.accelerationStructureSize > tlas_capacity_) {
        // The frame in flight may still be tracing rays through the old TLAS,
        // through a descriptor set that is about to be rewritten with the new
        // handle. Growth is rare (a scene gaining instances, mostly while a
        // project loads), so drain the GPU rather than track the old one.
        const VkAccelerationStructureKHR old_handle = tlas_.handle;
        if (tlas_.handle != VK_NULL_HANDLE) vkDeviceWaitIdle(vk);
        tlas_.destroy(vk, fns_);
        ++tlas_generation_;
        // Allocate with 2x headroom so we don't reallocate on every
        // small instance-count change. Matches the scratch/instance
        // buffer growth policy.
        tlas_capacity_ = align(size_info.accelerationStructureSize * 2, 256);
        if (!create_buffer(tlas_capacity_,
                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                           VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                           tlas_.buffer, tlas_.memory)) {
            spdlog::error("VulkanRtScene: TLAS buffer allocation failed"); return;
        }
        VkAccelerationStructureCreateInfoKHR ci{};
        ci.sType   = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        ci.buffer  = tlas_.buffer;
        // The FULL capacity, not this frame's required size.
        //
        // The reuse test above asks whether the new build fits in
        // `tlas_capacity_` — the buffer's size, allocated with 2x headroom so a
        // small change in instance count does not reallocate. But the
        // acceleration STRUCTURE used to be created with only the size the
        // instance count needed at that moment, so the headroom was never
        // usable: as soon as the scene gained instances the build overflowed a
        // structure the driver had been told was smaller. That writes past the
        // structure's declared size, which is memory corruption, which loses
        // the device — a white window and no crash.
        //
        // It surfaces while a project loads, because meshes stream in
        // asynchronously and every one that arrives adds TLAS instances after
        // the first build has already sized the structure.
        ci.size    = tlas_capacity_;
        ci.type    = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
        if (fns_->createAccelerationStructure(vk, &ci, nullptr, &tlas_.handle) != VK_SUCCESS) {
            spdlog::error("VulkanRtScene: createAccelerationStructure(TLAS) failed");
            return;
        }
        VkAccelerationStructureDeviceAddressInfoKHR addr_info{};
        addr_info.sType                = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
        addr_info.accelerationStructure = tlas_.handle;
        tlas_.device_address = fns_->getAccelerationStructureDeviceAddress(vk, &addr_info);
        spdlog::info("[rt] TLAS (re)created for {} instances (generation {}){}", written, tlas_generation_,
                     old_handle != VK_NULL_HANDLE && old_handle == tlas_.handle
                         ? " -- the driver gave it the old one's handle value" : "");
    }

    if (!ensure_scratch(size_info.buildScratchSize)) return;

    build.dstAccelerationStructure  = tlas_.handle;
    build.scratchData.deviceAddress = scratch_address_;

    VkAccelerationStructureBuildRangeInfoKHR range{};
    range.primitiveCount = written;
    const VkAccelerationStructureBuildRangeInfoKHR* p_range = &range;
    fns_->cmdBuildAccelerationStructures(cmd, 1, &build, &p_range);
    tlas_build_ok_ = true;

    // Make the TLAS visible to subsequent ray queries in fragment / compute.
    VkMemoryBarrier mb{};
    mb.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    mb.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    mb.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
    vkCmdPipelineBarrier(cmd,
                         VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 1, &mb, 0, nullptr, 0, nullptr);
}

// ---- Public entry ---------------------------------------------------------

namespace {
// Matches the std430 layout of RtInstanceData in ssr_rt.comp. 64 bytes.
struct RtInstanceDataGpu {
    uint64_t vbo_addr;
    uint64_t ibo_addr;
    float    base_color[4];
    float    metallic;
    float    roughness;
    // Element counts for the two buffers above, so the shader can bounds-check
    // before it dereferences them. These reuse the old pad0/pad1 slots, so the
    // struct is unchanged at 64 bytes. Zero means "do not read" -- the shader
    // treats a zero count as a failed check, so a mesh we could not measure
    // degrades to flat shading instead of reading unknown memory.
    uint32_t index_count;
    uint32_t vertex_count;
    float    emissive[4];     // [3]: 1 when the corners have colours, which lie behind the vertices;
                              // and 2 when its backs are surfaces too (two_sided.h)
};
static_assert(sizeof(RtInstanceDataGpu) == 64, "RtInstanceData layout drift");
} // namespace

void VulkanRtScene::update(VkCommandBuffer cmd, const DrawItem* items, size_t count) {
    if (device_ == nullptr || cmd == VK_NULL_HANDLE) return;

    // Draws that cast no shadow (muzzle flashes, tracers, foliage set not to)
    // stay out of the ray-traced scene: its shadows, reflections and AO.
    if (std::any_of(items, items + count, [](const DrawItem& d) { return !d.casts_shadow; })) {
        casting_.clear();
        for (size_t i = 0; i < count; ++i)
            if (items[i].casts_shadow) casting_.push_back(items[i]);
        items = casting_.data();
        count = casting_.size();
    }

    // Reclaim scratch buffers retired by a mid-frame growth, once no frame that
    // could reference them is still in flight. The grace is generous because a
    // scratch buffer is a few hundred KB and a use-after-free here costs the
    // whole device.
    ++rt_frame_;
    constexpr uint32_t kScratchRetireFrames = 8;
    if (!retired_blas_.empty() && rt_frame_ > kScratchRetireFrames) {
        const uint32_t cutoff = rt_frame_ - kScratchRetireFrames;
        for (auto it = retired_blas_.begin(); it != retired_blas_.end();) {
            if (it->frame <= cutoff) {
                it->blas.destroy(device_->get_device(), fns_);
                it = retired_blas_.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!retired_scratch_.empty() && rt_frame_ > kScratchRetireFrames) {
        const uint32_t cutoff = rt_frame_ - kScratchRetireFrames;
        for (auto it = retired_scratch_.begin(); it != retired_scratch_.end();) {
            if (it->frame <= cutoff) {
                destroy_buffer(it->buffer, it->memory);
                it = retired_scratch_.erase(it);
            } else {
                ++it;
            }
        }
    }

    // Nothing changed since the last build: the TLAS, the BLAS set and the
    // instance data on the GPU are exactly what this frame would build, so
    // none of it is redone (the editor passes the draws in a stable order, so
    // a moving camera alone does not count as a change). GWS_RT_FULL=1
    // rebuilds every frame regardless.
    const bool rt_full = ::gws::live::on(::gws::live::RtFull);
    last_skipped_ = false;
    if (!rt_full && have_built_ && tlas_.handle != VK_NULL_HANDLE &&
        built_from_.size() == count) {
        GWS_PROFILE_ZONE("rt.compare");
        // ~180 bytes read per draw (the draw and its snapshot): memory-bound,
        // so it goes wide above a few thousand, each worker giving up as soon
        // as any has seen a difference.
        std::atomic<bool> differs{false};
        auto cmp = [&](size_t b0, size_t e0) {
            for (size_t i = b0; i < e0; ++i) {
                if ((i & 255) == 0 && differs.load(std::memory_order_relaxed)) return;
                const DrawItem& d = items[i];
                const BuiltFrom& b = built_from_[i];
                if (!(d.mesh == b.mesh && d.submesh_index == b.part && d.material == b.material && d.model == b.model &&
                      (d.mesh == nullptr || d.mesh->get_vertex_buffer() == b.vbo))) {
                    differs.store(true, std::memory_order_relaxed);
                    return;
                }
            }
        };
        auto& js = gws::jobs::JobSystem::instance();
        if (js.initialized() && count >= 4096)
            js.parallel_for(0, count, [&cmp](size_t b0, size_t e0) { cmp(b0, e0); });
        else
            cmp(0, count);
        if (!differs.load()) {
            last_skipped_ = true;
            return;
        }
    }
    have_built_ = false;   // set again only once this frame's build completes
    last_record_count_ = 0;

    // Order this frame's builds after the previous frame's use of the same
    // memory. The TLAS is rebuilt IN PLACE and every build shares one scratch
    // buffer, while the frame before -- two are in flight -- may still be
    // tracing rays through the TLAS (lighting, reflections, AO, DDGI) or still
    // building it. Without this the rebuild could overwrite a structure rays
    // were walking, which is how identical runs ended in different images.
    // Submission order spans command buffers on one queue, so this barrier
    // covers the previous frame's commands.
    {
        VkMemoryBarrier pre{};
        pre.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        pre.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                            VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        pre.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR |
                            VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
        vkCmdPipelineBarrier(cmd,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                             0, 1, &pre, 0, nullptr, 0, nullptr);
    }

    // This frame's objects, and a BLAS for any we haven't seen yet.
    { GWS_PROFILE_ZONE("rt.ensure_blas");
    collect_objects(items, count);
    flush_blas_builds(cmd);
    }

    // Rebuild the TLAS with this frame's instance list.
    { GWS_PROFILE_ZONE("rt.rebuild_tlas");
    rebuild_tlas(cmd, items);
    }

    // Build the shading data SSBO (indexed by instanceCustomIndex + geometry
    // index). The RT reflection pass reads this to re-shade hit points without
    // depending on screen-space colour.
    bool instance_data_ok = records_.empty();
    if (!records_.empty()) {
        GWS_PROFILE_ZONE("rt.instance_data");
        VkDevice vk = device_->get_device();
        const VkDeviceSize required = sizeof(RtInstanceDataGpu) * records_.size();
        if (required > instance_data_capacity_) {
            // Bound through descriptor sets the frame in flight may still be
            // using; drain before replacing it (rare: the scene grew).
            if (instance_data_buffer_ != VK_NULL_HANDLE) vkDeviceWaitIdle(vk);
            destroy_buffer(instance_data_buffer_, instance_data_memory_);
            instance_data_capacity_ = align(required * 2, 256);
            if (!create_buffer(instance_data_capacity_,
                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                               VK_BUFFER_USAGE_TRANSFER_SRC_BIT |   // model_check reads it back
                               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                               instance_data_buffer_, instance_data_memory_))
                instance_data_capacity_ = 0;
        }
        HostSlot& staging = instance_data_staging_[rt_frame_ % kHostRing];
        if (instance_data_buffer_ != VK_NULL_HANDLE &&
            ensure_host_slot(staging, required, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) {
            auto* dst = static_cast<RtInstanceDataGpu*>(staging.mapped);
            for (const Object& o : objects_)
            for (uint32_t i = o.record; i < o.record + o.parts; ++i) {
                RtInstanceDataGpu d{};
                const Part&     part = records_[i].part;
                const DrawItem& it   = items[records_[i].draw];
                d.vbo_addr = o.mesh->vertices;
                d.ibo_addr = o.mesh->indices + VkDeviceSize{part.index_offset} * sizeof(uint32_t);
                // Publish the extents the shader validates against. These
                // describe the SAME snapshot of the mesh as the addresses
                // on the line above, which is the property that makes the
                // check meaningful.
                d.index_count  = part.index_count;
                d.vertex_count = it.mesh->vertex_count();
                d.emissive[3]  = it.mesh->has_colors() ? 1.0f : 0.0f;
                if (it.material != nullptr) {
                    const auto& p = it.material->params();
                    d.base_color[0] = p.base_color_factor.x;
                    d.base_color[1] = p.base_color_factor.y;
                    d.base_color[2] = p.base_color_factor.z;
                    d.base_color[3] = p.base_color_factor.w;
                    d.metallic      = p.metallic_factor;
                    d.roughness     = p.roughness_factor;
                    d.emissive[0]   = p.emissive_factor.x;
                    d.emissive[1]   = p.emissive_factor.y;
                    d.emissive[2]   = p.emissive_factor.z;
                    const auto& parts = it.mesh->submeshes();
                    if (it.submesh_index < parts.size() && shows_backs(p, parts[it.submesh_index])) d.emissive[3] += 2.0f;
                } else {
                    d.base_color[0] = d.base_color[1] = d.base_color[2] = d.base_color[3] = 1.0f;
                }
                dst[i] = d;
            }
            // Into the stable SSBO, after the previous frame's shader reads of
            // it and before this frame's.
            VkMemoryBarrier before{};
            before.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            before.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
            before.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd,
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
            VkBufferCopy region{};
            region.size = required;
            vkCmdCopyBuffer(cmd, staging.buffer, instance_data_buffer_, 1, &region);
            VkMemoryBarrier after{};
            after.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            after.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 0, 1, &after, 0, nullptr, 0, nullptr);
            instance_data_ok = true;
        }
    }

    // Remember what the GPU now holds -- only when all of it was built, so a
    // failed allocation is retried next frame rather than skipped forever.
    if (tlas_build_ok_ && instance_data_ok) {
        last_record_count_ = static_cast<uint32_t>(records_.size());
        built_from_.resize(count);
        for (size_t i = 0; i < count; ++i) {
            const DrawItem& d = items[i];
            built_from_[i] = BuiltFrom{d.mesh, d.material,
                                       d.mesh ? d.mesh->get_vertex_buffer() : VK_NULL_HANDLE,
                                       d.submesh_index, d.model};
        }
        have_built_ = true;
    }
}

} // namespace gws::renderer::gpu
