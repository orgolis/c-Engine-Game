#pragma once

#include "scene_look.h"

namespace gws::renderer::gpu {
class VulkanPostProcessing;
class VulkanLightingPass;
class VulkanCloudPass;
class VulkanVolumetricLightPass;
}
struct EditorState;

namespace schizo::editor {

/// What shows a scene's look. One of them may be missing (null).
struct LookTargets {
    gws::renderer::gpu::VulkanPostProcessing*      picture = nullptr;
    gws::renderer::gpu::VulkanLightingPass*        light = nullptr;
    gws::renderer::gpu::VulkanCloudPass*           clouds = nullptr;
    gws::renderer::gpu::VulkanVolumetricLightPass* shafts = nullptr;
};

/// Hand the look of the open scene to them, each frame before it is drawn. `reach`: the machine's
/// detail distance, for the light shafts. The ambient light goes with the biomes' (main.cpp).
void apply_look(const schizo::scene::SceneLook& look, const LookTargets& to, float reach);

/// Its values in the Post-Processing window: they belong to the scene, with undo.
void DrawSceneLook(EditorState& st);

}  // namespace schizo::editor
