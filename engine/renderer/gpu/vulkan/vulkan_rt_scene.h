/**
 * @file vulkan_rt_scene.h
 * @brief Hardware ray-tracing scene container — owns BLAS + TLAS.
 *
 * Phase 2 of the RT rollout. This class is the thin layer between the
 * editor's per-frame `DrawItem` list and the Vulkan acceleration-structure
 * APIs. It:
 *
 *   1. Maintains a per-mesh BLAS cache. The first time a `Mesh*` is seen,
 *      a BLAS is built from its LOD-0 vertex/index data and stored.
 *   2. Each `update()` call rebuilds the TLAS from the supplied draw
 *      items: one instance for each object.
 *
 * An OBJECT is the draws of one mesh in one place, each another part of it (a
 * model has one for each of its materials). Its parts are the geometries of ONE
 * BLAS, and each has a record of its own -- where its triangles are and what
 * they are made of -- so a hit is told by the instance and the geometry:
 * record = instanceCustomIndex + geometry index. A part that is not among the
 * draws (the glass of a lens: see-through) is not in the BLAS either, so no ray
 * stops at it.
 *
 * MEMORY. Only what a ray can meet is in here (vulkan_rt_reach.h). A structure is
 * copied to one of the size it really needs some frames after it was built, one
 * that nothing used for a while is let go, and without a user of rays all of it
 * is. Whatever a frame may still use is kept until that frame is done; nobody
 * waits for it.
 */
#pragma once

#include "gpu_memory.h"

#include "vulkan_rt_reach.h"

#include <chrono>
#include <vulkan/vulkan.h>
#include <glm/glm.hpp>
#include <memory>
#include <unordered_map>
#include <vector>
#include <cstdint>

typedef struct VmaAllocator_T*  VmaAllocator;    // as vk_mem_alloc.h declares them
typedef struct VmaAllocation_T* VmaAllocation;
typedef struct VmaPool_T*       VmaPool;

namespace gws::renderer::gpu {

class VulkanDevice;
class Mesh;
class Material;
struct DrawItem;
struct VulkanRtFunctions;

/// Owned buffer + AS handle + device address. One per BLAS, one per TLAS.
struct AccelerationStructure {
    VkAccelerationStructureKHR handle  = VK_NULL_HANDLE;
    VkBuffer                   buffer  = VK_NULL_HANDLE;
    GpuMemory             memory  = VK_NULL_HANDLE;
    // A BLAS's buffer is sub-allocated from the device's VMA (0.9.36): one
    // vkAllocateMemory each cost ~0.45 ms, 118 ms for a scene's 260 meshes on
    // its first frame. Then `memory` is null and these free it.
    VmaAllocator               vma       = nullptr;
    VmaAllocation              vma_alloc = nullptr;
    VkDeviceAddress            device_address = 0;

    void destroy(VkDevice device, const VulkanRtFunctions* fns);
};

class VulkanRtScene {
public:
    /// Construct. Returns nullptr if RT is not supported on the device.
    static std::unique_ptr<VulkanRtScene> create(VulkanDevice* device);

    VulkanRtScene() = default;
    ~VulkanRtScene();
    VulkanRtScene(const VulkanRtScene&) = delete;
    VulkanRtScene& operator=(const VulkanRtScene&) = delete;

    /// Per-frame: ensure each object has a BLAS, then rebuild the TLAS with
    /// one instance per object. The TLAS becomes valid for ray queries after
    /// this call (synchronised against the downstream lighting pass via the
    /// standard render-graph barriers).
    ///
    /// @param cmd   Command buffer to record build commands into.
    /// @param items Pointer to the draw item array. The parts of a model stand
    ///              next to each other in it, as its loader lists them.
    /// @param count Number of draw items.
    /// @param reach Where this frame's rays can go; without any, the scene for
    ///              them empties itself after a while.
    void update(VkCommandBuffer cmd, const DrawItem* items, size_t count, const RtReach& reach = RtReach::all());

    /// Drop the per-mesh BLAS cache and the current TLAS. Call this when
    /// the editor swaps scenes (or otherwise destroys all the `Mesh*`
    /// objects that may be keyed into the cache) so the next `update()`
    /// rebuilds from clean state. Waits for device idle internally to
    /// guarantee no in-flight frame is still using the dropped handles.
    void clear();

    /// TLAS device address — passed to the lighting shader so `rayQueryEXT`
    /// can target the right scene. Zero before the first `update()`.
    VkDeviceAddress get_tlas_device_address() const { return tlas_.device_address; }
    VkAccelerationStructureKHR get_tlas_handle() const { return tlas_.handle; }
    /// Counts the TLAS's re-creations (it grows with the scene). A pass bound to
    /// it rebinds when this changes -- not only when the handle does: a new TLAS
    /// can come back with the old one's handle VALUE while living somewhere
    /// else, and a descriptor not rewritten then points into freed memory (every
    /// ray walks garbage; the driver resets the GPU).
    uint64_t get_tlas_generation() const { return tlas_generation_; }

    /// Number of instances (objects) written into the most recent TLAS build.
    uint32_t get_instance_count() const { return last_instance_count_; }
    /// Number of shading records that go with it: one for each part of an object.
    /// 0 while the two do not belong together (one of them could not be built).
    uint32_t get_record_count() const { return last_record_count_; }

    /// Is everything in it that belongs in it? A large scene is built over a few frames.
    bool settled() const { return !more_to_build_; }

    /// What it holds on the graphics card now.
    struct Holds {
        uint32_t     structures = 0;      // of meshes, in use or kept for a while
        VkDeviceSize structure_bytes = 0;
        uint32_t     at_first_size = 0;   // of them: not copied to their real size yet
        uint32_t     going = 0;           // replaced or let go, until no frame uses them
        VkDeviceSize other_bytes = 0;     // the scene's own structure, room for building, records
    };
    Holds holds() const;

    /// Shading data SSBO, one record for each part of an object (where its
    /// triangles are + PBR factors), indexed by the TLAS instanceCustomIndex +
    /// the geometry index. Bound by the RT reflection pass so it can re-shade
    /// hit points. Null before the first update().
    VkBuffer get_instance_data_buffer() const { return instance_data_buffer_; }

private:
    /// The triangles of one part of a mesh, at full detail.
    struct Part {
        uint32_t index_offset = 0;   // in the mesh's index buffer
        uint32_t index_count  = 0;
        bool operator==(const Part&) const = default;
    };
    /// What was built of a mesh.
    struct MeshStructures {
        // The buffer it was built from. If a Mesh* gets reused (an old mesh
        // destroyed and a new one allocated at the same address), this no longer
        // matches the mesh's, and the structures are built again.
        VkBuffer        source_vbo = VK_NULL_HANDLE;
        VkDeviceAddress vertices   = 0;
        VkDeviceAddress indices    = 0;
        // Nearly always one: the same parts of a mesh are drawn wherever it stands.
        struct Built {
            std::vector<Part>     parts;
            AccelerationStructure blas;
            VkDeviceSize          bytes = 0;
            bool                  first_size = false;   // to be copied to its real size
            uint32_t              used = 0;             // the last update that put it in the scene
            uint32_t              idle_since = 0;       // the update that no longer did; 0: it is in it
        };
        std::vector<Built> built;
    };
    /// One instance of the TLAS, and its records in records_.
    struct Object {
        uint32_t              draw   = 0;   // the first of its draws: its mesh and its place
        uint32_t              record = 0;   // the first of its records
        uint32_t              parts  = 0;   // how many
        const MeshStructures* mesh   = nullptr;
        VkDeviceAddress       blas   = 0;   // 0: not built, no instance
    };
    struct Record {
        uint32_t draw = 0;    // whose material it has
        Part     part;
    };
    std::vector<Object> objects_;   // this frame's (kept: no allocation in steady state)
    std::vector<Record> records_;

    bool initialize(VulkanDevice* device);
    /// Sorts the draws into objects_ and records_, and makes sure each object has its BLAS.
    void collect_objects(const DrawItem* items, size_t count);
    /// The BLAS of these parts of `mesh`; 0 when it cannot have one.
    VkDeviceAddress ensure_blas(const Mesh* mesh, const Record* parts, uint32_t part_count, const MeshStructures*& of);
    void destroy_structures(MeshStructures& of);
    /// Not used by anything recorded from now on: destroyed once the frames that may trace
    /// through it are done.
    void retire(const MeshStructures::Built& b);
    void retire(VkBuffer& buffer, GpuMemory& memory);
    void destroy_retired();
    /// Lets go of structures that were in no scene for a while, and of buffers nothing needed.
    void let_go_idle();
    /// Every structure and buffer, now. The card must be idle.
    void destroy_everything();
    /// Memory for a structure. The large first ones and the small ones that stay have blocks of
    /// their own, so a block is given back when its structures are gone.
    bool create_structure(VkDeviceSize size, bool first_size, AccelerationStructure& out);
    void drop_empty_pools();
    VmaPool first_pool_ = nullptr;
    VmaPool kept_pool_  = nullptr;

    // The real sizes of the structures built in one update: the card writes them after building,
    // and they are read when that frame is done.
    struct RealSizes {
        VkQueryPool           pool  = VK_NULL_HANDLE;
        uint32_t              frame = 0;
        struct Of { const Mesh* mesh; VkDeviceAddress blas; };
        std::vector<Of>           of;
        std::vector<VkDeviceSize> size;    // empty until read
    };
    std::vector<RealSizes> real_sizes_;
    void ask_real_sizes(VkCommandBuffer cmd);
    bool read_real_sizes();
    /// Copies the structures whose real size is known, and puts the copies in their place.
    void copy_to_real_size(VkCommandBuffer cmd);
    /// Records every BLAS build ensure_blas queued this frame: side by side,
    /// each in its own part of the scratch buffer, one barrier per batch.
    /// One build at a time with a barrier after each was 74 ms of GPU for a
    /// scene's first 260 structures.
    void flush_blas_builds(VkCommandBuffer cmd);
    struct PendingBlas {
        const Mesh*                                           mesh = nullptr;
        VkDeviceAddress                                       blas = 0;
        std::vector<VkAccelerationStructureGeometryKHR>       geoms;
        std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
        VkAccelerationStructureBuildGeometryInfoKHR           build{};
        VkDeviceSize                                          scratch_size = 0;
    };
    std::vector<PendingBlas> pending_blas_;
    VkDeviceSize scratch_align_ = 256;   // minAccelerationStructureScratchOffsetAlignment
    void rebuild_tlas(VkCommandBuffer cmd, const DrawItem* items);
    std::vector<DrawItem> casting_;   // this frame's draws without the ones that cast no shadow

    // Helpers — buffer with usage bits and device address allocated.
    bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                        VkMemoryPropertyFlags props,
                        VkBuffer& out_buffer, GpuMemory& out_memory, void** at = nullptr) const;
    VkDeviceAddress buffer_device_address(VkBuffer buffer) const;
    void destroy_buffer(VkBuffer& buffer, GpuMemory& memory) const;
    bool ensure_scratch(VkDeviceSize size);
    bool create_instance_data(VkDeviceSize size);

    VulkanDevice*                  device_      = nullptr;
    const VulkanRtFunctions*       fns_         = nullptr;

    // Per-mesh BLAS cache. Key is the raw Mesh* identity — same lifetime
    // contract as the rest of the renderer (caller keeps meshes alive).
    std::unordered_map<const Mesh*, MeshStructures> blas_cache_;

    AccelerationStructure tlas_{};
    // Capacity of the currently-allocated TLAS storage buffer. We only
    // destroy + recreate the TLAS when a frame's required size exceeds
    // this, so steady-state frames just refit / rebuild in place.
    VkDeviceSize          tlas_capacity_ = 0;
    uint64_t              tlas_generation_ = 0;

    // Host-written buffers get one slot per frame in flight, plus one. The CPU
    // records frame N while frame N-1 may still be executing (the renderer
    // waits only for frame N-2's fence), so a single buffer was overwritten
    // under a frame that had not read it yet. A slot is written again three
    // updates later, when the frame that used it has retired.
    static constexpr uint32_t kHostRing = 3;
    struct HostSlot {
        VkBuffer       buffer   = VK_NULL_HANDLE;
        GpuMemory      memory   = VK_NULL_HANDLE;
        void*          mapped   = nullptr;
        VkDeviceSize   capacity = 0;
    };
    bool ensure_host_slot(HostSlot& slot, VkDeviceSize size, VkBufferUsageFlags usage);
    void destroy_host_slot(HostSlot& slot);

    // TLAS build input -- read by the build through its device address only,
    // so it can change every frame without touching a descriptor.
    HostSlot instance_ring_[kHostRing];

    // Shading data SSBO, records_ as the shaders read them. DEVICE-LOCAL with a stable
    // handle, because the reflection and DDGI passes bind it through
    // descriptor sets that a frame in flight may still be using; each frame's
    // records are written to a staging slot and copied in on the GPU timeline,
    // after the previous frame's reads.
    HostSlot        instance_data_staging_[kHostRing];
    VkBuffer        instance_data_buffer_   = VK_NULL_HANDLE;
    GpuMemory       instance_data_memory_   = VK_NULL_HANDLE;
    VkDeviceSize    instance_data_capacity_ = 0;

    // Reused scratch buffer — grown as needed, and let go when nothing is built.
    VkBuffer        scratch_buffer_        = VK_NULL_HANDLE;
    GpuMemory       scratch_memory_        = VK_NULL_HANDLE;
    VkDeviceSize    scratch_capacity_      = 0;
    VkDeviceAddress scratch_address_       = 0;
    VkDeviceSize    scratch_need_          = 0;   // the most that was needed since scratch_from_
    uint32_t        scratch_from_          = 0;

    /// Scratch buffers replaced by a mid-frame growth, kept alive until the GPU
    /// can no longer be reading them.
    ///
    /// The scratch buffer is shared by every acceleration-structure build in a
    /// frame, and those builds are RECORDED into one command buffer before any
    /// of them executes. Growing the scratch used to destroy the old buffer
    /// immediately — while BLAS builds already recorded in that same command
    /// buffer still referenced its device address. Executing them then wrote to
    /// freed memory.
    ///
    /// It needed two things at once to show: enough meshes that a later build
    /// asked for more scratch than the first had, all within one frame. A scene
    /// with only terrain, or only models, would size the scratch once and never
    /// grow it — which is why this hid until a project had both.
    struct RetiredBuffer {
        VkBuffer       buffer = VK_NULL_HANDLE;
        GpuMemory      memory = VK_NULL_HANDLE;
        uint32_t       frame  = 0;
    };
    std::vector<RetiredBuffer> retired_scratch_;
    // Structures of meshes that were destroyed, kept until no frame in flight
    // can still trace through them (Mesh::set_destroy_listener).
    struct RetiredBlas {
        AccelerationStructure blas;
        uint32_t              frame = 0;
    };
    std::vector<RetiredBlas> retired_blas_;
    static void on_mesh_destroyed(void* self, const Mesh* mesh);
    uint32_t                   rt_frame_ = 0;

    uint32_t        last_instance_count_   = 0;
    uint32_t        last_record_count_     = 0;

    /// What the TLAS and the instance data were last built from, per draw. A
    /// frame whose list matches it field for field changes nothing the GPU
    /// holds, so update() skips the BLAS lookups, the instance writes, the
    /// TLAS build and the instance-data upload: last frame's structures are
    /// still exact. The vertex buffer is part of it because ensure_blas keys a
    /// rebuild on it (a re-uploaded mesh at a reused address).
    struct BuiltFrom {
        const Mesh*     mesh     = nullptr;
        const Material* material = nullptr;
        VkBuffer        vbo      = VK_NULL_HANDLE;
        uint32_t        part     = 0;
        bool            moving   = false;
        glm::mat4       model{1.0f};
    };
    std::vector<BuiltFrom> built_from_;
    bool                   have_built_  = false;
    bool                   last_skipped_ = false;
    bool                   tlas_build_ok_ = false;   // rebuild_tlas reached the build
    uint32_t               last_build_   = 0;        // the last update that did not skip

    RtKeptReach  reach_;
    bool         keep_all_      = false;   // GWS_RT_ALL
    bool         parked_        = false;   // no ray goes anywhere: all but an empty scene let go
    uint32_t     unneeded_      = 0;       // updates in a row that no pass had a ray for
    bool         more_to_build_ = false;
    VkDeviceSize new_bytes_     = 0;       // built in this update
    VkDeviceSize saved_bytes_   = 0;       // by copying, since it was last told in the log
    uint32_t     copied_        = 0;
    std::chrono::steady_clock::time_point copies_told_{};   ///< when the log last said so

public:
    /// Did the last update() find nothing changed and skip all its work?
    bool last_update_skipped() const { return last_skipped_; }
};

} // namespace gws::renderer::gpu
