#pragma once

#include "entity.h"
#include <glm/glm.hpp>
#include <memory>
#include <vector>
#include <string>
#include <unordered_map>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace schizo::scene {

// ============================================================================
// Scene Configuration
// ============================================================================

/**
 * @struct SceneConfig
 * @brief Configuration for scene creation
 */
struct SceneConfig {
    std::string name = "DefaultScene";
    
    // Spatial partitioning
    bool use_spatial_partitioning = true;
    glm::vec3 world_bounds_min = glm::vec3(-1000.0f);
    glm::vec3 world_bounds_max = glm::vec3(1000.0f);
    uint32_t octree_max_depth = 8;
    uint32_t octree_objects_per_node = 8;
    
    // Physics
    glm::vec3 gravity = glm::vec3(0.0f, -9.81f, 0.0f);

    // Update settings
    float fixed_timestep = 0.02f;  // 50 FPS fixed update
    float max_frame_time = 0.1f;   // Cap frame time

    // Environment / sky (scene-bound). `sky_hdr` is a project-relative path to an
    // equirectangular .hdr (empty = the procedural gradient sky). `sky_intensity`
    // scales the environment/IBL contribution.
    std::string sky_hdr;
    float       sky_intensity = 1.0f;
    /// The sky is exposed at a fixed 1 instead of following the auto exposure
    /// (0.9.20): a dark forest no longer washes the sky out to white.
    bool        sky_fixed_exposure = false;
};

/// The scene's air (0.9.4): its fog, rendered by the volumetric fog where the player's
/// quality allows it. Off: no fog (fog volumes still show). Scene-bound like the sky,
/// so each map has its own -- a morning haze, a dark smoky hall, a void. A biome's
/// atmosphere thickens and tints it where the camera is.
struct SceneAtmosphere {
    bool      fog            = false;
    float     density        = 0.006f;   // extinction per metre at `height_base`
    float     height_base    = 0.0f;     // densest at and below this height (world y)
    float     height_falloff = 0.10f;    // how fast it thins above that
    float     range          = 150.0f;   // how far it reaches (m)
    glm::vec3 colour{1.0f};              // what it scatters (white mist .. grey smoke .. a tint)
    glm::vec3 ambient{0.10f, 0.12f, 0.16f};   // the sky's light in it
    float     sun_scatter    = 1.0f;     // how much sunlight it catches
    float     anisotropy     = 0.6f;     // how much of that goes on forward (a glow toward the sun)
    float     back_scatter   = 0.2f;     // and how much back toward the sun
    float     local_lights   = 1.0f;     // lamps' and spots' light in it
    float     wisps          = 0.0f;     // 0 smooth .. 1 broken into drifting wisps
    float     wisp_size      = 8.0f;     // their size (m)
    glm::vec3 wind{1.2f, 0.0f, 0.4f};    // how they drift (m/s); also the way foliage bends
    float     foliage_wind   = 1.0f;     // how hard grass, bushes and trees sway (0 still .. 3 a storm)
    float     gusts          = 1.0f;     // how much it comes in gusts (0 steady .. 2 squally)
    float     tree_stiffness = 1.0f;     // GPU foliage trees: how stiffly their bones bend (0.5 supple .. 2 stiff)

    bool operator==(const SceneAtmosphere&) const = default;
};

// ============================================================================
// Scene Class
// ============================================================================

/**
 * @class Scene
 * @brief Manages all entities in a scene with spatial partitioning and physics
 */
class Scene {
public:
    Scene(const std::string& name = "Scene");
    ~Scene();
    
    // Deleted copy, allow move
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;
    
    Scene(Scene&&) = default;
    Scene& operator=(Scene&&) = default;
    
    /**
     * @brief Create scene with configuration
     */
    static std::shared_ptr<Scene> Create(const SceneConfig& config);
    
    // ========== Scene Properties ==========
    
    /**
     * @brief Get scene name
     */
    const std::string& GetName() const { return name_; }
    
    /**
     * @brief Get scene configuration
     */
    const SceneConfig& GetConfig() const { return config_; }
    
    /**
     * @brief Set gravity vector
     */
    void SetGravity(const glm::vec3& gravity) { config_.gravity = gravity; }
    
    /**
     * @brief Get gravity vector
     */
    glm::vec3 GetGravity() const { return config_.gravity; }

    // ========== Environment / sky (scene-bound) ==========
    const std::string& GetSkyHdr() const { return config_.sky_hdr; }
    void  SetSkyHdr(const std::string& path) { config_.sky_hdr = path; }
    float GetSkyIntensity() const { return config_.sky_intensity; }
    bool  GetSkyFixedExposure() const { return config_.sky_fixed_exposure; }
    void  SetSkyFixedExposure(bool v) { config_.sky_fixed_exposure = v; }
    void  SetSkyIntensity(float v) { config_.sky_intensity = v; }
    /// The scene's air: its fog (0.9.4).
    const SceneAtmosphere& GetAtmosphere() const { return atmosphere_; }
    void  SetAtmosphere(const SceneAtmosphere& a) { atmosphere_ = a; }
    
    // ========== Entity Management ==========
    
    /**
     * @brief Create new entity in scene
     */
    std::shared_ptr<Entity> CreateEntity(const std::string& name = "Entity");
    
    /**
     * @brief Add existing entity to scene. One that is in it already stays where it is.
     */
    void AddEntity(std::shared_ptr<Entity> entity);

    /// The scene holds these objects from now on, in this order (Stop puts back
    /// what was there before Play: scene_snapshot.h).
    void SetEntities(std::vector<std::shared_ptr<Entity>> entities);
    
    /// Objects that were taken out of a scene, and where each of them was.
    struct Removed {
        struct Object {
            std::shared_ptr<Entity> entity, parent;
            std::size_t place = 0;         // in GetEntities()
            std::size_t child_place = 0;   // among its parent's children
        };
        std::vector<Object> objects;       // in the scene's order
    };

    /**
     * @brief Remove entity from scene, and everything below it
     *
     * The objects themselves stay whole. An object that is not in this scene is
     * left alone.
     */
    void RemoveEntity(std::shared_ptr<Entity> entity);
    Removed RemoveEntities(const std::vector<std::shared_ptr<Entity>>& entities);

    /// Puts the same objects back where they were: below the same parent, between
    /// the same neighbours. One that is in the scene already stays where it is, and
    /// one whose parent is gone comes back without a parent.
    void PutBack(const Removed& removed);

    /// What RemoveEntities would take out, as it stands now.
    Removed WithAllBelow(const std::vector<std::shared_ptr<Entity>>& entities) const;
    
    /**
     * @brief Get entity by ID
     */
    std::shared_ptr<Entity> GetEntityById(uint32_t id) const;

    /**
     * @brief Get entity by the ID it has in files (Entity::GetPermanentId)
     */
    std::shared_ptr<Entity> GetEntityByPermanentId(uint64_t id);
    
    /**
     * @brief Get entity by name (first found)
     */
    std::shared_ptr<Entity> GetEntityByName(const std::string& name) const;
    
    /**
     * @brief Get all entities
     */
    const std::vector<std::shared_ptr<Entity>>& GetEntities() const { return entities_; }
    
    /**
     * @brief Get entity count
     */
    uint32_t GetEntityCount() const { return static_cast<uint32_t>(entities_.size()); }

    /// Another number after every change of GetEntities(): an object came or went.
    uint64_t EntityListVersion() const { return entity_list_version_; }
    
    /// What the scene's file said that this version does not know.
    KeptText&       GetKeptText()       { return kept_text_; }
    const KeptText& GetKeptText() const { return kept_text_; }

    // ========== Spatial Queries ==========
    
    /**
     * @brief Get entities in AABB
     */
    std::vector<std::shared_ptr<Entity>> QueryAABB(const glm::vec3& min, const glm::vec3& max) const;
    
    /**
     * @brief Get entities in sphere
     */
    std::vector<std::shared_ptr<Entity>> QuerySphere(const glm::vec3& center, float radius) const;
    
    /**
     * @brief Get entities in frustum
     */
    std::vector<std::shared_ptr<Entity>> QueryFrustum(const glm::mat4& view_proj) const;
    
    // ========== Lifecycle ==========
    
    /**
     * @brief Initialize scene (called before first update)
     */
    void Initialize();
    
    /**
     * @brief called once per frame to update all entities
     */
    void Update(float delta_time);
    
    /**
     * @brief Cleanup scene
     */
    void Shutdown();
    
    /**
     * @brief Reload scene (destroy and recreate)
     */
    void Reload();
    
    /**
     * @brief Clear all entities
     */
    void Clear();
    
    // ========== Debugging ==========
    
    /**
     * @brief Print scene hierarchy to console
     */
    void PrintHierarchy() const;
    
    /**
     * @brief Get scene statistics
     */
    struct Stats {
        uint32_t entity_count = 0;
        uint32_t active_entity_count = 0;
        uint32_t component_count = 0;
        uint32_t octree_nodes = 0;
        uint32_t octree_depth = 0;
    };
    Stats GetStats() const;

protected:
    std::string name_;
    SceneConfig config_;
    SceneAtmosphere atmosphere_;
    
    // Entity management
    std::vector<std::shared_ptr<Entity>> entities_;
    uint64_t entity_list_version_ = 0;   // bumped by AddEntity / RemoveEntity / Clear

    // Entities with a component overriding each per-frame hook, so Update
    // visits only those (see Scene::Update). Rebuilt when the entity list or
    // any component set changes. shared_ptr, not raw: an entity removed by an
    // earlier pass stays valid until the next rebuild instead of dangling.
    std::vector<std::shared_ptr<Entity>> hooked_fixed_, hooked_update_, hooked_late_;
    uint64_t hooked_list_version_  = ~0ull;
    uint64_t hooked_component_gen_ = ~0ull;
    uint64_t hooked_rebuilds_      = 0;
    uint64_t seen_destroy_gen_     = 0;
    std::unordered_map<uint32_t, std::shared_ptr<Entity>> entities_by_id_;

    // Permanent ID -> object, made when somebody asks and an object with an ID
    // came, went or got another one since. What Play makes has no ID, so a wave
    // of enemies does not cost a new map.
    std::unordered_map<uint64_t, Entity*> by_permanent_id_;
    uint64_t numbered_list_version_ = 0;
    uint64_t by_permanent_list_     = ~0ull;
    uint64_t by_permanent_gen_      = ~0ull;

    KeptText kept_text_;
    
    // Timing
    float accumulated_time_ = 0.0f;
    bool is_initialized_ = false;
    
    /**
     * @brief Update entity cache for queries
     */
    void UpdateSpatialPartitioning();
    
    /**
     * @brief Process destroyed entities
     */
    void ProcessDestroyedEntities();
    
    /**
     * @brief Update all entities
     */
    void UpdateEntities(float delta_time);

    /// Rebuild the per-hook entity lists if the entity list or any component
    /// set changed since the last rebuild. Cheap when nothing did.
    void RefreshHookedEntities();

public:
    /// How many times the per-hook lists were rebuilt -- for checks: a scene
    /// that rebuilds every frame has silently lost the point of caching them.
    uint64_t HookedListRebuilds() const { return hooked_rebuilds_; }
    size_t   HookedUpdateCount() const { return hooked_update_.size(); }

    /// Entities with at least one component of any of Ts, in scene order.
    ///
    /// For per-frame "find the few entities that have X" loops -- the lights,
    /// the water surfaces -- which used to walk the whole scene every frame to
    /// find two entities: at 20k entities, ~1.8 ms for the lights alone.
    /// Cached per type set and rebuilt only when the entity list or any
    /// component set changes (the same signals as the per-hook lists), so a
    /// steady scene pays nothing. Callers still check whatever per-frame state
    /// they care about (active, enabled) on the few entities returned.
    ///
    /// Also for what is part of every object: SkinnedMeshComponent, ParticleEmitterComponent
    /// and NpcAgentComponent. An object counts when it has a character, an enabled emitter
    /// or an enabled agent.
    ///
    /// The reference is valid until the next call for the same type set.
    template <typename... Ts>
    const std::vector<std::shared_ptr<Entity>>& EntitiesWithAny() {
        static_assert(sizeof...(Ts) > 0, "name at least one component type");
        std::size_t key = 0;
        ((key = key * 1000003u ^ detail::component_type_hash<Ts>()), ...);
        ComponentIndex& ix = component_index_[key];
        uint64_t gen = detail::component_set_generation();
        if constexpr ((... || kBuiltIn<Ts>)) gen += detail::built_in_generation();   // (both only grow)
        if (!ix.built || ix.gen != gen || ix.version != entity_list_version_) {
            ix.list.clear();
            for (const auto& e : entities_)
                if (e && (... || Has<Ts>(*e)))
                    ix.list.push_back(e);
            ix.gen     = gen;
            ix.version = entity_list_version_;
            ix.built   = true;
            ++component_index_rebuilds_;
        }
        return ix.list;
    }
    uint64_t ComponentIndexRebuilds() const { return component_index_rebuilds_; }

private:
    template <typename T>
    static constexpr bool kBuiltIn = std::is_same_v<T, SkinnedMeshComponent> || std::is_same_v<T, ParticleEmitterComponent> || std::is_same_v<T, NpcAgentComponent>;
    template <typename T>
    static bool Has(const Entity& e) {
        if constexpr (std::is_same_v<T, SkinnedMeshComponent>)          return e.GetSkinnedMeshComponent()->active();
        else if constexpr (std::is_same_v<T, ParticleEmitterComponent>) return e.GetParticleEmitterComponent()->enabled;
        else if constexpr (std::is_same_v<T, NpcAgentComponent>)        return e.GetNpcAgentComponent()->enabled;
        else                                                            return e.GetComponent<T>() != nullptr;
    }
    struct ComponentIndex {
        std::vector<std::shared_ptr<Entity>> list;
        uint64_t gen     = 0;
        uint64_t version = 0;
        bool     built   = false;
    };
    std::unordered_map<std::size_t, ComponentIndex> component_index_;
    uint64_t component_index_rebuilds_ = 0;
};

} // namespace schizo::scene
