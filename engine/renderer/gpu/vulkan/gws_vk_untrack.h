// The plain Vulkan functions again (gws_vk_track.h's macros removed), for a
// file that must not have them rewritten: VMA's implementation, the wrapper
// itself. Include it first. No include guard: it only undefines.

#undef vkAllocateMemory
#undef vkFreeMemory
#undef vkCmdDraw
#undef vkCmdDrawIndexed
#undef vkCmdDrawIndirect
#undef vkCmdDrawIndexedIndirect
#undef vkCmdDrawIndirectCount
#undef vkCmdDrawIndexedIndirectCount
#undef vkCmdDispatch
#undef vkCmdDispatchIndirect
#undef vkCmdCopyBuffer
#undef vkCmdUpdateBuffer
#undef vkCmdFillBuffer
#undef vkCmdCopyImage
#undef vkCmdCopyBufferToImage
#undef vkCmdCopyImageToBuffer
#undef vkCmdBlitImage
#undef vkCmdClearColorImage
#undef vkCmdClearDepthStencilImage
#undef vkCmdClearAttachments
#undef vkCmdPipelineBarrier
#undef vkCmdBindPipeline
#undef vkCmdBindDescriptorSets
#undef vkCmdPushConstants
#undef vkCmdBeginRenderPass
#undef vkCmdBeginRendering
#undef vkCreateShaderModule
#undef vkDestroyShaderModule
#undef vkCreateGraphicsPipelines
#undef vkCreateComputePipelines
#undef vkDestroyPipeline
#undef vkDestroyRenderPass
#undef vkDestroyPipelineLayout
