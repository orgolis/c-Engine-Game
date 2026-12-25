#pragma once

// ============================================================================
// The material graph shown on one object of the scene (Material Graph panel).
//
// The list of what is drawn does not say which object an entry is from, and only
// this needs to know. So the object's entries are found by what they are: its mesh,
// or a part of its model, standing where it stands.
// ============================================================================

#include "vulkan/vulkan_gltf_loader.h"
#include "vulkan/vulkan_render_graph.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace schizo::editor {

/// Shows the graph on what is drawn of the object that stands at `world`. `model`: its
/// model file, null for a plain shape. Returns how many entries that were.
inline std::size_t preview_graph_on(const glm::mat4& world, const gws::renderer::gpu::Scene* model,
                                    std::vector<gws::renderer::gpu::DrawItem>& draws) {
    const auto same = [](const glm::mat4& a, const glm::mat4& b) {
        for (int c = 0; c < 4; ++c)
            for (int r = 0; r < 4; ++r)
                if (std::abs(a[c][r] - b[c][r]) > 1e-5f * std::max(1.0f, std::abs(a[c][r]))) return false;
        return true;
    };
    std::size_t marked = 0;
    for (auto& d : draws) {
        if (d.is_terrain) continue;        // a pipeline of its own; a graph has nothing to say about it
        const bool its = model ? std::any_of(model->draw_items.begin(), model->draw_items.end(),
                                             [&](const auto& part) { return part.mesh == d.mesh && same(world * part.model, d.model); })
                               : same(world, d.model);
        if (!its) continue;
        d.use_graph_material = true;
        ++marked;
    }
    return marked;
}

}  // namespace schizo::editor
