#pragma once

// ============================================================================
// A model file, of whatever kind, as the graphics card will have it
// (vulkan_ready_model.h). No device: all of it may run on a worker.
// ============================================================================

#include "asset_pipeline/model_import.h"   // OBJ, FBX, USD (shared with the cooker and the physics)
#include "assets/kept_files.h"
#include "vulkan/vulkan_ready_model.h"

#include <cstdint>
#include <memory>
#include <string>

namespace schizo::editor {

/// By its extension: tinygltf, the importers the cooker uses as well, a bundle that is cooked.
enum class ModelKind : uint8_t { Unknown, Gltf, Imported, Cooked };
ModelKind kind_of_model(const std::string& path);

/// Null: it cannot be read, or nothing in it can be drawn. `why` may say more than the log. For
/// Cooked, know_cooked_types() has to have run on the main thread. A .glb is made once and
/// kept (kept_models); from then on it only is read back, in a tenth of the time.
std::unique_ptr<gws::renderer::gpu::ReadyModel> read_model(const std::string& disk_path, const gws::renderer::gpu::TextureManager* textures, std::string& why);

/// Finished models from one start to the next, once somebody has said where (KeptFiles::use).
gws::assets::KeptFiles& kept_models();
/// Finished models that other computers have made, by the contents of their files. Nobody is asked
/// before KeptFiles::share.
gws::assets::KeptFiles& models_of_others();

/// What the importers give (OBJ, FBX, USD). They are the ones the cooker uses, so a model looks the
/// same in the viewport as it will after cooking, and there is one parser for each format to keep
/// correct instead of two that disagree.
std::unique_ptr<gws::renderer::gpu::ReadyModel> ready_imported(const schizo::assets::ImportedScene& imported, const std::string& source_path,
                                                               const gws::renderer::gpu::TextureManager* textures);

/// Round everything it shows.
gws::renderer::gpu::AABB box_of(const gws::renderer::gpu::ReadyModel& model);

/// For the log: "NOT FOUND" means the path is wrong, "present" that the file is.
std::string why_not_read(const std::string& disk_path);

}  // namespace schizo::editor
