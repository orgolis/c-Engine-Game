#pragma once

namespace schizo::editor {

class AssetMeshCache;
struct RenderSettings;

/// In the render settings: how much of the graphics card the models may take, and how much they do.
/// True when the setting has another value: it has to be saved.
bool model_memory_setting(RenderSettings& settings, const AssetMeshCache& models);

/// The place several computers share (assets/shared_store.h): where it is, and what came from it.
bool shared_cache_setting(RenderSettings& settings);
/// Finished models and collision shapes are looked for there before they are made, and given to it.
/// At the start and when the setting has changed.
void use_shared_cache(const RenderSettings& settings);

}  // namespace schizo::editor
