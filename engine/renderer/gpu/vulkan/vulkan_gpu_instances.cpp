/**
 * @file vulkan_gpu_instances.cpp
 * @brief GPU-culled instances (0.9.14; foliage plan phase 1). See the header.
 */

#include "vulkan_gpu_instances.h"
#include "vulkan_device.h"
#include "vulkan_scene_mesh.h"
#include "camera_depth.h"
#include "gpu_instances_cull_spirv.h"
#include "vk_mem_alloc.h"

#include <spdlog/spdlog.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "profiler/profiler.h"

namespace gws::renderer::gpu {

namespace {

constexpr VkDeviceSize kUploadBudget = 8ull << 20;   // instance bytes uploaded a frame, at most
constexpr uint64_t     kEvictAfter   = 240;          // frames a batch stays unused before another may have its place
constexpr uint32_t     kViewWords    = 34;           // vec4 before the prototypes: the views, what is where, the occlusion

// The four side planes of a view-projection (inside when dot(n,p)+w >= -r).
// Near and far are left out on purpose: distance is tested separately, and the
// side planes alone already reject what is behind a perspective camera.
void side_planes(const glm::mat4& m, glm::vec4* out) {
    const glm::vec4 r0(m[0][0], m[1][0], m[2][0], m[3][0]);
    const glm::vec4 r1(m[0][1], m[1][1], m[2][1], m[3][1]);
    const glm::vec4 r3(m[0][3], m[1][3], m[2][3], m[3][3]);
    const glm::vec4 p[4] = {r3 + r0, r3 - r0, r3 + r1, r3 - r1};
    for (int i = 0; i < 4; ++i) {
        const float l = glm::length(glm::vec3(p[i]));
        out[i] = l > 1e-8f ? p[i] / l : glm::vec4(0.0f, 0.0f, 0.0f, 1e30f);
    }
    out[4] = out[5] = glm::vec4(0.0f, 0.0f, 0.0f, 1e30f);   // always inside
}

float bits(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }

} // namespace

GpuInstance GpuInstance::make(const glm::mat4& m, uint32_t prototype, float thin_random, float scale,
                              uint32_t first_placement) {
    GpuInstance g;
    g.r0 = glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]);
    g.r1 = glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]);
    g.r2 = glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]);
    g.info = glm::vec4(bits(prototype), thin_random, scale, bits(first_placement));
    return g;
}

void GpuInstances::push_constants(const glm::mat4& view_proj, const Bucket& b, uint32_t base, glm::mat4 out[2]) {
    out[0] = view_proj;
    out[1] = b.local;
    // In the affine matrix's unused w row; the shaders read them back and zero them.
    out[1][0][3] = bits(base);
    out[1][1][3] = bits(b.repeat);
    out[1][2][3] = bits(b.placement_offset);
}

void GpuInstances::set_placements(const std::vector<glm::mat4>& p, uint64_t version,
                                  const std::vector<glm::vec4>* data) {
    if (version == placements_version_) return;
    placements_version_ = version;
    pending_placements_.clear();
    pending_placements_.reserve(p.size() * 4);
    for (size_t i = 0; i < p.size(); ++i) {
        const glm::mat4& m = p[i];
        pending_placements_.push_back(glm::vec4(m[0][0], m[1][0], m[2][0], m[3][0]));
        pending_placements_.push_back(glm::vec4(m[0][1], m[1][1], m[2][1], m[3][1]));
        pending_placements_.push_back(glm::vec4(m[0][2], m[1][2], m[2][2], m[3][2]));
        pending_placements_.push_back(data && i < data->size() ? (*data)[i] : glm::vec4(0.0f));
    }
    if (pending_placements_.empty()) pending_placements_.push_back(glm::vec4(0.0f));   // still uploads
}

std::unique_ptr<GpuInstances> GpuInstances::create(VulkanDevice* device) {
    GWS_PROFILE_ZONE("GpuInstances::create");
    if (!device) return nullptr;
    std::unique_ptr<GpuInstances> g(new GpuInstances(device));
    if (!g->init()) return nullptr;
    return g;
}

bool GpuInstances::make_buffer(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage, bool host) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = std::max<VkDeviceSize>(size, 256);
    bi.usage = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo ai{};
    VmaAllocationInfo info{};
    if (host) {
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
        ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    } else {
        ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    }
    VkBuffer buf = VK_NULL_HANDLE;
    VmaAllocation alloc = nullptr;
    if (vmaCreateBuffer(device_->allocator(), &bi, &ai, &buf, &alloc, &info) != VK_SUCCESS) {
        spdlog::error("GpuInstances: a buffer of {} bytes could not be made", bi.size);
        return false;
    }
    b.buf = buf; b.alloc = alloc; b.mapped = host ? info.pMappedData : nullptr; b.size = bi.size;
    return true;
}

void GpuInstances::free_buffer(Buffer& b) {
    if (b.buf) vmaDestroyBuffer(device_->allocator(), b.buf, b.alloc);
    b = Buffer{};
}

bool GpuInstances::init() {
    VkDevice vk = device_->get_device();
    // Cull set: pool, visible, commands, tables. Draw set: pool, visible.
    VkDescriptorSetLayoutBinding cb[4]{};
    for (uint32_t i = 0; i < 4; ++i) {
        cb[i].binding = i; cb[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        cb[i].descriptorCount = 1; cb[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 4; li.pBindings = cb;
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &cull_layout_) != VK_SUCCESS) return false;
    VkDescriptorSetLayoutBinding db[5]{};
    for (uint32_t i = 0; i < 5; ++i) {
        db[i].binding = i; db[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        db[i].descriptorCount = 1; db[i].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    }
    db[4].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;   // voxel records
    li.bindingCount = 5; li.pBindings = db;
    if (vkCreateDescriptorSetLayout(vk, &li, nullptr, &draw_layout_) != VK_SUCCESS) return false;

    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 9 * kSlots};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 2 * kSlots; pi.poolSizeCount = 1; pi.pPoolSizes = &ps;
    if (vkCreateDescriptorPool(vk, &pi, nullptr, &pool_desc_) != VK_SUCCESS) return false;
    for (uint32_t s = 0; s < kSlots; ++s) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool_desc_; ai.descriptorSetCount = 1;
        ai.pSetLayouts = &cull_layout_;
        if (vkAllocateDescriptorSets(vk, &ai, &cull_set_[s]) != VK_SUCCESS) return false;
        ai.pSetLayouts = &draw_layout_;
        if (vkAllocateDescriptorSets(vk, &ai, &draw_set_[s]) != VK_SUCCESS) return false;
    }

    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1; pli.pSetLayouts = &cull_layout_;
    if (vkCreatePipelineLayout(vk, &pli, nullptr, &cull_pipeline_layout_) != VK_SUCCESS) return false;
    VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smi.codeSize = kGpuInstancesCullCompSpv_size; smi.pCode = kGpuInstancesCullCompSpv;
    VkShaderModule mod = VK_NULL_HANDLE;
    if (vkCreateShaderModule(vk, &smi, nullptr, &mod) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = mod; ci.stage.pName = "main";
    ci.layout = cull_pipeline_layout_;
    const VkResult r = vkCreateComputePipelines(vk, VK_NULL_HANDLE, 1, &ci, nullptr, &cull_pipeline_);
    vkDestroyShaderModule(vk, mod, nullptr);
    if (r != VK_SUCCESS) return false;

    const VkBufferUsageFlags dst = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!make_buffer(pool_, 64 * kBlock * sizeof(GpuInstance), dst | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false)) return false;
    pool_blocks_ = 64;
    for (uint32_t b = pool_blocks_; b-- > 0;) free_blocks_.push_back(b);
    if (!make_buffer(visible_, 1 << 20, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false)) return false;
    if (!make_buffer(commands_, 1 << 16, dst | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, false)) return false;
    if (!make_buffer(tables_, 1 << 16, dst, false)) return false;
    if (!make_buffer(placements_, 1 << 12, dst, false)) return false;
    if (!make_buffer(deform_, 1 << 12, dst, false)) return false;
    if (!make_buffer(records_, 1 << 12, dst, false)) return false;
    ++buffers_gen_;
    return true;
}

GpuInstances::~GpuInstances() {
    if (!device_) return;
    VkDevice vk = device_->get_device();
    vkDeviceWaitIdle(vk);
    for (auto& d : deferred_) free_buffer(d.first);
    free_buffer(pool_); free_buffer(visible_); free_buffer(commands_); free_buffer(tables_); free_buffer(placements_); free_buffer(deform_); free_buffer(records_);
    for (auto& s : staging_) free_buffer(s);
    if (cull_pipeline_) vkDestroyPipeline(vk, cull_pipeline_, nullptr);
    if (cull_pipeline_layout_) vkDestroyPipelineLayout(vk, cull_pipeline_layout_, nullptr);
    if (pool_desc_) vkDestroyDescriptorPool(vk, pool_desc_, nullptr);
    if (cull_layout_) vkDestroyDescriptorSetLayout(vk, cull_layout_, nullptr);
    if (draw_layout_) vkDestroyDescriptorSetLayout(vk, draw_layout_, nullptr);
}

void GpuInstances::retire(Buffer& b) {
    if (b.buf) deferred_.push_back({b, frame_ + kSlots + 1});
    b = Buffer{};
}

bool GpuInstances::ensure_device(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage) {
    if (b.size >= size) return true;
    retire(b);
    VkDeviceSize n = 1 << 16;
    while (n < size) n *= 2;
    if (!make_buffer(b, n, usage, false)) return false;
    ++buffers_gen_;
    return true;
}

bool GpuInstances::ensure_staging(VkDeviceSize size) {
    Buffer& s = staging_[slot_];
    if (s.size >= size) return true;
    free_buffer(s);   // this slot's last use has completed (begin_frame's contract)
    VkDeviceSize n = 1 << 20;
    while (n < size) n *= 2;
    return make_buffer(s, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
}

void GpuInstances::clear() {
    for (auto& [k, r] : resident_)
        for (uint32_t b : r.blocks) free_blocks_.push_back(b);
    resident_.clear();
}

void GpuInstances::begin_frame(uint32_t slot, bool keep) {
    slot_ = slot % kSlots;
    ++frame_;
    if (!keep) {
        buckets_.clear();
        lod_buckets_.clear();
        protos_.clear();
        described_ = false;
    }
    used_.clear();
    uploads_.clear();
    upload_bytes_.clear();
    dispatched_ = 0;
    stats_ = Stats{};
    // Free retired buffers no frame in flight can still use.
    for (size_t i = 0; i < deferred_.size();) {
        if (deferred_[i].second <= frame_) { free_buffer(deferred_[i].first); deferred_[i] = deferred_.back(); deferred_.pop_back(); }
        else ++i;
    }
}

void GpuInstances::evict() {
    evicted_ = frame_;
    for (auto it = resident_.begin(); it != resident_.end();) {
        if (frame_ - it->second.last_used > kEvictAfter) {
            for (uint32_t b : it->second.blocks) free_blocks_.push_back(b);
            it = resident_.erase(it);
        } else ++it;
    }
}

uint32_t GpuInstances::add_bucket(const Bucket& b) {
    buckets_.push_back(b);
    return static_cast<uint32_t>(buckets_.size() - 1);
}

uint32_t GpuInstances::lod_bucket(uint32_t bucket, uint32_t lod) {
    if (lod == 0) return bucket;
    const uint64_t key = (static_cast<uint64_t>(bucket) << 32) | lod;
    auto it = lod_buckets_.find(key);
    if (it != lod_buckets_.end()) return it->second;
    Bucket b = buckets_[bucket];
    b.lod = lod;
    const uint32_t i = add_bucket(b);
    lod_buckets_[key] = i;
    return i;
}

uint32_t GpuInstances::add_prototype(const Prototype& in) {
    // A mesh with LOD tiers of its own takes them here, as Mesh::select_lod
    // would for a draw item: each prototype LOD is split where a mesh it
    // draws changes tier. Tiers authored in world units split by the
    // fraction of the draw distance; error-bounded ones (in units of the
    // mesh's size) by distance over scale. A LOD mixing the two splits by
    // the error-bounded tiers only (the others stay at their finest).
    Prototype p = in;
    p.lods.clear();
    const float detail = Mesh::lod_distance_scale();
    for (const Lod& L : in.lods) {
        std::vector<float> cuts;
        bool per_scale = false, any = false;
        for (const auto& [b, shadow] : L.draws) {
            if (b >= buckets_.size() || !buckets_[b].mesh) continue;
            const Mesh& m = *buckets_[b].mesh;
            const auto& subs = m.submeshes();
            if (buckets_[b].submesh >= subs.size() || subs[buckets_[b].submesh].lods.size() <= 1) continue;
            if (m.lod_error_bounded() && !per_scale) { per_scale = true; cuts.clear(); }
            else if (!m.lod_error_bounded() && per_scale) continue;
            any = true;
            const auto& lods = subs[buckets_[b].submesh].lods;
            for (size_t i = 1; i < lods.size(); ++i)
                cuts.push_back(per_scale ? lods[i].distance_threshold * detail
                                         : lods[i].distance_threshold * detail / std::max(in.draw_distance, 1e-3f));
        }
        if (!any) { p.lods.push_back(L); continue; }
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
        float from = 0.0f;
        for (size_t c = 0; c <= cuts.size(); ++c) {
            const float until = c < cuts.size() ? cuts[c] : 1e30f;
            Lod sub;
            sub.until_fraction  = per_scale ? L.until_fraction  : std::min(L.until_fraction, until);
            sub.until_per_scale = per_scale ? std::min(L.until_per_scale, until) : L.until_per_scale;
            const float at = c == 0 ? 0.0f : from;   // the start of this band, as select_lod sees it
            for (const auto& [b, shadow] : L.draws) {
                uint32_t tier = 0;
                if (b < buckets_.size() && buckets_[b].mesh && buckets_[b].mesh->lod_error_bounded() == per_scale) {
                    const auto& subs = buckets_[b].mesh->submeshes();
                    if (buckets_[b].submesh < subs.size()) {
                        const auto& lods = subs[buckets_[b].submesh].lods;
                        const float d = per_scale ? at / std::max(detail, 1e-3f)
                                                  : at * std::max(in.draw_distance, 1e-3f) / std::max(detail, 1e-3f);
                        for (size_t i = lods.size(); i-- > 1;)
                            if (d * 1.0001f >= lods[i].distance_threshold) { tier = static_cast<uint32_t>(i); break; }
                    }
                }
                sub.draws.push_back({lod_bucket(b, tier), shadow});
            }
            p.lods.push_back(std::move(sub));
            from = until;
            if ((per_scale ? L.until_per_scale : L.until_fraction) <= until) break;   // the rest lies past this LOD
        }
    }
    protos_.push_back(std::move(p));
    return static_cast<uint32_t>(protos_.size() - 1);
}

bool GpuInstances::use(const void* key, uint64_t version) {
    auto it = resident_.find(key);
    if (it == resident_.end()) return false;
    if (it->second.version != version) {
        for (uint32_t b : it->second.blocks) free_blocks_.push_back(b);
        resident_.erase(it);
        return false;
    }
    if (it->second.last_used != frame_) {
        it->second.last_used = frame_;
        used_.push_back(&it->second);
    }
    return true;
}

uint32_t GpuInstances::take_block() {
    if (free_blocks_.empty() && evicted_ != frame_) evict();
    if (free_blocks_.empty()) {
        // Grow the pool: the copy of the old contents is recorded in record_cull.
        const uint32_t old_blocks = pool_blocks_;
        const uint32_t new_blocks = std::max(old_blocks * 2, 64u);
        Buffer bigger;
        if (!make_buffer(bigger, static_cast<VkDeviceSize>(new_blocks) * kBlock * sizeof(GpuInstance),
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false))
            return UINT32_MAX;
        if (pending_copy_.buf == VK_NULL_HANDLE) {
            pending_copy_ = pool_;            // copied from, then retired
            pending_copy_size_ = static_cast<VkDeviceSize>(old_blocks) * kBlock * sizeof(GpuInstance);
        } else {
            retire(pool_);                    // grew twice this frame: the first copy source still holds the data
        }
        pool_ = bigger;
        pool_blocks_ = new_blocks;
        for (uint32_t b = new_blocks; b-- > old_blocks;) free_blocks_.push_back(b);
        ++buffers_gen_;
    }
    const uint32_t b = free_blocks_.back();
    free_blocks_.pop_back();
    return b;
}

bool GpuInstances::add(const void* key, uint64_t version, const GpuInstance* data, uint32_t count) {
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(count) * sizeof(GpuInstance);
    if (!upload_bytes_.empty() && upload_bytes_.size() + bytes > kUploadBudget) {
        stats_.upload_limited = true;
        return false;
    }
    Resident r;
    r.version = version;
    r.last_used = frame_;
    for (uint32_t first = 0; first < count; first += kBlock) {
        const uint32_t b = take_block();
        if (b == UINT32_MAX) {
            for (uint32_t x : r.blocks) free_blocks_.push_back(x);
            return false;
        }
        const uint32_t n = std::min(kBlock, count - first);
        r.blocks.push_back(b);
        r.counts.push_back(n);
        uploads_.push_back({b, static_cast<VkDeviceSize>(upload_bytes_.size()), n});
        const auto* src = reinterpret_cast<const uint8_t*>(data + first);
        upload_bytes_.insert(upload_bytes_.end(), src, src + n * sizeof(GpuInstance));
        ++stats_.uploaded_blocks;
    }
    std::vector<uint32_t> per(protos_.size() + 1, 0);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t p; std::memcpy(&p, &data[i].info.x, 4);
        if (p >= per.size()) per.resize(p + 1, 0);
        ++per[p];
    }
    for (uint32_t p = 0; p < per.size(); ++p)
        if (per[p]) r.protos.push_back({p, per[p]});
    auto& slot = resident_[key];
    slot = std::move(r);
    used_.push_back(&slot);
    return true;
}

uint32_t GpuInstances::base(uint32_t view, uint32_t i) const {
    const size_t k = static_cast<size_t>(view) * buckets_.size() + i;
    return k < bases_.size() ? bases_[k] : UINT32_MAX;
}

void GpuInstances::describe() {
    const uint32_t nb = static_cast<uint32_t>(buckets_.size());
    std::vector<glm::vec4> lods, entries;
    std::vector<uint32_t>  seen(nb, UINT32_MAX);   // bucket -> where it is in draws_of_, if this prototype has it already
    about_.clear();
    draws_of_.clear();
    draws_from_.assign(1, 0);
    for (const Prototype& p : protos_) {
        about_.push_back(p.sphere);
        about_.push_back(p.half_extents.x > 0.0f || p.half_extents.y > 0.0f || p.half_extents.z > 0.0f
                             ? glm::vec4(glm::vec3(p.half_extents), 0.0f)
                             : glm::vec4(glm::vec3(p.sphere.w), 0.0f));
        about_.push_back(glm::vec4(p.draw_distance, p.thin_from, bits(static_cast<uint32_t>(lods.size())),
                                   bits(static_cast<uint32_t>(p.lods.size()))));
        // A bucket listed by several LODs of one prototype still takes each
        // instance once (one LOD is chosen), so it counts once per prototype.
        const uint32_t from = draws_from_.back();
        for (const Lod& l : p.lods) {
            lods.push_back(glm::vec4(l.until_fraction, l.until_per_scale, bits(static_cast<uint32_t>(entries.size())),
                                     bits(static_cast<uint32_t>(l.draws.size()))));
            for (const auto& [b, views] : l.draws) {
                entries.push_back(glm::vec4(bits(b), bits(static_cast<uint32_t>(views)),
                                            bits(b < nb ? std::max(buckets_[b].repeat, 1u) : 1u), 0.0f));
                if (b >= nb) continue;
                if (seen[b] == UINT32_MAX || seen[b] < from) {
                    seen[b] = static_cast<uint32_t>(draws_of_.size());
                    draws_of_.push_back({b, false, false});
                }
                Draws& d = draws_of_[seen[b]];
                d.camera = d.camera || views != Lod::kShadowOnly;
                d.light = d.light || views != Lod::kCameraOnly;
            }
        }
        draws_from_.push_back(static_cast<uint32_t>(draws_of_.size()));
    }
    about_lods_ = static_cast<uint32_t>(about_.size());
    about_.insert(about_.end(), lods.begin(), lods.end());
    about_entries_ = static_cast<uint32_t>(about_.size());
    about_.insert(about_.end(), entries.begin(), entries.end());
    plain_.assign(nb, VkDrawIndexedIndirectCommand{});
    for (uint32_t b = 0; b < nb; ++b) {
        const Bucket& bk = buckets_[b];
        if (!bk.mesh) continue;
        const auto& subs = bk.mesh->submeshes();
        if (bk.submesh >= subs.size() || subs[bk.submesh].lods.empty()) continue;
        const auto& lod = subs[bk.submesh].lods[std::min<size_t>(bk.lod, subs[bk.submesh].lods.size() - 1)];
        plain_[b].indexCount = lod.index_count;
        plain_[b].firstIndex = lod.index_offset;
    }
    described_ = true;
}

void GpuInstances::record_cull(VkCommandBuffer cmd, const glm::mat4& cam_view_proj, const glm::vec3& cam_pos,
                               const std::array<const glm::mat4*, kSunMaps>& lights, const Occlusion* occlusion) {
    const uint32_t nb = static_cast<uint32_t>(buckets_.size());
    stats_.buckets = nb;
    stats_.resident_blocks = pool_blocks_ - static_cast<uint32_t>(free_blocks_.size());
    bases_.assign(static_cast<size_t>(nb) * kViews, UINT32_MAX);
    if (nb == 0 || used_.empty()) return;

    if (!described_) describe();

    // How many instances each bucket could receive, per view: the most that
    // can land in a bucket is every instance of every prototype drawing it.
    proto_count_.assign(protos_.size(), 0);
    uint32_t blocks = 0;
    for (const Resident* r : used_) {
        blocks += static_cast<uint32_t>(r->blocks.size());
        for (const auto& [p, n] : r->protos)
            if (p < proto_count_.size()) proto_count_[p] += n;
    }
    cap_.assign(static_cast<size_t>(nb) * kViews, 0);
    for (size_t p = 0; p < protos_.size(); ++p) {
        if (!proto_count_[p]) continue;
        for (uint32_t i = draws_from_[p]; i < draws_from_[p + 1]; ++i) {
            const Draws& d = draws_of_[i];
            if (d.camera) cap_[d.bucket] += proto_count_[p];
            for (uint32_t k = 0; d.light && k < kSunMaps; ++k)
                if (lights[k]) cap_[static_cast<size_t>(nb) * (1 + k) + d.bucket] += proto_count_[p];
        }
    }
    uint32_t total = 0;
    for (size_t k = 0; k < cap_.size(); ++k) {
        if (!cap_[k]) continue;
        bases_[k] = total;
        total += cap_[k];
    }
    stats_.visible_capacity = total;
    if (total == 0 && uploads_.empty()) return;   // (what was given goes to the card in any case)

    // Tables.
    std::vector<glm::vec4>& t = tables_now_;
    t.assign(kViewWords, glm::vec4(0.0f));
    side_planes(cam_view_proj, &t[0]);
    uint32_t drawn = 0;   // one bit for each of the sun's maps
    for (uint32_t k = 0; k < kSunMaps; ++k)
        if (lights[k]) side_planes(*lights[k], &t[6 + 6 * k]), drawn |= 1u << k;
    t[24] = glm::vec4(cam_pos, bits(drawn));
    const uint32_t protos_base = static_cast<uint32_t>(t.size());
    const uint32_t lods_base = protos_base + about_lods_, entries_base = protos_base + about_entries_;
    t.insert(t.end(), about_.begin(), about_.end());
    const uint32_t blocks_base = static_cast<uint32_t>(t.size());
    for (const Resident* r : used_)
        for (size_t i = 0; i < r->blocks.size(); ++i)
            t.push_back(glm::vec4(bits(r->blocks[i] * kBlock), bits(r->counts[i]), 0.0f, 0.0f));
    const uint32_t bases_base = static_cast<uint32_t>(t.size());
    for (size_t k = 0; k < bases_.size(); k += 4) {
        glm::vec4 v(0.0f);
        for (size_t j = 0; j < 4 && k + j < bases_.size(); ++j)
            v[static_cast<int>(j)] = bits(bases_[k + j] == UINT32_MAX ? 0u : bases_[k + j]);
        t.push_back(v);
    }
    t[25] = glm::vec4(bits(nb), bits(protos_base), bits(lods_base), bits(entries_base));
    t[26] = glm::vec4(bits(blocks_base), bits(bases_base), shadow_reach_.x, shadow_reach_.y);
    // Occlusion: t[27] {on, width, height, first depth row}, t[28..31] its view-projection,
    // t[32..33] how the camera has moved since.
    if (occlusion && occlusion->depth && occlusion->width && occlusion->height) {
        const uint32_t depth_base = static_cast<uint32_t>(t.size());
        const size_t n = static_cast<size_t>(occlusion->width) * occlusion->height;
        t.resize(t.size() + (n + 3) / 4, glm::vec4(kFarDepth));
        std::memcpy(&t[depth_base], occlusion->depth, n * sizeof(float));
        t[27] = glm::vec4(bits(1u), bits(occlusion->width), bits(occlusion->height), bits(depth_base));
        for (int c = 0; c < 4; ++c) t[28 + c] = occlusion->view_proj[c];
        const HzbMoved& m = occlusion->moved;
        t[32] = glm::vec4(m.by, m.any ? 1.0f : 0.0f);
        t[33] = glm::vec4(m.a, m.b, m.lens);
        stats_.occlusion = true;
    }

    // Indirect commands, instance counts zero; a view a bucket can't draw in
    // keeps index count zero too.
    std::vector<VkDrawIndexedIndirectCommand> cmds(static_cast<size_t>(nb) * kViews);
    for (uint32_t v = 0; v < kViews; ++v)
        for (uint32_t b = 0; b < nb; ++b) {
            uint32_t& base = bases_[v * nb + b];
            if (base == UINT32_MAX) continue;
            if (plain_[b].indexCount) cmds[v * nb + b] = plain_[b];
            else                      base = UINT32_MAX;
        }

    // Buffers big enough, staging filled.
    const VkBufferUsageFlags dst = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const VkDeviceSize t_bytes = t.size() * sizeof(glm::vec4);
    const VkDeviceSize c_bytes = cmds.size() * sizeof(VkDrawIndexedIndirectCommand);
    if (!ensure_device(tables_, t_bytes, dst) ||
        !ensure_device(commands_, c_bytes, dst | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT) ||
        !ensure_device(visible_, static_cast<VkDeviceSize>(total) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
        !ensure_device(placements_, pending_placements_.size() * sizeof(glm::vec4), dst) ||
        !ensure_device(deform_, (kDeformFrame + pending_bones_.size()) * sizeof(glm::vec4), dst) ||
        !ensure_device(records_, pending_records_.size() * sizeof(uint32_t), dst)) {
        bases_.assign(bases_.size(), UINT32_MAX);
        return;
    }
    const VkDeviceSize up_off = (t_bytes + c_bytes + 255) & ~VkDeviceSize(255);
    const VkDeviceSize pl_off = (up_off + upload_bytes_.size() + 255) & ~VkDeviceSize(255);
    const VkDeviceSize pl_bytes = pending_placements_.size() * sizeof(glm::vec4);
    const VkDeviceSize df_off = (pl_off + pl_bytes + 255) & ~VkDeviceSize(255);
    const VkDeviceSize df_bytes = (kDeformFrame + pending_bones_.size()) * sizeof(glm::vec4);
    const VkDeviceSize rc_off = (df_off + df_bytes + 255) & ~VkDeviceSize(255);
    const VkDeviceSize rc_bytes = pending_records_.size() * sizeof(uint32_t);
    if (!ensure_staging(rc_off + rc_bytes)) { bases_.assign(bases_.size(), UINT32_MAX); return; }
    auto* st = static_cast<uint8_t*>(staging_[slot_].mapped);
    std::memcpy(st, t.data(), t_bytes);
    std::memcpy(st + t_bytes, cmds.data(), c_bytes);
    if (!upload_bytes_.empty()) std::memcpy(st + up_off, upload_bytes_.data(), upload_bytes_.size());
    if (pl_bytes) std::memcpy(st + pl_off, pending_placements_.data(), pl_bytes);
    std::memcpy(st + df_off, deform_frame_, sizeof deform_frame_);
    if (!pending_bones_.empty())
        std::memcpy(st + df_off + sizeof deform_frame_, pending_bones_.data(), pending_bones_.size() * sizeof(glm::vec4));
    if (rc_bytes) std::memcpy(st + rc_off, pending_records_.data(), rc_bytes);
    vmaFlushAllocation(device_->allocator(), staging_[slot_].alloc, 0, VK_WHOLE_SIZE);

    if (set_gen_[slot_] != buffers_gen_) {
        VkDescriptorBufferInfo bi[4] = {{pool_.buf, 0, VK_WHOLE_SIZE}, {visible_.buf, 0, VK_WHOLE_SIZE},
                                        {commands_.buf, 0, VK_WHOLE_SIZE}, {tables_.buf, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet w[9]{};
        for (uint32_t i = 0; i < 4; ++i) {
            w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET; w[i].dstSet = cull_set_[slot_];
            w[i].dstBinding = i; w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; w[i].pBufferInfo = &bi[i];
        }
        for (uint32_t i = 0; i < 2; ++i) {
            w[4 + i] = w[i];
            w[4 + i].dstSet = draw_set_[slot_];
        }
        VkDescriptorBufferInfo pi{placements_.buf, 0, VK_WHOLE_SIZE};
        w[6] = w[5];
        w[6].dstBinding = 2;
        w[6].pBufferInfo = &pi;
        VkDescriptorBufferInfo di{deform_.buf, 0, VK_WHOLE_SIZE};
        w[7] = w[5];
        w[7].dstBinding = 3;
        w[7].pBufferInfo = &di;
        VkDescriptorBufferInfo ri{records_.buf, 0, VK_WHOLE_SIZE};
        w[8] = w[5];
        w[8].dstBinding = 4;
        w[8].pBufferInfo = &ri;
        vkUpdateDescriptorSets(device_->get_device(), 9, w, 0, nullptr);
        set_gen_[slot_] = buffers_gen_;
    }

    // Last frame's draws must be done reading before these writes.
    // (Last frame's cull writes must also be visible before they're overwritten.)
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    if (pending_copy_.buf) {
        VkBufferCopy c{0, 0, pending_copy_size_};
        vkCmdCopyBuffer(cmd, pending_copy_.buf, pool_.buf, 1, &c);
        retire(pending_copy_);
        pending_copy_size_ = 0;
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
    }
    VkBufferCopy tc{0, 0, t_bytes};
    vkCmdCopyBuffer(cmd, staging_[slot_].buf, tables_.buf, 1, &tc);
    VkBufferCopy cc{t_bytes, 0, c_bytes};
    vkCmdCopyBuffer(cmd, staging_[slot_].buf, commands_.buf, 1, &cc);
    if (pl_bytes) {
        VkBufferCopy pc{pl_off, 0, pl_bytes};
        vkCmdCopyBuffer(cmd, staging_[slot_].buf, placements_.buf, 1, &pc);
        pending_placements_.clear();
    }
    {
        VkBufferCopy dc{df_off, 0, df_bytes};
        vkCmdCopyBuffer(cmd, staging_[slot_].buf, deform_.buf, 1, &dc);
        pending_bones_.clear();
    }
    if (rc_bytes) {
        VkBufferCopy rc{rc_off, 0, rc_bytes};
        vkCmdCopyBuffer(cmd, staging_[slot_].buf, records_.buf, 1, &rc);
        pending_records_.clear();
    }
    if (!uploads_.empty()) {
        std::vector<VkBufferCopy> ups;
        ups.reserve(uploads_.size());
        for (const Upload& u : uploads_)
            ups.push_back({up_off + u.staging_offset, static_cast<VkDeviceSize>(u.block) * kBlock * sizeof(GpuInstance),
                           static_cast<VkDeviceSize>(u.count) * sizeof(GpuInstance)});
        vkCmdCopyBuffer(cmd, staging_[slot_].buf, pool_.buf, static_cast<uint32_t>(ups.size()), ups.data());
    }
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cull_pipeline_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cull_pipeline_layout_, 0, 1, &cull_set_[slot_], 0, nullptr);
    vkCmdDispatch(cmd, blocks, 1, 1);
    dispatched_ = blocks;
    stats_.dispatched_blocks = blocks;

    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_SHADER_BIT |
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

} // namespace gws::renderer::gpu
