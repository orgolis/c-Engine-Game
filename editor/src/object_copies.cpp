#include "object_copies.h"

#include "entity.h"
#include "scene.h"
#include "scene_serializer.h"

#include <algorithm>
#include <map>
#include <string_view>
#include <utility>

namespace schizo::editor {

namespace {

// "Crate 12" is "Crate" and 12, "Crate" is "Crate" and 1.
std::pair<std::string, unsigned> without_number(const std::string& name) {
    std::size_t at = name.size();
    while (at > 0 && name[at - 1] >= '0' && name[at - 1] <= '9') --at;
    const std::size_t digits = name.size() - at;
    if (digits == 0 || digits > 9 || at < 2 || name[at - 1] != ' ') return {name, 1};
    unsigned number = 0;
    for (const char c : std::string_view(name).substr(at)) number = number * 10 + static_cast<unsigned>(c - '0');
    return {name.substr(0, at - 1), number};
}

// Of `below`, which has everything below some objects as well: those objects.
std::vector<const scene::Scene::Removed::Object*> on_top(const scene::Scene::Removed& below) {
    std::unordered_set<const scene::Entity*> among;
    for (const auto& o : below.objects) among.insert(o.entity.get());
    std::vector<const scene::Scene::Removed::Object*> top;
    for (const auto& o : below.objects)
        if (!among.count(o.parent.get())) top.push_back(&o);
    return top;
}

SceneObjects entities_of(const std::vector<const scene::Scene::Removed::Object*>& objects) {
    SceneObjects out;
    for (const auto* o : objects) out.push_back(o->entity);
    return out;
}

}  // namespace

CopyNames::CopyNames(const scene::Scene& scene) {
    for (const auto& e : scene.GetEntities()) take(e->GetName());
}

void CopyNames::take(const std::string& name) {
    const auto [base, number] = without_number(name);
    unsigned& highest = highest_[base];
    highest = std::max(highest, number);
    taken_.insert(name);
}

std::string CopyNames::next(const std::string& name) {
    std::string out = name;
    if (taken_.count(name)) {
        const std::string base = without_number(name).first;
        out = base + " " + std::to_string(highest_[base] + 1);
    }
    take(out);
    return out;
}

SceneObjects copy_beside(const std::shared_ptr<scene::Scene>& scene, const SceneObjects& objects, std::size_t times,
                         ObjectGameplay* gameplay) {
    SceneObjects made;
    if (!scene || times == 0) return made;
    const scene::Scene::Removed all = scene->WithAllBelow(objects);
    const auto originals = on_top(all);

    // Where the copies go. In the list: behind the original and what follows it there of
    // the objects below it. In the hierarchy: the next children of the same parent.
    struct Behind {
        std::size_t place = 0;
        std::size_t child_place = 0;
    };
    std::vector<Behind> behind(originals.size());
    std::map<std::pair<const scene::Entity*, std::size_t>, std::size_t> children;    // (parent, place) -> originals
    const auto is_below = [](const scene::Entity& e, const scene::Entity* top) {
        for (auto up = e.GetParent(); up; up = up->GetParent())
            if (up.get() == top) return true;
        return false;
    };
    for (std::size_t i = 0; i < originals.size(); ++i) {
        const auto* o = originals[i];
        std::size_t last = static_cast<std::size_t>(o - all.objects.data());
        while (last + 1 < all.objects.size() && all.objects[last + 1].place == all.objects[last].place + 1 &&
               is_below(*all.objects[last + 1].entity, o->entity.get()))
            ++last;
        behind[i].place = all.objects[last].place + 1;
        if (o->parent) children[{o->parent.get(), o->child_place}] = i;
    }
    const scene::Entity* parent = nullptr;
    std::size_t before = 0;      // copies that get in among its children before this one
    for (const auto& [at, i] : children) {
        if (at.first != parent) before = 0;
        parent = at.first;
        behind[i].child_place = at.second + 1 + before;
        before += times;
    }

    CopyNames names(*scene);
    SceneSerializer::ReadObjects(SceneSerializer::WriteObjects(entities_of(originals), gameplay), times, gameplay,
                                 [&](std::vector<SceneObjects>& copies) {
        // A copy has the originals one after the other, each with what is below it.
        std::vector<std::size_t> read(copies.size(), 0);
        scene::Scene::Removed in;
        for (std::size_t i = 0; i < originals.size(); ++i)
            for (std::size_t c = 0; c < copies.size(); ++c) {
                const SceneObjects& copy = copies[c];
                const auto& top = copy[read[c]];
                top->SetName(names.next(top->GetName()));
                made.push_back(top);
                in.objects.push_back({top, originals[i]->parent, behind[i].place + in.objects.size(), behind[i].child_place + c});
                while (++read[c] < copy.size() && copy[read[c]]->GetParent())
                    in.objects.push_back({copy[read[c]], copy[read[c]]->GetParent(), behind[i].place + in.objects.size(), 0});
            }
        scene->PutBack(in);
    });
    return made;
}

CopiedObjects copy_objects(const scene::Scene& scene, const SceneObjects& objects, ObjectGameplay* gameplay, const glm::vec3& moved) {
    CopiedObjects out;
    const scene::Scene::Removed all = scene.WithAllBelow(objects);
    const auto top = on_top(all);
    if (top.empty()) return out;
    for (const auto* o : top) {
        const scene::Transform& t = *std::as_const(*o->entity).GetTransform();
        if (o->parent) out.places.push_back({t.GetWorldPosition() - moved, t.GetWorldRotation(), t.GetWorldScale(), true});
        else           out.places.push_back({t.GetLocalPosition() - moved, t.GetLocalRotation(), t.GetLocalScale(), false});
    }
    out.what = top.size() == 1 ? top.front()->entity->GetName() : std::to_string(top.size()) + " objects";
    out.text = SceneSerializer::WriteObjects(entities_of(top), gameplay);
    return out;
}

SceneObjects paste_objects(const std::shared_ptr<scene::Scene>& scene, const CopiedObjects& copied, ObjectGameplay* gameplay,
                           const std::shared_ptr<scene::Entity>& parent, const glm::vec3& moved) {
    SceneObjects made;
    if (!scene) return made;
    CopyNames names(*scene);
    SceneSerializer::ReadObjects(copied.text, 1, gameplay, [&](std::vector<SceneObjects>& copies) {
        for (const auto& e : copies.front()) {
            scene->AddEntity(e);
            if (e->GetParent()) continue;      // it hangs on one of the others
            // (Copy has a place for each. A text from the clipboard can be anything.)
            const CopiedObjects::Place was = made.size() < copied.places.size() ? copied.places[made.size()] : CopiedObjects::Place{};
            made.push_back(e);
            e->SetName(names.next(e->GetName()));
            if (!parent || !was.had_parent) {
                scene::Transform& t = *e->GetTransform();
                t.SetLocalPosition(parent ? was.position : was.position + moved);
                t.SetLocalRotation(was.rotation);
                t.SetLocalScale(was.scale);
            }
            if (parent) e->SetParent(parent);
        }
    });
    return made;
}

}  // namespace schizo::editor
