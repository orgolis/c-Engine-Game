#include "objects_step.h"

#include "entity.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace schizo::editor {

ObjectsStep::ObjectsStep(Kind kind, std::shared_ptr<scene::Scene> scene, Objects objects, std::string description,
                         Changed changed, bool stop_takes_it_back)
    : kind_(kind), scene_(std::move(scene)), objects_(std::move(objects)), where_(scene_->WithAllBelow(objects_)),
      description_(std::move(description)), changed_(std::move(changed)), stop_takes_it_back_(stop_takes_it_back) {}

// Whatever hangs below them by now goes along. None of them there: Stop has
// taken out what Play had made, and they come back as they were known last.
void ObjectsStep::take() {
    auto now = scene_->RemoveEntities(objects_);
    if (now.objects.empty()) return;
    where_ = std::move(now);
    tell(false);
}

void ObjectsStep::bring() {
    scene_->PutBack(where_);
    tell(true);
}

void ObjectsStep::tell(bool here) const {
    if (!changed_) return;
    std::unordered_set<const scene::Entity*> among;
    Objects all;
    for (const auto& o : where_.objects) {
        among.insert(o.entity.get());
        all.push_back(o.entity);
    }
    std::stable_partition(all.begin(), all.end(), [&](const auto& e) { return !among.count(e->GetParent().get()); });
    changed_(all, here);
}

}  // namespace schizo::editor
