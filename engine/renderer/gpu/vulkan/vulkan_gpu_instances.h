#pragma once
/**
 * @file vulkan_gpu_instances.h
 * @brief GPU-culled instances (0.9.14; foliage plan phase 1).
 *
 * Large numbers of small repeated things -- foliage first -- drawn without a
 * CPU draw item each. The instances live in a GPU pool, uploaded once and kept
 * while they stay in use; every frame a compute pass tests each one (distance,
 * the camera's frustum, the light's frustum), picks its detail level, and
 * appends it to the visible list of each draw that level makes. The G-buffer
 * and the shadow map then draw those lists with one indirect draw each.
 *
 * What the caller describes, each frame or once for as long as it stays the same
 * (begin_frame's `keep`):
 *   buckets     -- one draw: a mesh's submesh with a material, and a matrix
 *                  placing the mesh inside its instance (identity for most);
 *   prototypes  -- a kind of instance: its bounding sphere, draw distance and
 *                  detail levels, each a set of buckets (and which of them cast
 *                  shadows);
 *   batches     -- instances, each naming its prototype. A batch is kept on the
 *                  GPU under (key, version): when both match a resident batch
 *                  its data is not needed again (use() returns true).
 *
 * Frame order: begin_frame, then buckets / prototypes / batches, then
 * record_cull (outside any render pass), then the draws (draw_gpu_instances on
 * the G-buffer and shadow map, inside their passes).
 */

#include "hzb_test.h"
#include "sun_maps.h"
#include <vulkan/vulkan.h>
#include <glm/glm.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

struct VmaAllocation_T;

namespace gws::renderer::gpu {

class VulkanDevice;
class Mesh;
class Material;

/// One instance: its model matrix's first three rows and
/// info = {prototype (uint bits), thinning random [0,1), scale, first
/// placement (uint bits; for buckets that place parts, see Bucket::repeat)}.
struct GpuInstance {
    glm::vec4 r0, r1, r2;
    glm::vec4 info;
    static GpuInstance make(const glm::mat4& model, uint32_t prototype, float thin_random, float scale,
                            uint32_t first_placement = 0);
};
static_assert(sizeof(GpuInstance) == 64, "matches GpuInstance in the shaders");

class GpuInstances {
public:
    static constexpr uint32_t kBlock = 256;   // instances per pool block (one compute workgroup)
    static constexpr uint32_t kSlots = 3;     // staging copies (frames in flight)

    struct Bucket {
        const Mesh*     mesh = nullptr;
        uint32_t        submesh = 0;
        uint32_t        lod = 0;               // the mesh's own LOD to draw
        const Material* material = nullptr;
        glm::mat4       local = glm::mat4(1.0f);
        bool            double_sided = false;
        /// Placed parts (0.9.14): when not 0, each visible instance draws the
        /// mesh `repeat` times, the k-th at placement (instance's first
        /// placement + placement_offset + k) of set_placements -- one draw for
        /// a part placed many times in many instances (tree twigs on bones).
        uint32_t        repeat = 0;
        uint32_t        placement_offset = 0;
        /// Voxel bricks (0.9.15, foliage plan 3b): the mesh is a unit cube and
        /// each placement a brick whose record is in set_voxel_records; drawn
        /// by the voxel pipelines (foliage_voxel.vert/.frag) instead.
        bool            voxel = false;
    };
    struct Lod {
        float until_fraction  = 1e30f;   // of the draw distance
        float until_per_scale = 1e30f;   // distance divided by the instance's scale
        /// Views a draw is in: kCameraOnly, kBoth (casts a shadow), or
        /// kShadowOnly (a cheaper stand-in drawn only into the shadow map).
        static constexpr uint8_t kCameraOnly = 0, kBoth = 1, kShadowOnly = 2;
        std::vector<std::pair<uint32_t, uint8_t>> draws;   // bucket, views
    };
    struct Prototype {
        glm::vec4 sphere{0.0f, 0.0f, 0.0f, 1.0f};   // in the instance's space
        /// The box about the sphere's centre (xyz half sizes; zero: the
        /// sphere's own box). The occlusion test projects it, so a tight one
        /// (a wide, flat grass clump) is hidden far more often.
        glm::vec4 half_extents{0.0f};
        float draw_distance = 100.0f;
        float thin_from = 0.6f;                      // fraction where thinning starts
        std::vector<Lod> lods;
    };
    struct Stats {
        uint32_t resident_blocks = 0, dispatched_blocks = 0, uploaded_blocks = 0;
        uint32_t buckets = 0, visible_capacity = 0;
        bool     upload_limited = false;   // some batches wait for a later frame
        bool     occlusion = false;        // the camera view was tested against a depth pyramid
    };

    static std::unique_ptr<GpuInstances> create(VulkanDevice* device);
    ~GpuInstances();
    GpuInstances(const GpuInstances&) = delete;
    GpuInstances& operator=(const GpuInstances&) = delete;

    /// `slot`: the frame-in-flight index whose previous use has completed. `keep`: the
    /// buckets and prototypes of the last frame are this one's too, so are their numbers.
    void     begin_frame(uint32_t slot, bool keep = false);
    uint32_t add_bucket(const Bucket& b);
    uint32_t add_prototype(const Prototype& p);
    /// True when the batch (key, version) is resident and will be drawn; false
    /// means give it with add().
    bool     use(const void* key, uint64_t version);
    /// Uploads a batch (after use() returned false). False when this frame's
    /// upload budget is spent: it is tried again next frame.
    bool     add(const void* key, uint64_t version, const GpuInstance* data, uint32_t count);
    /// Uploads, culls and fills the indirect draws. Outside a render pass.
    /// `lights`: the sun's shadow maps drawn in this frame, null for those that are not.
    /// A furthest-depth grid of an earlier frame (an HZB mip read back) and
    /// the view-projection that frame drew with. Camera-view instances wholly
    /// behind it are dropped; anything near, off that frame's screen or
    /// covering many texels is kept (the test only ever errs toward drawing).
    struct Occlusion {
        const float* depth = nullptr;
        uint32_t     width = 0, height = 0;
        glm::mat4    view_proj{1.0f};
        HzbMoved     moved;   ///< the camera since then (hzb_test.h)
    };
    void     record_cull(VkCommandBuffer cmd, const glm::mat4& cam_view_proj, const glm::vec3& cam_pos,
                         const std::array<const glm::mat4*, kSunMaps>& lights, const Occlusion* occlusion = nullptr);

    /// For the draws (valid after record_cull). view 0: camera, then the sun's maps.
    bool     has_draws() const { return dispatched_ > 0; }
    uint32_t bucket_count() const { return static_cast<uint32_t>(buckets_.size()); }
    const Bucket& bucket(uint32_t i) const { return buckets_[i]; }
    /// The draw's start in the visible list, or UINT32_MAX when it can draw nothing.
    uint32_t base(uint32_t view, uint32_t i) const;
    VkBuffer commands() const { return commands_.buf; }
    VkDeviceSize command_offset(uint32_t view, uint32_t i) const {
        return (static_cast<VkDeviceSize>(view) * buckets_.size() + i) * sizeof(VkDrawIndexedIndirectCommand);
    }
    VkDescriptorSetLayout draw_set_layout() const { return draw_layout_; }
    VkDescriptorSet       draw_set() const { return draw_set_[slot_]; }
    /// The push constants both draw shaders take: view-projection, and the
    /// bucket's matrix with the draw's start in its unused w row.
    static void push_constants(const glm::mat4& view_proj, const Bucket& b, uint32_t base, glm::mat4 out[2]);

    /// The placements buckets with `repeat` read (part space to instance
    /// space; rotation, uniform scale, offset). Uploaded at the next
    /// record_cull when `version` differs from the last one given.
    /// Each placement is 4 vec4 in the shaders: the matrix's first three rows
    /// and `data` (zero when not given; foliage: {bone (uint bits), has bone}).
    /// How far small things cast into the shadow list (0.9.19): an instance
    /// whose bounding radius is r is put in the light view only within
    /// max(floor, r * per_radius) of the camera -- a grass clump's shadow is
    /// invisible long before a tree's. per_radius 0: no limit (the default).
    void set_shadow_reach(float per_radius, float floor) { shadow_reach_ = glm::vec2(per_radius, floor); }

    void set_placements(const std::vector<glm::mat4>& placements, uint64_t version,
                        const std::vector<glm::vec4>* data = nullptr);

    /// Draw-set binding 3, for shaders that bend what they draw (0.9.14; the
    /// foliage's tree bones): kDeformFrame vec4 of per-frame values, given
    /// every frame, then `bones` -- uploaded only when `version` changes.
    static constexpr uint32_t kDeformFrame = 20;
    void set_deform_frame(const glm::vec4* v, uint32_t n) {
        for (uint32_t i = 0; i < kDeformFrame; ++i) deform_frame_[i] = i < n ? v[i] : glm::vec4(0.0f);
        deform_frame_[0].w = bones_reach_;
    }
    void set_bones(const std::vector<glm::vec4>& bones, uint64_t version) {
        if (version == bones_version_) return;
        bones_version_ = version;
        pending_bones_ = bones;
        // How far they get from a tree's foot, so a shader can tell what cannot touch it.
        bones_reach_ = 0.0f;
        for (size_t i = 0; i + 2 < bones.size(); i += 3)
            bones_reach_ = std::max({bones_reach_, glm::length(glm::vec3(bones[i])), glm::length(glm::vec3(bones[i + 1]))});
        deform_frame_[0].w = bones_reach_;
        if (pending_bones_.empty()) pending_bones_.push_back(glm::vec4(0.0f));   // still uploads
    }

    /// Draw-set binding 4 (vertex and fragment): the voxel bricks' records
    /// (foliage_voxels.h: per brick its 64-bit mask as two words, then its
    /// voxels). Uploaded at the next record_cull when `version` changes.
    void set_voxel_records(const std::vector<uint32_t>& words, uint64_t version) {
        if (version == records_version_) return;
        records_version_ = version;
        pending_records_ = words;
        if (pending_records_.empty()) pending_records_.push_back(0u);   // still uploads
    }

    const Stats& stats() const { return stats_; }
    /// Drops every resident batch (e.g. foliage meshes were rebuilt).
    void clear();

private:
    explicit GpuInstances(VulkanDevice* device) : device_(device) {}
    bool init();

    struct Buffer {
        VkBuffer buf = VK_NULL_HANDLE;
        VmaAllocation_T* alloc = nullptr;
        void* mapped = nullptr;
        VkDeviceSize size = 0;
    };
    bool make_buffer(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage, bool host);
    void free_buffer(Buffer& b);
    void retire(Buffer& b);   // freed once no frame in flight can use it
    uint32_t lod_bucket(uint32_t bucket, uint32_t lod);   // the bucket drawing that mesh tier
    std::unordered_map<uint64_t, uint32_t> lod_buckets_;
    bool ensure_device(Buffer& b, VkDeviceSize size, VkBufferUsageFlags usage);
    bool ensure_staging(VkDeviceSize size);
    uint32_t take_block();
    void evict();             // the batches nobody has used for a while give their blocks back
    void describe();          // buckets_ and protos_ as the compute pass reads them

    struct Resident {
        std::vector<uint32_t> blocks;                         // pool block indices
        std::vector<std::pair<uint32_t, uint32_t>> protos;    // prototype, instances of it
        std::vector<uint32_t> counts;                         // per block: instances
        uint64_t version = 0;
        uint64_t last_used = 0;
    };

    VulkanDevice* device_ = nullptr;
    Buffer pool_, visible_, commands_, tables_, placements_, deform_, records_;
    std::vector<uint32_t>  pending_records_;
    uint64_t               records_version_ = UINT64_MAX;
    glm::vec4              deform_frame_[kDeformFrame]{};
    float                  bones_reach_ = 0.0f;   // the furthest end of a bone from its tree's foot
    std::vector<glm::vec4> pending_bones_;
    uint64_t               bones_version_ = UINT64_MAX;
    std::vector<glm::vec4> pending_placements_;
    uint64_t placements_version_ = UINT64_MAX;
    Buffer staging_[kSlots];
    uint32_t slot_ = 0;
    uint32_t pool_blocks_ = 0;
    std::vector<uint32_t> free_blocks_;
    std::unordered_map<const void*, Resident> resident_;
    uint64_t frame_ = 0, evicted_ = 0;

    std::vector<Bucket>    buckets_;
    std::vector<Prototype> protos_;
    // Both as the compute pass reads them, made when they are new (describe).
    bool                   described_ = false;
    std::vector<glm::vec4> about_;                      // prototypes, their LODs, the LODs' draws
    uint32_t               about_lods_ = 0, about_entries_ = 0;   // where those two begin
    struct Draws { uint32_t bucket; bool camera, light; };
    std::vector<Draws>     draws_of_;                   // each bucket a prototype can draw, once
    std::vector<uint32_t>  draws_from_;                 // prototype -> its first in draws_of_
    std::vector<VkDrawIndexedIndirectCommand> plain_;   // bucket -> its command, no instances; 0 indices: nothing to draw
    std::vector<uint32_t>  proto_count_, cap_;          // of one frame
    std::vector<glm::vec4> tables_now_;
    glm::vec2 shadow_reach_{0.0f, 0.0f};
    std::vector<const Resident*> used_;
    struct Upload { uint32_t block; VkDeviceSize staging_offset; uint32_t count; };
    std::vector<Upload>    uploads_;
    std::vector<uint8_t>   upload_bytes_;
    static constexpr uint32_t kViews = 1 + kSunMaps;
    std::vector<uint32_t>  bases_;          // kViews x buckets
    uint32_t dispatched_ = 0;
    Buffer   pending_copy_;                 // the pool before it grew, copied at record_cull
    VkDeviceSize pending_copy_size_ = 0;
    std::vector<std::pair<Buffer, uint64_t>> deferred_;   // retired buffer, frame it may be freed
    uint64_t buffers_gen_ = 0;
    uint64_t set_gen_[kSlots] = {};

    VkDescriptorSetLayout cull_layout_ = VK_NULL_HANDLE, draw_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_desc_ = VK_NULL_HANDLE;
    VkDescriptorSet       cull_set_[kSlots] = {}, draw_set_[kSlots] = {};
    VkPipelineLayout      cull_pipeline_layout_ = VK_NULL_HANDLE;
    VkPipeline            cull_pipeline_ = VK_NULL_HANDLE;
    Stats stats_;
};

} // namespace gws::renderer::gpu
