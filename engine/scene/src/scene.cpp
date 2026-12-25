#include "entity.h"
#include "scene.h"
#include <spdlog/spdlog.h>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <random>
#include <utility>

namespace schizo::scene {

namespace {
// Process-wide, because an entity does not know which scene holds it. A scene
// compares these against the values it last saw; any change -- in any scene --
// costs at most one rebuild or one scan, which is what every frame paid before.
std::atomic<uint64_t> g_component_set_generation{0};
std::atomic<uint64_t> g_built_in_generation{0};
std::atomic<uint64_t> g_destroy_generation{0};
std::atomic<uint64_t> g_hierarchy_generation{0};
std::atomic<uint64_t> g_permanent_id_generation{0};

// Below this, a permanent ID is one of the numbers that files had until 0.9.48.
constexpr uint64_t kFirstNewId = 1ull << 33;
}  // namespace

namespace detail {
uint64_t component_set_generation() {
    return g_component_set_generation.load(std::memory_order_acquire);
}
void bump_component_set_generation() {
    g_component_set_generation.fetch_add(1, std::memory_order_acq_rel);
}
uint64_t built_in_generation() {
    return g_built_in_generation.load(std::memory_order_acquire);
}
void bump_built_in_generation() {
    g_built_in_generation.fetch_add(1, std::memory_order_acq_rel);
}
uint64_t hierarchy_generation() {
    return g_hierarchy_generation.load(std::memory_order_acquire);
}
void bump_hierarchy_generation() {
    g_hierarchy_generation.fetch_add(1, std::memory_order_acq_rel);
}
uint64_t permanent_id_generation() {
    return g_permanent_id_generation.load(std::memory_order_acquire);
}
}  // namespace detail

uint64_t new_permanent_id() {
    static std::mutex one_at_a_time;
    static std::random_device random;
    std::lock_guard<std::mutex> lock(one_at_a_time);
    uint64_t id = 0;
    while (id < kFirstNewId) id = (static_cast<uint64_t>(random()) << 32) | random();
    return id;
}

uint64_t permanent_id_from(uint64_t seed, uint64_t n) {
    // splitmix64: neighbouring numbers give results that have nothing in common.
    const auto mix = [](uint64_t v) {
        v += 0x9e3779b97f4a7c15ull;
        v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ull;
        v = (v ^ (v >> 27)) * 0x94d049bb133111ebull;
        return v ^ (v >> 31);
    };
    uint64_t id = mix(mix(seed) ^ n);
    while (id < kFirstNewId) id = mix(id);
    return id;
}

// ============================================================================
// Entity Implementation
// ============================================================================

uint32_t Entity::next_id_ = 1;

Entity::Entity(const std::string& name) 
    : name_(name), id_(next_id_++) {
    spdlog::debug("Created entity: {} (ID: {})", name_, id_);
}

Entity::~Entity() {
    for (auto& child : children_) {
        child->parent_ = nullptr;
    }
    for (auto& comp : components_) {
        comp->OnDetach();
    }
    components_.clear();
}

void Entity::SetPermanentId(uint64_t id) {
    if (permanent_id_ == id) return;
    permanent_id_ = id;
    g_permanent_id_generation.fetch_add(1, std::memory_order_acq_rel);
}

uint64_t Entity::EnsurePermanentId() {
    if (permanent_id_ == 0) SetPermanentId(new_permanent_id());
    return permanent_id_;
}

bool Entity::SetParent(std::shared_ptr<Entity> parent, std::size_t place) {
    if (parent_ == parent.get() && (!parent || place == kLastChild)) {
        return true;
    }

    // Refuse a cycle. Walking up from the proposed parent reaches this entity
    // exactly when the proposed parent is this entity or one of its
    // descendants. The walk ends because the hierarchy is acyclic -- which
    // this check is what guarantees. Before it, dropping a parent onto its own
    // child in the hierarchy panel built A -> B -> A, and the next walk up it
    // never ended.
    for (const Entity* p = parent.get(); p != nullptr; p = p->parent_) {
        if (p == this) {
            spdlog::warn("Refused to parent '{}' under '{}': it is that entity's ancestor "
                         "(the hierarchy would loop)", name_, parent->GetName());
            return false;
        }
    }
    
    // Remove from old parent
    if (parent_) {
        auto it = std::find(parent_->children_.begin(), parent_->children_.end(), shared_from_this());
        if (it != parent_->children_.end()) {
            parent_->children_.erase(it);
        }
    }
    
    // Set new parent
    parent_ = parent.get();
    
    // Add to new parent's children
    if (parent_) {
        auto& children = parent_->children_;
        children.insert(children.begin() + static_cast<std::ptrdiff_t>(std::min(place, children.size())), shared_from_this());
        transform_.SetParent(parent_->GetTransform());
    } else {
        transform_.SetParent(nullptr);
    }
    detail::bump_hierarchy_generation();
    RefreshActive();
    return true;
}

void Entity::AddChild(std::shared_ptr<Entity> child) {
    if (child) {
        child->SetParent(shared_from_this());
    }
}

void Entity::RemoveChild(std::shared_ptr<Entity> child) {
    if (child) {
        child->SetParent(nullptr);
    }
}

std::shared_ptr<Entity> Entity::FindChild(const std::string& name) {
    for (const auto& child : children_) {
        if (child->GetName() == name) {
            return child;
        }
        
        auto found = child->FindChild(name);
        if (found) {
            return found;
        }
    }
    return nullptr;
}

void Entity::Detach() {
    SetParent(nullptr);
}

void Entity::SetActive(bool active) {
    if (is_active_ == active) {
        return;
    }
    
    is_active_ = active;
    TouchContent();
    RefreshActive();
}

void Entity::SetStreamedOut(bool out) {
    if (streamed_out_ == out) {
        return;
    }
    
    streamed_out_ = out;
    RefreshActive();
}

bool Entity::IsSwitchedOn() const {
    if (active_in_hierarchy_) {
        return true;
    }
    
    for (const Entity* e = this; e != nullptr; e = e->parent_) {
        if (!e->is_active_) return false;
    }
    return true;
}

// This object was switched or hung elsewhere: is it on now, and what is below
// it? First all of them know, then their components hear of it, so one that
// looks at its neighbours does not find half of them as they were.
void Entity::RefreshActive() {
    const auto on = [](const Entity& e) {
        return e.is_active_ && !e.streamed_out_ && (!e.parent_ || e.parent_->active_in_hierarchy_);
    };
    const bool now = on(*this);
    if (now == active_in_hierarchy_) {
        return;
    }
    
    std::vector<std::shared_ptr<Entity>> changed;
    const auto change = [&](const std::shared_ptr<Entity>& e) {
        e->active_in_hierarchy_ = now;
        e->TouchContent();
        changed.push_back(e);
    };
    change(shared_from_this());
    for (size_t i = 0; i < changed.size(); ++i) {
        for (const auto& child : changed[i]->children_) {
            if (on(*child) != child->active_in_hierarchy_) change(child);
        }
    }
    
    for (const auto& e : changed) {
        const auto components = e->components_;   // a copy: one of them may add or remove one
        for (const auto& comp : components) {
            if (e->active_in_hierarchy_ != now) break;   // and one may have switched it back
            now ? comp->OnEnable() : comp->OnDisable();
        }
    }
}

void Entity::RemoveComponent(std::shared_ptr<Component> component) {
    auto left = components_;
    std::erase(left, component);
    SetComponents(std::move(left));
}

void Entity::SetComponents(std::vector<std::shared_ptr<Component>> components) {
    if (components == components_) return;
    const auto in = [](const auto& list, const auto& c) { return std::find(list.begin(), list.end(), c) != list.end(); };
    for (const auto& c : components_)
        if (c && !in(components, c)) {
            c->OnDetach();
            c->entity_ = nullptr;
        }
    const auto before = std::exchange(components_, std::move(components));
    hook_mask_ = 0;
    for (const auto& c : components_) {
        if (!c) continue;
        hook_mask_ |= c->hooks_;
        if (in(before, c)) continue;
        c->entity_ = this;
        c->OnAttach();
    }
    detail::bump_component_set_generation();
    TouchContent();
}

// Each of these returns when no component on the entity overrides the hook,
// because then the loop below would only call empty functions.
void Entity::FixedUpdate(float delta_time) {
    if (!(hook_mask_ & kHookFixedUpdate) || !IsActiveInHierarchy()) {
        return;
    }
    
    for (auto& comp : components_) {
        comp->OnFixedUpdate(delta_time);
    }
}

void Entity::Update(float delta_time) {
    if (!(hook_mask_ & kHookUpdate) || !IsActiveInHierarchy()) {
        return;
    }
    
    for (auto& comp : components_) {
        comp->OnUpdate(delta_time);
    }
}

void Entity::LateUpdate(float delta_time) {
    if (!(hook_mask_ & kHookLateUpdate) || !IsActiveInHierarchy()) {
        return;
    }
    
    for (auto& comp : components_) {
        comp->OnLateUpdate(delta_time);
    }
}

void Entity::Destroy() {
    is_destroyed_ = true;
    g_destroy_generation.fetch_add(1, std::memory_order_acq_rel);
}

// ============================================================================
// Scene Implementation (partial - main file has full implementation)
// ============================================================================

Scene::Scene(const std::string& name) : name_(name) {
    spdlog::debug("Scene constructor: {}", name_);
}

Scene::~Scene() {
    Shutdown();
    spdlog::debug("Scene destructor: {}", name_);
}

std::shared_ptr<Scene> Scene::Create(const SceneConfig& config) {
    auto scene = std::make_shared<Scene>(config.name);
    scene->config_ = config;
    
    // Octree spatial partitioning disabled for MVP
    
    spdlog::info("Created scene: {}", config.name);
    return scene;
}

std::shared_ptr<Entity> Scene::CreateEntity(const std::string& name) {
    auto entity = std::make_shared<Entity>(name);
    AddEntity(entity);
    return entity;
}

void Scene::AddEntity(std::shared_ptr<Entity> entity) {
    // Undoing a delete that Stop has undone already must not add it a second time.
    if (!entity || !entities_by_id_.try_emplace(entity->GetId(), entity).second) return;
    
    entity->SetStreamedOut(false);   // it was put away in the scene it comes from
    entities_.push_back(entity);
    ++entity_list_version_;
    if (entity->GetPermanentId()) ++numbered_list_version_;
    detail::bump_hierarchy_generation();
    
    spdlog::debug("Added entity to scene: {} (ID: {})", entity->GetName(), entity->GetId());
}

Scene::Removed Scene::WithAllBelow(const std::vector<std::shared_ptr<Entity>>& entities) const {
    Removed out;
    std::unordered_map<const Entity*, std::size_t> found;   // -> out.objects
    const auto add = [&](const std::shared_ptr<Entity>& e, std::size_t child_place) {
        const auto here = entities_by_id_.find(e->GetId());
        if (here == entities_by_id_.end() || here->second != e || !found.try_emplace(e.get(), out.objects.size()).second) return;
        out.objects.push_back({e, e->GetParent(), 0, child_place});
    };
    for (const auto& e : entities) {
        if (!e) continue;
        std::size_t child_place = 0;
        if (const auto parent = e->GetParent()) {
            const auto& children = parent->GetChildren();
            child_place = static_cast<std::size_t>(std::find(children.begin(), children.end(), e) - children.begin());
        }
        add(e, child_place);
    }
    for (std::size_t i = 0; i < out.objects.size(); ++i) {
        const auto& children = out.objects[i].entity->GetChildren();
        for (std::size_t c = 0; c < children.size(); ++c) add(children[c], c);
    }

    // Looking for one after the other is quicker for a few: a dying enemy is a
    // handful of objects in a list of thousands.
    if (out.objects.size() <= 8) {
        for (auto& o : out.objects)
            o.place = static_cast<std::size_t>(std::find(entities_.begin(), entities_.end(), o.entity) - entities_.begin());
    } else {
        for (std::size_t i = 0; i < entities_.size(); ++i)
            if (const auto at = found.find(entities_[i].get()); at != found.end()) out.objects[at->second].place = i;
    }
    std::sort(out.objects.begin(), out.objects.end(), [](const auto& a, const auto& b) { return a.place < b.place; });
    return out;
}

void Scene::RemoveEntity(std::shared_ptr<Entity> entity) {
    (void)RemoveEntities({std::move(entity)});
}

// Taking out only the object itself left what hangs below it in the scene: still
// drawn, missing in the hierarchy, and saved with a parent that is not in the file.
Scene::Removed Scene::RemoveEntities(const std::vector<std::shared_ptr<Entity>>& entities) {
    Removed out = WithAllBelow(entities);
    if (out.objects.empty()) return out;

    auto gone = out.objects.begin();
    std::size_t to = gone->place;
    for (std::size_t from = to; from < entities_.size(); ++from) {
        if (gone != out.objects.end() && gone->place == from) ++gone;
        else entities_[to++] = std::move(entities_[from]);
    }
    entities_.resize(to);
    for (const auto& o : out.objects) {
        entities_by_id_.erase(o.entity->GetId());
        if (o.entity->GetPermanentId()) ++numbered_list_version_;
        spdlog::debug("Removed entity from scene: {} (ID: {})", o.entity->GetName(), o.entity->GetId());
    }
    ++entity_list_version_;
    detail::bump_hierarchy_generation();

    // Each comes off a parent that stays; what is below it goes on hanging on it.
    for (const auto& o : out.objects)
        if (o.parent && GetEntityById(o.parent->GetId()) == o.parent) o.entity->SetParent(nullptr);
    return out;
}

void Scene::PutBack(const Removed& removed) {
    std::vector<const Removed::Object*> back;
    for (const auto& o : removed.objects) {
        if (!o.entity || !entities_by_id_.try_emplace(o.entity->GetId(), o.entity).second) continue;
        back.push_back(&o);
        if (o.entity->GetPermanentId()) ++numbered_list_version_;
    }
    if (back.empty()) return;

    std::vector<std::shared_ptr<Entity>> list;
    list.reserve(entities_.size() + back.size());
    auto next = back.begin();
    for (auto& e : entities_) {
        for (; next != back.end() && (*next)->place <= list.size(); ++next) list.push_back((*next)->entity);
        list.push_back(std::move(e));
    }
    for (; next != back.end(); ++next) list.push_back((*next)->entity);
    entities_ = std::move(list);
    ++entity_list_version_;
    detail::bump_hierarchy_generation();

    // First to last among the children, so each finds those before it in place.
    std::stable_sort(back.begin(), back.end(), [](const auto* a, const auto* b) { return a->child_place < b->child_place; });
    for (const auto* o : back) {
        o->entity->SetStreamedOut(false);
        if (o->parent && o->entity->GetParent() != o->parent && GetEntityById(o->parent->GetId()) == o->parent)
            o->entity->SetParent(o->parent, o->child_place);
    }
}

void Scene::SetEntities(std::vector<std::shared_ptr<Entity>> entities) {
    if (entities == entities_) return;
    std::unordered_map<uint32_t, std::shared_ptr<Entity>> by_id;
    by_id.reserve(entities.size());
    for (const auto& e : entities) by_id.emplace(e->GetId(), e);
    for (const auto& e : entities)
        if (!entities_by_id_.count(e->GetId())) e->SetStreamedOut(false);
    entities_ = std::move(entities);
    entities_by_id_ = std::move(by_id);
    ++entity_list_version_;
    ++numbered_list_version_;
    detail::bump_hierarchy_generation();
}

std::shared_ptr<Entity> Scene::GetEntityById(uint32_t id) const {
    auto it = entities_by_id_.find(id);
    return it != entities_by_id_.end() ? it->second : nullptr;
}

std::shared_ptr<Entity> Scene::GetEntityByPermanentId(uint64_t id) {
    if (id == 0) return nullptr;
    const uint64_t gen = detail::permanent_id_generation();
    if (by_permanent_list_ != numbered_list_version_ || by_permanent_gen_ != gen) {
        by_permanent_id_.clear();
        for (const auto& e : entities_)
            if (e && e->GetPermanentId()) by_permanent_id_.emplace(e->GetPermanentId(), e.get());
        by_permanent_list_ = numbered_list_version_;
        by_permanent_gen_  = gen;
    }
    const auto it = by_permanent_id_.find(id);
    return it != by_permanent_id_.end() ? it->second->shared_from_this() : nullptr;
}

std::shared_ptr<Entity> Scene::GetEntityByName(const std::string& name) const {
    for (const auto& entity : entities_) {
        if (entity->GetName() == name) {
            return entity;
        }
    }
    return nullptr;
}

std::vector<std::shared_ptr<Entity>> Scene::QueryAABB(const glm::vec3& min, const glm::vec3& max) const {
    // Spatial queries disabled for MVP
    return {};
}

std::vector<std::shared_ptr<Entity>> Scene::QuerySphere(const glm::vec3& center, float radius) const {
    // Spatial queries disabled for MVP
    return {};
}

std::vector<std::shared_ptr<Entity>> Scene::QueryFrustum(const glm::mat4& view_proj) const {
    // Simplified frustum culling - would need proper frustum extraction in production
    return entities_;
}

void Scene::Initialize() {
    if (is_initialized_) return;
    
    is_initialized_ = true;
    spdlog::info("Initialized scene: {}", name_);
}

void Scene::Update(float delta_time) {
    // Cap frame time
    delta_time = std::min(delta_time, config_.max_frame_time);
    
    // Accumulate time for fixed updates
    accumulated_time_ += delta_time;
    
    // Each pass below visits only the entities with a component that overrides
    // its hook. It used to visit every entity, every pass: one per fixed step
    // (more steps the slower the frame), then Update, then LateUpdate -- each
    // visit a cache miss on a large Entity, a parent-chain walk and a virtual
    // call per component into, almost always, an empty default. Nothing in the
    // engine overrides OnFixedUpdate at all. At 20k entities that was ~6 ms a
    // frame in edit mode for no work. The lists are re-checked before every
    // pass, so an entity or component added by an earlier pass is picked up.
    while (accumulated_time_ >= config_.fixed_timestep) {
        RefreshHookedEntities();
        for (auto& entity : hooked_fixed_) {
            entity->FixedUpdate(config_.fixed_timestep);
        }
        accumulated_time_ -= config_.fixed_timestep;
    }

    // Perform variable updates
    UpdateEntities(delta_time);

    // Late updates
    RefreshHookedEntities();
    for (auto& entity : hooked_late_) {
        entity->LateUpdate(delta_time);
    }
    
    // Update spatial partitioning
    UpdateSpatialPartitioning();
    
    // Process destroyed entities
    ProcessDestroyedEntities();
}

void Scene::Shutdown() {
    Clear();
    is_initialized_ = false;
    spdlog::info("Shutdown scene: {}", name_);
}

void Scene::Reload() {
    Shutdown();
    Initialize();
}

void Scene::Clear() {
    entities_.clear();
    ++entity_list_version_;
    ++numbered_list_version_;
    detail::bump_hierarchy_generation();
    entities_by_id_.clear();
    
    spdlog::info("Cleared scene: {}", name_);
}

void Scene::PrintHierarchy() const {
    spdlog::info("Scene hierarchy for '{}':", name_);
    
    auto print_entity = [this](const auto& print_func, const std::shared_ptr<Entity>& entity, int depth) -> void {
        std::string indent(depth * 2, ' ');
        spdlog::info("{}[{}] {} (Active: {})", indent, entity->GetId(), entity->GetName(), entity->IsActiveInHierarchy());
        
        for (const auto& child : entity->GetChildren()) {
            print_func(print_func, child, depth + 1);
        }
    };
    
    // Find root entities (no parent)
    for (const auto& entity : entities_) {
        if (!entity->GetParent()) {
            print_entity(print_entity, entity, 0);
        }
    }
}

Scene::Stats Scene::GetStats() const {
    Stats stats;
    stats.entity_count = static_cast<uint32_t>(entities_.size());
    
    for (const auto& entity : entities_) {
        if (entity->IsActiveInHierarchy()) {
            stats.active_entity_count++;
        }
        stats.component_count += static_cast<uint32_t>(entity->GetComponents().size());
    }
    
    stats.octree_nodes = 0;
    stats.octree_depth = 0;
    
    return stats;
}

void Scene::UpdateSpatialPartitioning() {
    // DISABLED: octree spatial partitioning temporarily disabled
    // if (!octree_) return;
    // octree_->Clear();
    // for (const auto& entity : entities_) {
    //     octree_->Insert(entity);
    // }
}

void Scene::RefreshHookedEntities() {
    const uint64_t gen = detail::component_set_generation();
    if (gen == hooked_component_gen_ && entity_list_version_ == hooked_list_version_)
        return;
    hooked_fixed_.clear();
    hooked_update_.clear();
    hooked_late_.clear();
    for (const auto& e : entities_) {
        if (!e) continue;
        const uint8_t m = e->HookMask();
        if (m & kHookFixedUpdate) hooked_fixed_.push_back(e);
        if (m & kHookUpdate)      hooked_update_.push_back(e);
        if (m & kHookLateUpdate)  hooked_late_.push_back(e);
    }
    hooked_component_gen_ = gen;
    hooked_list_version_  = entity_list_version_;
    ++hooked_rebuilds_;
}

void Scene::ProcessDestroyedEntities() {
    // Only an Entity::Destroy() call can make an entity destroyed, and every
    // one bumps the generation -- so an unchanged generation means there is
    // nothing to find, and the scan over every entity is skipped. Read before
    // scanning, so a Destroy() during the scan is caught next frame.
    const uint64_t gen = g_destroy_generation.load(std::memory_order_acquire);
    if (gen == seen_destroy_gen_) return;
    seen_destroy_gen_ = gen;

    std::vector<std::shared_ptr<Entity>> to_remove;

    for (const auto& entity : entities_) {
        if (entity->IsDestroyed()) {
            to_remove.push_back(entity);
        }
    }
    
    for (const auto& entity : to_remove) {
        RemoveEntity(entity);
    }
}

void Scene::UpdateEntities(float delta_time) {
    RefreshHookedEntities();
    for (auto& entity : hooked_update_) {
        entity->Update(delta_time);
    }
}

} // namespace schizo::scene
