#pragma once
// The scene's water on its way to the water pass, once a frame and before anything is drawn.
#include <glm/glm.hpp>

namespace gws::renderer::gpu { class VulkanWaterPass; }
struct EditorState;   // editor_state.h

/// Hands over the rivers, lakes and open waters of the open scene, the ground and the current
/// under them, and the dry volumes nearest to `eye`. A "Settle water" run that has ended is
/// baked into the terrains here.
void FeedWater(EditorState& st, gws::renderer::gpu::VulkanWaterPass& pass, const glm::vec3& eye);
