#pragma once

// ============================================================================
// The colours of a model's corners (glTF's COLOR_0)
// ============================================================================
//
// Linear, 0..1, multiplied with the base colour. Few models have them, so they are
// not part of a vertex: a mesh keeps a list of its own beside its points, as long as
// they are, or empty. 16 bits for each channel hold what a file may have (8 or 16
// bits, or floats) without steps in the dark.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace schizo::assets {

using VertexColor = std::array<std::uint16_t, 4>;
inline constexpr VertexColor kWhiteCorner{65535, 65535, 65535, 65535};

/// The colours of the points that are added to a mesh with `before` of them. `rgba`: four
/// numbers for each new point, or empty when that part of the model has none (white then,
/// and nothing at all as long as no part has any). `copies`: which of the new points were
/// doubled, in the order they were put at the end (generate_tangents).
inline void add_vertex_colors(std::vector<VertexColor>& colors, std::size_t before, std::size_t points,
                              const std::vector<float>& rgba, const std::vector<std::uint32_t>& copies = {}) {
    if (colors.empty() && rgba.empty()) return;
    colors.resize(before, kWhiteCorner);
    if (rgba.size() < points * 4) { colors.resize(before + points + copies.size(), kWhiteCorner); return; }
    for (std::size_t i = 0; i < points; ++i) {
        VertexColor c;
        for (std::size_t k = 0; k < 4; ++k)
            c[k] = static_cast<std::uint16_t>(std::clamp(rgba[i * 4 + k], 0.0f, 1.0f) * 65535.0f + 0.5f);
        colors.push_back(c);
    }
    for (const std::uint32_t p : copies) {
        const VertexColor c = colors[before + p];
        colors.push_back(c);
    }
}

}  // namespace schizo::assets
