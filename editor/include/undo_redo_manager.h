#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace schizo::editor {

/**
 * @class EditorCommand
 * @brief Base class for editor commands that support undo/redo
 */
class EditorCommand {
public:
    virtual ~EditorCommand() = default;
    
    /**
     * Execute the command
     */
    virtual void Execute() = 0;
    
    /**
     * Undo the command
     */
    virtual void Undo() = 0;
    
    /**
     * Get command description for UI
     */
    virtual std::string GetDescription() const = 0;

    /**
     * Whether Stop takes it back when it was made while the game ran: objects that are
     * made, deleted, moved or hung elsewhere, and their gameplay components. Not the
     * ground, rivers and logic graphs: what Play changes there stays.
     */
    virtual bool StopTakesItBack() const { return false; }

    /**
     * About how much memory it keeps, when that is a lot: the ground of a terrain, a
     * painted mask. Beyond a limit the oldest steps go (UndoRedoManager::limit).
     */
    virtual std::size_t Bytes() const { return 0; }
};

/**
 * @class FunctionCommand
 * @brief Simple command wrapping execute/undo function pairs
 */
class FunctionCommand : public EditorCommand {
public:
    FunctionCommand(std::function<void()> execute_fn,
                   std::function<void()> undo_fn,
                   const std::string& description,
                   bool stop_takes_it_back = false,
                   std::size_t bytes = 0)
        : execute_fn_(execute_fn), undo_fn_(undo_fn), description_(description), stop_takes_it_back_(stop_takes_it_back), bytes_(bytes) {}
    
    void Execute() override { if (execute_fn_) execute_fn_(); }
    void Undo() override { if (undo_fn_) undo_fn_(); }
    std::string GetDescription() const override { return description_; }
    bool StopTakesItBack() const override { return stop_takes_it_back_; }
    std::size_t Bytes() const override { return bytes_; }

private:
    std::function<void()> execute_fn_;
    std::function<void()> undo_fn_;
    std::string description_;
    bool stop_takes_it_back_;
    std::size_t bytes_;
};

/// Several changes that are one step: redone first to last, undone last to first.
class CommandGroup final : public EditorCommand {
public:
    CommandGroup(std::vector<std::unique_ptr<EditorCommand>> commands, std::string description)
        : commands_(std::move(commands)), description_(std::move(description)) {}

    void Execute() override { for (auto& c : commands_) c->Execute(); }
    void Undo() override { for (auto c = commands_.rbegin(); c != commands_.rend(); ++c) (*c)->Undo(); }
    std::string GetDescription() const override { return description_; }
    bool StopTakesItBack() const override {
        return std::all_of(commands_.begin(), commands_.end(), [](const auto& c) { return c->StopTakesItBack(); });
    }
    std::size_t Bytes() const override {
        std::size_t n = 0;
        for (const auto& c : commands_) n += c->Bytes();
        return n;
    }

private:
    std::vector<std::unique_ptr<EditorCommand>> commands_;
    std::string description_;
};

/**
 * @class UndoRedoManager
 * @brief Manages command history for undo/redo functionality
 */
class UndoRedoManager {
public:
    /**
     * Execute a command and add to undo stack
     */
    void ExecuteCommand(std::unique_ptr<EditorCommand> command);
    
    /**
     * Record a command whose effect has ALREADY happened.
     *
     * An inspector field edit is applied by the widget as the user drags it —
     * by the time an undo entry exists, the new value is already in the
     * component. Routing that through ExecuteCommand would re-apply it, which
     * is harmless for an idempotent write but wrong in principle and wrong the
     * moment a command is not idempotent. This records the history without
     * re-running the action.
     */
    void PushExecuted(std::unique_ptr<EditorCommand> command);

    /**
     * What is being changed by hand right now -- a slider that is held, a name that is
     * being typed -- is no step yet. `finish` makes one of it, with PushFinished. It runs
     * before anything else happens to the history, or the steps would come in the wrong
     * order: Undo in the middle of a drag takes back the drag. `drop` forgets it, when the
     * history is cleared.
     */
    void SetOpenEdits(std::function<void()> finish, std::function<void()> drop);
    void FinishOpenEdits();

    /**
     * PushExecuted for the step of an open edit. It leaves the others open.
     */
    void PushFinished(std::unique_ptr<EditorCommand> command);

    /**
     * All steps from here to EndGroup are one, called `name` of what they were. Or, with
     * CancelGroup, none: what they did is undone. For changes that only make sense together.
     */
    void BeginGroup();
    void EndGroup(const std::function<std::string(const std::vector<std::string>&)>& name);
    void CancelGroup();
    bool Grouping() const { return grouping_; }

    /**
     * Undo last command
     */
    void Undo();
    
    /**
     * Redo last undone command
     */
    void Redo();
    
    /**
     * Play works on the scene itself, and Stop puts it back. So while the game runs,
     * undo goes back to where Play began and no further: a step from before it would
     * be undone in a scene that Stop replaces, and be missing afterwards. EndPlay,
     * once the scene is back, forgets the steps of this Play that Stop has taken back
     * (EditorCommand::StopTakesItBack). The others stay, with what they changed.
     */
    void BeginPlay();
    void EndPlay();
    bool HasStepsFromBeforePlay() const { return before_play_ > 0; }

    /**
     * Check if undo is possible
     */
    bool CanUndo() const { return undo_stack_.size() > before_play_; }
    
    /**
     * Check if redo is possible
     */
    bool CanRedo() const { return !redo_stack_.empty(); }
    
    /**
     * Get description of next undo operation
     */
    std::string GetUndoDescription() const;
    
    /**
     * Get description of next redo operation
     */
    std::string GetRedoDescription() const;
    
    /**
     * Clear all history
     */
    void Clear();
    
    /**
     * Get undo stack size
     */
    size_t GetUndoCount() const { return undo_stack_.size(); }

    /**
     * What the steps may keep together, in bytes (EditorCommand::Bytes). Beyond it the oldest
     * go, and never the last one; not while the game runs.
     */
    std::size_t limit = std::size_t(1) << 30;

private:
    void ForgetOldest();
    std::vector<std::unique_ptr<EditorCommand>> undo_stack_;
    std::vector<std::unique_ptr<EditorCommand>> redo_stack_;
    std::vector<std::unique_ptr<EditorCommand>> group_;
    bool                                        grouping_ = false;
    // While the game runs: how many steps are from before it, and what could be redone then.
    bool        playing_ = false;
    std::size_t before_play_ = 0;
    std::vector<std::unique_ptr<EditorCommand>> redo_before_play_;
    std::function<void()> finish_open_, drop_open_;
    bool finishing_ = false;      // the steps that finish_open_ makes come here, too
};

} // namespace schizo::editor
