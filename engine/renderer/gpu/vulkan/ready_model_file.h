#pragma once

// ============================================================================
// A ReadyModel as bytes, to be kept from one start to the next (assets/kept_files.h)
// ============================================================================
//
// Points, corners, levels of detail, clusters, looks and draws, as they go to the card. Points
// and corners are packed by meshoptimizer, about 3 : 1. A picture in a file of its own is kept
// as that file's name; one inside the model as its dots.
// ============================================================================

#include "vulkan_ready_model.h"

#include <cstdint>
#include <vector>

namespace gws::renderer::gpu {

/// Of the format, and of how a model is made ready. ONE MORE whenever GltfLoader, generate_lods,
/// make_meshlets, generate_tangents, mark_closed_parts, CardVertex or the loader's materials give
/// something else than before: what was kept is made again then.
inline constexpr uint64_t kReadyModelVersion = 2;

/// Its points have to be packed for the card (ReadyMesh::pack). Empty: it cannot be kept.
std::vector<unsigned char> to_bytes(const ReadyModel& model);

/// Null when anything about them is wrong. The pictures in files are not read yet.
std::unique_ptr<ReadyModel> from_bytes(const std::vector<unsigned char>& bytes);

}  // namespace gws::renderer::gpu
