#pragma once

// ============================================================================
// UI Designer -- a game's menu or HUD (a .ui file) made with the mouse.
//
// The screen as the game shows it, with handles to move and resize what is on it, a list
// of its elements and the values of the one that is picked. What it writes is the same
// text file somebody could type: comments and everything else in it stay (ui/ui_source.h).
//
// The document's text is what counts; the picture is made from it again when it changes.
// Saving, and the question about what is not saved, are those of every other document
// (open_documents.h).
// ============================================================================

#include "document_bar.h"

#include <memory>
#include <string>

struct EditorState;   // editor_state.h

namespace schizo::editor {

inline constexpr const char* kUiExtension = ".ui";

struct UiDesignerView;    // what is picked, the steps back, the picture (ui_designer.cpp)

struct UiDesignerState {
    std::string                     text;              // the file
    std::shared_ptr<UiDesignerView> view;              // null: looked at anew
    bool                            has_keys = false;  // Ctrl+Z and the others are for this window
};

/// A menu to begin with: a dark background, a title and two buttons.
std::string starter_ui_text();

}  // namespace schizo::editor

/// The window, while it is open. Once a frame.
void DrawUiDesigner(EditorState& st);
/// The file was saved: a game that shows it shows it as it is now.
void UiDocumentSaved(EditorState& st, const std::string& path, const std::string& text);
