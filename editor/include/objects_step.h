#pragma once

// ============================================================================
// Undo for objects that were made or deleted.
//
// The step holds the objects themselves, with everything below them, and undo
// and redo take the same ones out of the scene and put them back where they
// were. Until 0.9.49 redoing "Create Cube" made a new cube: what had been done to
// the first one was lost, and the steps after it found nothing to act on.
// ============================================================================

#include "scene.h"
#include "undo_redo_manager.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace schizo::editor {

class ObjectsStep final : public EditorCommand {
public:
    enum class Kind { Made, Deleted };
    using Objects = std::vector<std::shared_ptr<scene::Entity>>;
    /// Told after they came into the scene (`here`) or left it: all of them, those
    /// on top first.
    using Changed = std::function<void(const Objects& objects, bool here)>;

    /// Made: the objects are in the scene, and the step is recorded
    /// (UndoRedoManager::PushExecuted). Deleted: executing it takes them out.
    /// `stop_takes_it_back`: not in the prefab open in the Inspector, where Play is not.
    ObjectsStep(Kind kind, std::shared_ptr<scene::Scene> scene, Objects objects, std::string description,
                Changed changed = {}, bool stop_takes_it_back = true);

    void Execute() override { kind_ == Kind::Made ? bring() : take(); }
    void Undo() override { kind_ == Kind::Made ? take() : bring(); }
    std::string GetDescription() const override { return description_; }
    bool StopTakesItBack() const override { return stop_takes_it_back_; }

private:
    void take();
    void bring();
    void tell(bool here) const;

    Kind                          kind_;
    std::shared_ptr<scene::Scene> scene_;
    Objects                       objects_;
    scene::Scene::Removed         where_;   // what was taken out last, and from where
    std::string                   description_;
    Changed                       changed_;
    bool                          stop_takes_it_back_;
};

}  // namespace schizo::editor
