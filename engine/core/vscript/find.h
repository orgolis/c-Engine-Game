#pragma once

// ============================================================================
// vscript/find.h -- find in a script: a word, or every place that uses a
// variable, a function, an event.
// ============================================================================

#include "vscript/graph.h"
#include "vscript/registry.h"

#include <string>
#include <vector>

namespace schizo::vs {

struct Found {
    int         graph = -1;   // index into the script's graphs; -1: what the script itself declares
    int         node = 0;     // a node, or
    int         box = 0;      // a comment box
    std::string text;         // "Print String: Text = hello"
};

/// Everywhere `words` stand: in a node's title, name, note and values, in comment boxes, and in
/// what the script declares. Capitals do not matter; several words must all be there.
std::vector<Found> find_in_script(const Registry& reg, const Script& script, const std::string& words);

enum class NameOf { Variable, Function, Event, Dispatcher, Macro };
/// Every node that uses it by name.
std::vector<Found> find_uses(const Registry& reg, const Script& script, NameOf what, const std::string& name);

/// "Set health", "Print String": what stands on a node.
std::string node_label(const Registry& reg, const Node& node);

/// Gives a function's or macro's parameter (`input`) or result another name, and every wire and value on it
/// with it: on the function's entry and return and on its calls. False when the name is taken.
bool rename_param(const Registry& reg, Script& script, int graph, bool input, const std::string& from, const std::string& to);

}  // namespace schizo::vs
