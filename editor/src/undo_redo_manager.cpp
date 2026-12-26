#include "undo_redo_manager.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace schizo::editor {

void UndoRedoManager::SetOpenEdits(std::function<void()> finish, std::function<void()> drop) {
    finish_open_ = std::move(finish);
    drop_open_ = std::move(drop);
}

void UndoRedoManager::FinishOpenEdits() {
    if (!finish_open_ || std::exchange(finishing_, true)) return;
    finish_open_();
    finishing_ = false;
}

void UndoRedoManager::PushFinished(std::unique_ptr<EditorCommand> command) {
    if (!command) return;
    if (grouping_) { group_.push_back(std::move(command)); return; }
    undo_stack_.push_back(std::move(command));
    redo_stack_.clear();
    ForgetOldest();
}

void UndoRedoManager::BeginGroup() {
    FinishOpenEdits();
    group_.clear();
    grouping_ = true;
}

void UndoRedoManager::EndGroup(const std::function<std::string(const std::vector<std::string>&)>& name) {
    if (!std::exchange(grouping_, false)) return;
    auto all = std::exchange(group_, {});
    if (all.empty()) return;
    std::vector<std::string> what;
    for (const auto& c : all) what.push_back(c->GetDescription());
    PushFinished(std::make_unique<CommandGroup>(std::move(all), name(what)));
}

void UndoRedoManager::CancelGroup() {
    if (!std::exchange(grouping_, false)) return;
    const auto all = std::exchange(group_, {});
    for (auto c = all.rbegin(); c != all.rend(); ++c) (*c)->Undo();
}

void UndoRedoManager::ForgetOldest() {
    if (playing_) return;                 // before_play_ counts them
    std::size_t kept = 0, first = undo_stack_.size();
    while (first > 0) {
        const std::size_t one = undo_stack_[first - 1]->Bytes();
        if (kept + one > limit && first < undo_stack_.size()) break;
        kept += one;
        --first;
    }
    undo_stack_.erase(undo_stack_.begin(), undo_stack_.begin() + static_cast<std::ptrdiff_t>(first));
}

void UndoRedoManager::PushExecuted(std::unique_ptr<EditorCommand> command) {
    if (!command) return;
    // Deliberately does NOT call Execute() — see the header.
    FinishOpenEdits();
    PushFinished(std::move(command));
}

void UndoRedoManager::ExecuteCommand(std::unique_ptr<EditorCommand> command) {
    if (!command) return;
    FinishOpenEdits();
    
    // Execute the command
    command->Execute();
    
    // Add to undo stack, and clear the redo stack
    PushFinished(std::move(command));
}

void UndoRedoManager::Undo() {
    FinishOpenEdits();
    if (!CanUndo()) return;
    
    // Get last command from undo stack
    auto command = std::move(undo_stack_.back());
    undo_stack_.pop_back();
    
    // Undo it
    command->Undo();
    
    // Move to redo stack
    redo_stack_.push_back(std::move(command));
}

void UndoRedoManager::Redo() {
    FinishOpenEdits();       // a new step: then there is nothing to redo any more
    if (redo_stack_.empty()) return;
    
    // Get last command from redo stack
    auto command = std::move(redo_stack_.back());
    redo_stack_.pop_back();
    
    // Execute it
    command->Execute();
    
    // Move to undo stack
    undo_stack_.push_back(std::move(command));
}

std::string UndoRedoManager::GetUndoDescription() const {
    if (!CanUndo()) return "Undo";
    return "Undo: " + undo_stack_.back()->GetDescription();
}

std::string UndoRedoManager::GetRedoDescription() const {
    if (redo_stack_.empty()) return "Redo";
    return "Redo: " + redo_stack_.back()->GetDescription();
}

void UndoRedoManager::BeginPlay() {
    if (std::exchange(playing_, true)) return;
    before_play_ = undo_stack_.size();
    redo_before_play_ = std::exchange(redo_stack_, {});
}

void UndoRedoManager::EndPlay() {
    if (!std::exchange(playing_, false)) return;
    const auto gone = [](const auto& step) { return step->StopTakesItBack(); };
    undo_stack_.erase(std::remove_if(undo_stack_.begin() + static_cast<std::ptrdiff_t>(before_play_), undo_stack_.end(), gone),
                      undo_stack_.end());
    std::erase_if(redo_stack_, gone);
    // Nothing of this Play is left: what could be redone before it still can.
    if (undo_stack_.size() == before_play_ && redo_stack_.empty()) redo_stack_ = std::move(redo_before_play_);
    redo_before_play_.clear();
    before_play_ = 0;
}

void UndoRedoManager::Clear() {
    if (drop_open_) drop_open_();
    undo_stack_.clear();
    redo_stack_.clear();
    redo_before_play_.clear();
    before_play_ = 0;
}

} // namespace schizo::editor
