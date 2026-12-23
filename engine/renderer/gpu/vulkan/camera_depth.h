/**
 * @file camera_depth.h
 * @brief How the renderer stores distance: 1 at the near plane, 0 at the far one.
 *
 * Nearer is greater, and a pixel where nothing was drawn (the sky) holds 0.
 *
 * The usual way round, 0 near and 1 far, spends its values where nobody needs
 * them: half of them lie between the near plane and twice its distance, and a
 * float has its finest steps near 0 as well. With a near plane at 0.1 m, walls
 * 10 km away needed 30 m between them to be told apart, everything past some 7 km
 * counted as sky, and a position read back from the depth 100 m away was off by
 * more than a metre at the edge of a 16 km map. Turned round, the two cancel out:
 * a step is about a ten-millionth of the distance, near and far.
 *
 * The engine's projections stay glm's (CameraComponent, the editor's camera).
 * Whoever hands a camera to the renderer turns its projection round with
 * camera_depth(), once. Everything that tests or reads the camera's depth goes by
 * this file, the shaders by tools/depth.glsl. The shadow map, the caustics and the
 * voxels have a depth of their own, the usual way round.
 *
 * No Vulkan in here, so that cameradepth_check runs without a device.
 */
#pragma once

#include <glm/glm.hpp>
#include <cmath>

namespace gws::renderer::gpu {

/// What the camera's depth is cleared to. Its pipelines test VK_COMPARE_OP_GREATER.
inline constexpr float kFarDepth = 0.0f;

/// A projection as glm makes it (depth -1 .. 1) with the depth the renderer stores.
/// Perspective or not; x, y and w stay as they are.
inline glm::mat4 camera_depth(glm::mat4 proj) {
    for (int c = 0; c < 4; ++c) proj[c][2] = 0.5f * (proj[c][3] - proj[c][2]);
    return proj;
}

/// The same view with its far plane at `far_plane`, if that is farther (the water
/// goes on to the horizon where the scene ends before it). A perspective projection
/// as camera_depth() makes it; anything else comes back as it was.
inline glm::mat4 camera_depth_reaching(glm::mat4 proj, float far_plane) {
    const float a = proj[2][2], b = proj[3][2];   // near / (far - near), far * near / (far - near)
    if (std::abs(proj[2][3] + 1.0f) > 1e-4f || !(a >= 0.0f) || !(b > 0.0f)) return proj;
    const float near_plane = b / (1.0f + a);
    if (a * far_plane <= b || far_plane <= near_plane) return proj;   // it reaches that far already
    proj[2][2] = near_plane / (far_plane - near_plane);
    proj[3][2] = far_plane * near_plane / (far_plane - near_plane);
    return proj;
}

}  // namespace gws::renderer::gpu
