#pragma once

// ============================================================================
// SkinnedActorCache — the GPU half of SkinnedMeshComponent.
//
// The component on the entity is data: a path, a clip index, a play flag. The
// skinned mesh, its material and its skinning dispatch are GPU objects, so they
// live here and are keyed by ENTITY id rather than by path.
//
// Keying by entity, not path, is the deliberate choice: two entities using the
// same character must animate independently, and a shared actor would make them
// share a pose. The cost is that the mesh data is duplicated per instance —
// real instancing (share the bind-pose mesh, keep per-entity bone matrices) is
// the obvious next step and is NOT done here. Better to have two characters
// that animate correctly than one that is memory-optimal.
//
// Mirrors AssetMeshCache: lazily built, failures cached so a broken path is not
// retried every frame, and everything released on clear() before the device goes
// away.
// ============================================================================

#include "imported_skinned_actor.h"

#include <spdlog/spdlog.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>

namespace schizo::editor {

class SkinnedActorCache {
public:
    /// Get (or build) the actor for `entity_id` showing `gltf_path`. Null as long as its file is
    /// being read, and when it cannot be: the caller then simply draws nothing for this
    /// entity, exactly as it does for a mesh that failed to load. `away`: how far off it is, the
    /// near ones are read first; 0 for the player's own.
    ImportedSkinnedActor* get_or_create(uint32_t entity_id,
                                        const std::string& gltf_path,
                                        gws::renderer::gpu::VulkanDevice* device,
                                        gws::renderer::gpu::MaterialPool* mat_pool,
                                        gws::renderer::gpu::TextureManager* textures, float away) {
        auto it = entries_.find(entity_id);
        if (it != entries_.end()) {
            // Path changed on an existing entity (the user picked a different
            // character): drop the old actor and rebuild.
            if (it->second.path == gltf_path) return it->second.actor.get();
            retire(std::move(it->second.actor));
            entries_.erase(it);
        }
        if (gltf_path.empty() || !device) return nullptr;

        Entry e;
        e.path = gltf_path;
        std::string err;
        bool waiting = false;
        e.actor = ImportedSkinnedActor::create_when_read(device, mat_pool, textures, gltf_path, away, waiting, err);
        if (waiting) return nullptr;
        if (!e.actor) {
            // Cache the failure. Without this a bad path re-parses a glTF every
            // frame, which is the difference between "the model is missing" and
            // "the editor is unusable".
            spdlog::error("[SkinnedActorCache] '{}' failed to load: {}", gltf_path,
                          err.empty() ? "unknown error" : err);
        }
        auto* raw = e.actor.get();
        entries_[entity_id] = std::move(e);
        return raw;
    }

    /// The actor already built for `entity_id`, or null (never builds one).
    ImportedSkinnedActor* find(uint32_t entity_id) const {
        auto it = entries_.find(entity_id);
        return it == entries_.end() ? nullptr : it->second.actor.get();
    }

    /// Whether it is known what comes of this entity: its actor is there, or never will be.
    bool settled(uint32_t entity_id) const { return entries_.count(entity_id) != 0; }

    /// Drop actors for entities that no longer exist or no longer carry the
    /// component, so deleting a character releases its GPU memory.
    ///
    /// Not freed at once: the last frames that used an actor may still be on
    /// the GPU -- skinning into its buffers, drawing them, building and tracing
    /// rays against them (ray-traced reflections read its vertices by address).
    /// Freeing them under those frames made the GPU read freed memory: with ray
    /// tracing on, a fault and a driver reset a second or two after a scene
    /// change (entering the Leviathan raid). An actor waits kRetireFrames
    /// prune() calls -- one a frame, more than the frames in flight -- first.
    ///
    /// Then the files that were asked for in this frame begin to be read, and those that are there
    /// become actors in the next one.
    template <typename KeepPredicate>
    void prune(KeepPredicate keep) {
        skinned_assets().next_frame();
        for (auto it = retiring_.begin(); it != retiring_.end(); )
            it = --it->frames_left <= 0 ? retiring_.erase(it) : it + 1;
        for (auto it = entries_.begin(); it != entries_.end(); ) {
            if (keep(it->first)) ++it;
            else { retire(std::move(it->second.actor)); it = entries_.erase(it); }
        }
    }

    /// Everything, at once: only after the device is idle (shutdown).
    void clear() { entries_.clear(); retiring_.clear(); }
    /// Some that are wanted are not there yet.
    bool loading() const { return skinned_assets().loading(); }
    size_t retiring() const { return retiring_.size(); }
    size_t size() const { return entries_.size(); }

private:
    struct Entry {
        std::string                          path;   // what the actor was built from
        std::unique_ptr<ImportedSkinnedActor> actor;  // null = build failed, do not retry
    };
    std::unordered_map<uint32_t, Entry> entries_;

    static constexpr int kRetireFrames = 4;
    struct Retired {
        std::unique_ptr<ImportedSkinnedActor> actor;
        int frames_left = kRetireFrames;
    };
    std::vector<Retired> retiring_;
    void retire(std::unique_ptr<ImportedSkinnedActor> a) {
        if (a) retiring_.push_back(Retired{std::move(a), kRetireFrames});
    }
};

}  // namespace schizo::editor
