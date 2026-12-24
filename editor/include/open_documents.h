#pragma once

// ============================================================================
// What is open in the editor and has a file of its own: the scene, and beside it a
// material graph, a state machine, an items file, a sequence, an effect, logic scripts.
//
// Every menu entry, button, key and question that saves, opens or leaves one of them
// comes through here. So each of them says how it went: a line on the screen when
// something is saved, and a window that stays when it is not (ShowNotSaved).
// ============================================================================

#include "document_bar.h"
#include "unsaved_question.h"

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct EditorState;                       // editor_state.h
struct GLFWwindow;

bool SaveSceneTo(EditorState& st, const std::string& path);
bool SaveSceneAs(EditorState& st, GLFWwindow* window);
/// Into the file the scene has; one that has none yet gets a name first.
bool SaveCurrentScene(EditorState& st, GLFWwindow* window);

/// Every way to open a scene ends here. When it does not work, the one that was
/// open stays, and a window says why (ShowNotSaved): the empty scene of an editor
/// that has just started looks as if everything were gone.
bool OpenSceneFile(EditorState& st, const std::string& path);

/// These ask first when the open scene is not saved.
void OpenScene(EditorState& st, const std::string& path);
void OpenSceneFromDialog(EditorState& st);
void NewScene(EditorState& st);

/// The material graph, the state machine, the items file or the sequence.
bool SaveDocument(EditorState& st, schizo::editor::DocumentFile& d);

/// What is not saved. `everything`: also what is open beside the scene, which only
/// closing the editor takes away.
std::vector<schizo::editor::UnsavedWork> UnsavedOf(EditorState& st, bool everything);

/// The scene is left: for another one, another project, or for good. Asks about what is
/// not saved, stops a running game -- what is saved is the scene as it was edited, not what
/// the game has made of it -- and then does `then`. `what` happens, as a sentence.
void LeaveScene(EditorState& st, bool everything, std::string what, std::function<void()> then);

/// A file or a folder was renamed or moved in the asset browser. What is open
/// from there goes on at the new place, and the project still finds its scene.
void FollowMovedFile(EditorState& st, const std::filesystem::path& from, const std::filesystem::path& to);
