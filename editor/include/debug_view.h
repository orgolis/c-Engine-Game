#pragma once

// ============================================================================
// View > Show: colliders, triggers, lights, the navmesh, what agents sense and the fog, as
// lines in the viewport. The switches, and what they need of the editor; the lines themselves
// are made in debug_shapes.h and drawn by vulkan_debug_lines.h.
//
// GWS_TEST_SHOW=colliders,triggers,lights,navmesh,senses,fog,selected switches them on for one
// run, without a trace in the settings.
//
// A game has no menu and draws none of it, whatever its settings say.
// ============================================================================

#include "debug_shapes.h"

#include <memory>
#include <string>

struct EditorState;   // editor_state.h
struct VkCommandBuffer_T;

namespace gws::renderer::gpu {
class VulkanDevice;
class VulkanGBuffer;
class VulkanPostProcessing;
struct CameraData;
}

namespace schizo::editor {

class DebugView {
public:
    DebugView();
    ~DebugView();

    /// `kept`: the switches as the settings have them. In a run that nobody watches (`watched`
    /// false) only GWS_TEST_SHOW counts, so that a test's picture is the same on every computer.
    void begin(const std::string& kept, bool watched, bool game);
    /// The switches for the settings.
    std::string kept() const { return show_to_text(chosen_); }

    /// The submenu, between BeginMenu("View") and its end.
    void menu();
    /// Over the finished picture, before the interface. Nothing while all is switched off.
    void draw(EditorState& st, gws::renderer::gpu::VulkanDevice& device, VkCommandBuffer_T* cmd,
              const gws::renderer::gpu::VulkanPostProcessing& picture, const gws::renderer::gpu::VulkanGBuffer& scene,
              const gws::renderer::gpu::CameraData& camera);

    /// The pictures are made anew; the card has nothing to do.
    void resized();
    /// Before the device goes.
    void shutdown();

private:
    struct Parts;
    DebugShow              chosen_, tested_;
    bool                   watched_ = false, game_ = false;
    std::unique_ptr<Parts> parts_;      // from the first line on
};

/// The one of this program.
DebugView& debug_view();

}  // namespace schizo::editor
