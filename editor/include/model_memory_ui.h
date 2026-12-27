#pragma once

namespace schizo::editor {

class AssetMeshCache;
struct RenderSettings;

/// In the render settings: how much of the graphics card the models may take, and how much they do.
/// True when the setting has another value: it has to be saved.
bool model_memory_setting(RenderSettings& settings, const AssetMeshCache& models);

}  // namespace schizo::editor
