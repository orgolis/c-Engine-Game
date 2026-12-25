#pragma once

// ============================================================
// GPU memory and command tracking: the Vulkan side (tracking tool, T3)
// ============================================================
//
// Force-included (-include) into every C++ file of the renderer and the
// editor (and so the ImGui Vulkan backend), these calls become counted ones:
//   vkAllocateMemory / vkFreeMemory  -> gws::vktrack::allocate / release,
//                                       with the "file:line" that asked
//   vkCmdDraw*, vkCmdDispatch*, copies, barriers, binds, render passes
//                                    -> a counter bump, then the real call
// The macros are function-like: the plain name (a function pointer, VMA's
// table) is left alone, and inside a macro its own name is the real function.
// A file that must see the plain functions (VMA's implementation, the
// wrapper) includes gws_vk_untrack.h first. VMA's device memory arrives
// through its callbacks (vma_callbacks()).
//
// This header includes only <vulkan/vulkan_core.h> (its prototypes must come
// before the macros): it comes before each file's first line, so <vulkan/
// vulkan.h> itself -- with VK_USE_PLATFORM_WIN32_KHR set by the file -- still
// brings its platform part later. In the editor it is force-included into the
// files that call Vulkan only: a system header here would come before a file's
// own setup (a Windows version pinned before <windows.h>).

#include <vulkan/vulkan_core.h>
#include <cstdint>

struct VkPhysicalDevice_T;
struct VkDevice_T;
struct VkDeviceMemory_T;
struct VkCommandBuffer_T;
struct VkBuffer_T;
struct VkMemoryAllocateInfo;
struct VkAllocationCallbacks;
struct VkBufferCopy;
struct VkMemoryBarrier;
struct VkBufferMemoryBarrier;
struct VkImageMemoryBarrier;

namespace gws::vktrack {

/// Returns a VkResult.
int allocate(const char* site, VkDevice_T* device, const VkMemoryAllocateInfo* info,
             const VkAllocationCallbacks* cb, VkDeviceMemory_T** memory);
void release(VkDevice_T* device, VkDeviceMemory_T* memory, const VkAllocationCallbacks* cb);

/// The device's memory types and heaps (before VMA is created: its callbacks
/// need them), and whether VK_EXT_memory_budget is on. Starts the per-frame
/// poll of the driver's budget.
void init(VkPhysicalDevice_T* physical, bool memory_budget);
/// VMA's statistics into the poll too (a VmaAllocator).
void attach_vma(void* vma_allocator);
/// Stop polling (before the allocator or the device goes).
void shutdown();
/// For VmaAllocatorCreateInfo::pDeviceMemoryCallbacks (a VmaDeviceMemoryCallbacks*).
const void* vma_callbacks();

enum Counter : int {
    kDraws, kDrawsIndexed, kDrawsIndirect, kDispatches, kCopies, kClears,
    kPipelineBinds, kDescriptorBinds, kPushConstants, kRenderPasses,
};
void count(int counter);

void cmd_copy_buffer(VkCommandBuffer_T* cb, VkBuffer_T* src, VkBuffer_T* dst, unsigned n, const VkBufferCopy* r);
void cmd_update_buffer(VkCommandBuffer_T* cb, VkBuffer_T* dst, unsigned long long off, unsigned long long size,
                       const void* data);
void cmd_fill_buffer(VkCommandBuffer_T* cb, VkBuffer_T* dst, unsigned long long off, unsigned long long size,
                     unsigned value);
void cmd_pipeline_barrier(VkCommandBuffer_T* cb, unsigned src, unsigned dst, unsigned dep,
                          unsigned nm, const VkMemoryBarrier* m, unsigned nb, const VkBufferMemoryBarrier* b,
                          unsigned ni, const VkImageMemoryBarrier* i);

}  // namespace gws::vktrack

// Shader hot reload (shader_hot_reload.h): modules made from a shipped SPIR-V
// array get its recompiled source instead once there is one, every pipeline
// made from such modules is remembered so it can be made again, and a bind of
// it binds the remade one.
namespace gws::shaderhot {
VkResult create_shader_module(VkDevice device, const VkShaderModuleCreateInfo* info,
                              const VkAllocationCallbacks* cb, VkShaderModule* module);
void destroy_shader_module(VkDevice device, VkShaderModule module, const VkAllocationCallbacks* cb);
/// The cache for a pipeline that is created without one (VK_NULL_HANDLE): the device's, which is
/// read from the disk at the start and written at the end. So no pass can forget it.
void set_pipeline_cache(VkPipelineCache cache);
VkResult create_graphics_pipelines(VkDevice device, VkPipelineCache cache, uint32_t n,
                                   const VkGraphicsPipelineCreateInfo* infos, const VkAllocationCallbacks* cb,
                                   VkPipeline* out);
VkResult create_compute_pipelines(VkDevice device, VkPipelineCache cache, uint32_t n,
                                  const VkComputePipelineCreateInfo* infos, const VkAllocationCallbacks* cb,
                                  VkPipeline* out);
void destroy_pipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks* cb);
void destroy_render_pass(VkDevice device, VkRenderPass pass, const VkAllocationCallbacks* cb);
void destroy_pipeline_layout(VkDevice device, VkPipelineLayout layout, const VkAllocationCallbacks* cb);
/// The pipeline to bind for this one: its remade version, or itself.
VkPipeline bound(VkPipeline pipeline);
}  // namespace gws::shaderhot

#define GWS_VK_STR2(x) #x
#define GWS_VK_STR(x) GWS_VK_STR2(x)
#define GWS_VK_BUMP(counter, call) (::gws::vktrack::count(::gws::vktrack::counter), call)

// Memory.
#define vkAllocateMemory(...) \
    (static_cast<VkResult>(::gws::vktrack::allocate(__FILE__ ":" GWS_VK_STR(__LINE__), __VA_ARGS__)))
#define vkFreeMemory(...) ::gws::vktrack::release(__VA_ARGS__)
// Draws and dispatches.
#define vkCmdDraw(...) GWS_VK_BUMP(kDraws, vkCmdDraw(__VA_ARGS__))
#define vkCmdDrawIndexed(...) GWS_VK_BUMP(kDrawsIndexed, vkCmdDrawIndexed(__VA_ARGS__))
#define vkCmdDrawIndirect(...) GWS_VK_BUMP(kDrawsIndirect, vkCmdDrawIndirect(__VA_ARGS__))
#define vkCmdDrawIndexedIndirect(...) GWS_VK_BUMP(kDrawsIndirect, vkCmdDrawIndexedIndirect(__VA_ARGS__))
#define vkCmdDrawIndirectCount(...) GWS_VK_BUMP(kDrawsIndirect, vkCmdDrawIndirectCount(__VA_ARGS__))
#define vkCmdDrawIndexedIndirectCount(...) GWS_VK_BUMP(kDrawsIndirect, vkCmdDrawIndexedIndirectCount(__VA_ARGS__))
#define vkCmdDispatch(...) GWS_VK_BUMP(kDispatches, vkCmdDispatch(__VA_ARGS__))
#define vkCmdDispatchIndirect(...) GWS_VK_BUMP(kDispatches, vkCmdDispatchIndirect(__VA_ARGS__))
// Copies and clears.
#define vkCmdCopyBuffer(...) ::gws::vktrack::cmd_copy_buffer(__VA_ARGS__)
#define vkCmdUpdateBuffer(...) ::gws::vktrack::cmd_update_buffer(__VA_ARGS__)
#define vkCmdFillBuffer(...) ::gws::vktrack::cmd_fill_buffer(__VA_ARGS__)
#define vkCmdCopyImage(...) GWS_VK_BUMP(kCopies, vkCmdCopyImage(__VA_ARGS__))
#define vkCmdCopyBufferToImage(...) GWS_VK_BUMP(kCopies, vkCmdCopyBufferToImage(__VA_ARGS__))
#define vkCmdCopyImageToBuffer(...) GWS_VK_BUMP(kCopies, vkCmdCopyImageToBuffer(__VA_ARGS__))
#define vkCmdBlitImage(...) GWS_VK_BUMP(kCopies, vkCmdBlitImage(__VA_ARGS__))
#define vkCmdClearColorImage(...) GWS_VK_BUMP(kClears, vkCmdClearColorImage(__VA_ARGS__))
#define vkCmdClearDepthStencilImage(...) GWS_VK_BUMP(kClears, vkCmdClearDepthStencilImage(__VA_ARGS__))
#define vkCmdClearAttachments(...) GWS_VK_BUMP(kClears, vkCmdClearAttachments(__VA_ARGS__))
// Synchronisation, state, passes.
#define vkCmdPipelineBarrier(...) ::gws::vktrack::cmd_pipeline_barrier(__VA_ARGS__)
#define vkCmdBindPipeline(cb, point, pipeline) \
    GWS_VK_BUMP(kPipelineBinds, vkCmdBindPipeline(cb, point, ::gws::shaderhot::bound(pipeline)))
#define vkCmdBindDescriptorSets(...) GWS_VK_BUMP(kDescriptorBinds, vkCmdBindDescriptorSets(__VA_ARGS__))
#define vkCmdPushConstants(...) GWS_VK_BUMP(kPushConstants, vkCmdPushConstants(__VA_ARGS__))
#define vkCmdBeginRenderPass(...) GWS_VK_BUMP(kRenderPasses, vkCmdBeginRenderPass(__VA_ARGS__))
#define vkCmdBeginRendering(...) GWS_VK_BUMP(kRenderPasses, vkCmdBeginRendering(__VA_ARGS__))
// Shaders and pipelines (hot reload).
#define vkCreateShaderModule(...) ::gws::shaderhot::create_shader_module(__VA_ARGS__)
#define vkDestroyShaderModule(...) ::gws::shaderhot::destroy_shader_module(__VA_ARGS__)
#define vkCreateGraphicsPipelines(...) ::gws::shaderhot::create_graphics_pipelines(__VA_ARGS__)
#define vkCreateComputePipelines(...) ::gws::shaderhot::create_compute_pipelines(__VA_ARGS__)
#define vkDestroyPipeline(...) ::gws::shaderhot::destroy_pipeline(__VA_ARGS__)
#define vkDestroyRenderPass(...) ::gws::shaderhot::destroy_render_pass(__VA_ARGS__)
#define vkDestroyPipelineLayout(...) ::gws::shaderhot::destroy_pipeline_layout(__VA_ARGS__)
