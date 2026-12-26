#pragma once
// ============================================================================
// The open scene for an AI assistant (assistant_link.h): what is in it, and changes to
// it. The changes go the way of the Inspector's: into the scene that is open, on the
// screen with the next frame, each request one step for Ctrl+Z.
//
// Nothing here knows the settings of a component. They are the lines of a scene file
// (SceneSerializer::WriteSettings), so what a component gains later works here, too.
// ============================================================================

#include <memory>
#include <string>
#include <vector>

struct EditorState;                       // editor_state.h
namespace schizo::scene { class Entity; }

namespace schizo::editor::assistant {

/// `#12 "Crate"`: how an object is called in all answers.
std::string called(const scene::Entity& object);

/// One object: #12, its ID in the file (x871), or its name when only one has it. Null: `why`
/// says what is wrong.
std::shared_ptr<scene::Entity> object_called(EditorState& st, const std::string& name, std::string& why);

/// A line for each object that all the words fit: name=Lamp has=Light model=crate tag=enemy
/// near=x,y,z,metres under=#12 selected limit=50.
std::string find_objects(EditorState& st, const std::vector<std::string>& words, bool& ok);

/// All settings of an object that are not as a new object has them (`all`: those too), in the
/// words that a change takes, and its gameplay components.
std::string show_object(EditorState& st, const scene::Entity& object, bool all);
/// The same for the scene: sky, fog, wind.
std::string show_scene(EditorState& st);

/// Does what the blocks say, all of it or, when one of them is wrong, nothing. The answer is
/// what has changed, from what to what.
std::string change_scene(EditorState& st, const std::string& blocks, bool& ok);

/// Metres above y = 0 of the ground at a place in the world.
float ground_at(EditorState& st, float x, float z);

/// The name in the Edit menu begins with this, so that a step of the assistant is known by it.
inline constexpr const char* kStep = "AI: ";

}  // namespace schizo::editor::assistant
