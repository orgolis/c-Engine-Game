#pragma once
// ============================================================================
// unsaved_question -- nothing takes unsaved work away without asking.
//
// New Scene, Open Scene, closing the project and closing the editor went ahead at
// once, and everything since the last save went with them. Now each of them says
// what it is about to do. When everything is saved it happens right away, in the
// same frame; otherwise after the answer: Save, Don't save or Cancel.
//
// It knows neither scenes nor files: whoever asks lists what is not saved, each
// with what saves it. savescene_check answers it with the mouse.
// ============================================================================

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace schizo::editor {

struct UnsavedWork {
    std::string           name;   // "north.scene"
    std::function<bool()> save;   // false when that did not work; it says why itself

    // For the copies that are made as long as it is not saved (autosave.h).
    std::string   kind = {};          // "scene", "logic script", ...: who can open a copy again
    std::string   original = {};      // its own file. Empty: it has none yet
    std::uint64_t version = 0;        // another number after every change
    std::function<std::string(const std::string& file)> copy = {};   // writes it there; what it returns is why that did not work
};

class UnsavedQuestion {
public:
    /// `what` is about to happen, as a sentence: "Opening south.scene closes it."
    /// `unsaved` is asked again every frame, `then` does it. A question that is
    /// still open gives way to the new one.
    void ask(std::string what, std::function<std::vector<UnsavedWork>()> unsaved, std::function<void()> then);

    bool open() const { return static_cast<bool>(then_); }

    /// Once a frame, after the rest of the interface: goes on, or asks.
    void frame();

private:
    void go();
    void cancel();

    std::string                               what_;
    std::function<std::vector<UnsavedWork>()> unsaved_;
    std::function<void()>                     then_;
    bool                                      shown_ = false;
};

}  // namespace schizo::editor
