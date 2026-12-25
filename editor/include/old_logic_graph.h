#pragma once

/**
 * @file old_logic_graph.h
 * @brief Scenes up to v0.9.54 could have a logic graph of their own
 *        (`north.scene.logic`). Logic scripts (.lgraph) have replaced it.
 *
 * Opening such a scene makes a script of that graph; see EditorScene.
 */

#include "vscript/graph.h"

#include <string>

namespace schizo::editor {

/// The script that does what the graph in `text` (a whole .logic file) did.
/// False when there is no node in it.
bool script_from_old_logic(const std::string& text, const std::string& name, schizo::vs::Script& out);

}  // namespace schizo::editor
