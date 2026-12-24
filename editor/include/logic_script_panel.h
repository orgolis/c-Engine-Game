#pragma once
// ============================================================================
// logic_script_panel -- the graph editor for ".lgraph" logic scripts.
//
// Edits one script file at a time: its variables, its event graphs and
// functions, and the nodes and wires in them. It compiles the script after
// every change and marks the nodes the compiler complains about, so a graph
// that will not run says so while it is being built, not in Play mode.
//
// While the game plays it is also the debugger (logic_debug.h): breakpoints
// with F9, Continue and Step when one is hit, a glow on the nodes that just
// ran, and the value of a pin under the mouse.
// ============================================================================

#include "unsaved_question.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace schizo::editor {

/// Draw the panel. `open` is cleared when the user closes it.
void draw_logic_script_panel(bool* open);
/// Bring `path` up in a tab of the panel: the tab that already has it, or a
/// new one (an empty script if the file does not exist yet).
void open_logic_script(const std::string& path, bool* open_flag);
/// The text of a new, empty logic script (Begin Play and Tick, nothing wired),
/// for whoever creates the file: the asset browser, the Inspector.
std::string new_logic_script_text(const std::string& name);
/// The open scripts with changes that are not saved, each with what saves it.
std::vector<UnsavedWork> unsaved_logic_scripts();
/// Their kind in a copy of what is not saved (autosave.h), and one of those open again: in
/// a tab, as the script `path`, and still not saved. False when it cannot be read.
inline constexpr const char* kLogicScriptKind = "logic script";
bool open_logic_script_copy(const std::string& path, const std::string& copy, bool* open_flag);
/// No script is open any more: the project they belong to is closed.
void close_logic_scripts();
/// How the panel names an object in its debugger ("Running on ..."): given an
/// entity id, its name. Without one the panel shows the id alone.
void set_logic_entity_namer(std::function<std::string(uint32_t)> name_of);
/// Put a breakpoint on a node of a script (opening it in a tab if it is not).
void add_logic_script_breakpoint(const std::string& path, int graph, int node);

}  // namespace schizo::editor
