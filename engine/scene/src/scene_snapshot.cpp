#include "scene_snapshot.h"

#include "entity.h"
#include "mesh_renderer_component.h"
#include "scene.h"
#include "transform.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace schizo::scene {

void SceneSnapshot::take(const std::shared_ptr<Scene>& scene) {
    clear();
    if (!scene) return;
    scene_ = scene;
    objects_.reserve(scene->GetEntities().size());
    for (const auto& e : scene->GetEntities()) {
        if (!e) continue;
        const Transform* t = std::as_const(*e).GetTransform();
        objects_.push_back({e, e->GetParent(), e->GetChildren(), t->GetLocalPosition(), t->GetLocalScale(),
                            t->GetLocalRotation(), e->IsActive()});
        last_id_ = std::max(last_id_, e->GetId());
    }
}

void SceneSnapshot::clear() {
    scene_.reset();
    objects_.clear();
    looks_.clear();
    last_id_ = 0;
}

void SceneSnapshot::keep(const std::shared_ptr<Entity>& entity) {
    if (!scene_ || !entity || entity->GetId() > last_id_) return;
    const auto [at, first] = looks_.try_emplace(entity.get());
    if (!first) return;
    Look& look = at->second;
    look.entity = entity;
    look.character = *std::as_const(*entity).GetSkinnedMeshComponent();
    if (const auto mesh = entity->GetComponent<MeshRendererComponent>()) {
        look.color = mesh->GetColor();
        look.emissive = mesh->GetEmissive();
        look.emissive_intensity = mesh->GetEmissiveIntensity();
    }
}

void SceneSnapshot::shift_origin(const glm::vec3& shift) {
    for (Object& o : objects_)
        if (!o.parent) o.position += shift;     // a child is where it is by its parent
}

// Everything that hangs in the wrong place comes off first, then each object
// goes where it belongs. One at a time, a parent and a child that Play swapped
// would have to be each other's child for a moment.
void SceneSnapshot::put_back_links(const std::vector<std::shared_ptr<Entity>>& made) {
    const auto detach_children = [](Entity& e) {
        const auto children = e.GetChildren();      // a copy: detaching changes the list
        for (auto c = children.rbegin(); c != children.rend(); ++c) (*c)->SetParent(nullptr);
    };
    for (const auto& e : made) {
        e->SetParent(nullptr);
        detach_children(*e);
    }
    for (const Object& o : objects_)
        if (o.entity->GetParent() != o.parent) o.entity->SetParent(nullptr);
    for (const Object& o : objects_)
        if (o.entity->GetChildren() != o.children) detach_children(*o.entity);
    for (const Object& o : objects_)
        for (const auto& child : o.children) child->SetParent(o.entity);
}

// SetActive reaches the children as well, so parents come before them.
void SceneSnapshot::put_back_switches() {
    if (std::none_of(objects_.begin(), objects_.end(), [](const Object& o) { return o.entity->IsActive() != o.active; })) return;
    std::unordered_map<const Entity*, const Object*> of;
    of.reserve(objects_.size());
    for (const Object& o : objects_) of.emplace(o.entity.get(), &o);
    std::vector<const Object*> next;
    for (const Object& o : objects_)
        if (!o.parent) next.push_back(&o);
    while (!next.empty()) {
        const Object* o = next.back();
        next.pop_back();
        o->entity->SetActive(o->active);
        for (const auto& child : o->children)
            if (const auto at = of.find(child.get()); at != of.end()) next.push_back(at->second);
    }
}

SceneSnapshot::Changes SceneSnapshot::put_back() {
    if (!scene_) return {};
    std::vector<std::shared_ptr<Entity>> list, made;
    std::unordered_set<const Entity*> mine;
    list.reserve(objects_.size());
    mine.reserve(objects_.size());
    for (const Object& o : objects_) {
        list.push_back(o.entity);
        mine.insert(o.entity.get());
    }
    std::size_t still_there = 0;
    for (const auto& e : scene_->GetEntities()) {
        if (mine.count(e.get())) ++still_there;
        else if (e) made.push_back(e);
    }

    put_back_links(made);
    scene_->SetEntities(std::move(list));
    for (const Object& o : objects_) {
        Transform* t = o.entity->GetTransform();
        t->SetLocalPosition(o.position);
        t->SetLocalRotation(o.rotation);
        t->SetLocalScale(o.scale);
    }
    put_back_switches();

    for (const auto& [_, look] : looks_) {
        *look.entity->GetSkinnedMeshComponent() = look.character;
        if (const auto mesh = look.entity->GetComponent<MeshRendererComponent>()) {
            mesh->SetColor(look.color);
            mesh->SetEmissive(look.emissive);
            mesh->SetEmissiveIntensity(look.emissive_intensity);
        }
    }
    looks_.clear();
    return {made.size(), objects_.size() - still_there};
}

} // namespace schizo::scene
