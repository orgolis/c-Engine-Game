#pragma once
// ============================================================================
// An AI assistant works in the open editor: `gws editor ...` in a terminal of the same
// computer and user. It sees which project and scene are open, what is selected, which
// windows are there, what happens and what the log says, gets pictures of the 3D view or
// of the whole window, and changes the open scene (assistant_scene.h). A change is on the
// screen with the next frame: nothing is saved, loaded or restarted for it.
//
// The person decides: the first request of an editor asks them, and View > AI assistant
// has Always and Never. Selection, clipboard and view stay theirs. What is being dragged or
// typed is finished first, each request that changes something is one step for Ctrl+Z, and
// the assistant undoes only steps of its own.
//
// An exported game has none of this, and neither has a --frames run without
// GWS_TEST_ASSISTANT=1.
// ============================================================================

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct EditorState;                       // editor_state.h
namespace gws::renderer::gpu { class VulkanDevice; class VulkanSwapchain; }

namespace schizo::editor {

class AssistantLink {
public:
    enum class Access : int { Ask = 0, Always = 1, Never = 2 };
    enum class Where { Launcher, Editor, Minimised };

    AssistantLink();
    ~AssistantLink();
    AssistantLink(const AssistantLink&) = delete;
    AssistantLink& operator=(const AssistantLink&) = delete;

    /// Begins to listen, as far as `access` lets it. `wake` ends the rest of an editor that
    /// waits for input; it is called in another thread.
    void begin(const std::string& version, std::function<void()> wake);
    void end();

    /// Once a frame, after all windows. `loading`: models or tasks are still on their way.
    void frame(EditorState& st, Where where, bool loading);
    /// Its entries under View.
    void menu();

    /// While a frame's commands are recorded: the 3D view (after the post-processing), and the
    /// window (after the interface). They do nothing unless a picture was asked for.
    void record_view(gws::renderer::gpu::VulkanDevice& device, VkImage image, uint32_t w, uint32_t h, VkCommandBuffer cmd);
    void record_window(gws::renderer::gpu::VulkanDevice& device, gws::renderer::gpu::VulkanSwapchain* swapchain, uint32_t image_index,
                       VkCommandBuffer cmd);

    Access access = Access::Ask;     ///< kept in the settings (ASSISTANT)

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// The one of this program.
AssistantLink& assistant_link();

}  // namespace schizo::editor
