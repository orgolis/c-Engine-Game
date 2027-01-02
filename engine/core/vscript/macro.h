#pragma once

// ============================================================================
// vscript/macro.h -- a macro is a graph whose nodes are put in the place of
// every node that uses it.
//
// A function is called; a macro is written out. So it can have several flow
// pins going in and out, a Delay in it waits, and a Do Once in it counts for
// each place on its own. Its "Inputs" node is fn.entry and its "Outputs" node
// fn.return, as in a function.
//
// An input is worked out each time a node inside asks for it, not once at the
// beginning: what a wire does everywhere else. A local variable of a macro
// keeps its value from one run to the next in an event graph (each use has its
// own), and lives as long as the call in a function.
//
// The compiler writes macros out before it does anything else. Every node made
// for that keeps the place its author knows it by (Where), which is what
// messages, breakpoints and the debugger go by.
// ============================================================================

#include "vscript/graph.h"
#include "vscript/program.h"
#include "vscript/registry.h"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace schizo::vs {

/// A graph with its macros written out.
struct WrittenOut {
    Graph                                graph;
    std::unordered_map<int, Where>       origin;     // the nodes that were not in the graph itself
    std::unordered_map<int, std::string> stands_for; // the ones that carry an input or output of a macro: its name
};

/// `uses` (Program::uses) grows by every macro that was written out. `error` is told about a use
/// that cannot be: the node stays as it is.
WrittenOut write_out_macros(const Registry& reg, const Script& script, int graph, std::vector<Where>& uses,
                            const std::function<void(Where, std::string)>& error);

/// The name a macro's local variable has where the macro was written out, and back:
/// "" when `name` is not one of use `use`.
std::string macro_local(int use, const std::string& name);
std::string macro_local_of(int use, const std::string& name);

}  // namespace schizo::vs
