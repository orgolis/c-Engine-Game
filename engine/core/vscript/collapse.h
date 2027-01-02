#pragma once

// ============================================================================
// vscript/collapse.h -- nodes of a graph become a function or a macro, and a
// node that calls or uses it stands in their place. The script does the same as
// before; where that is not possible it says why and changes nothing.
// ============================================================================

#include "vscript/graph.h"
#include "vscript/registry.h"

#include <string>
#include <vector>

namespace schizo::vs {

struct Collapsed {
    std::string why;         // empty: it was done
    int         function = -1;   // the new graph's index
    int         call = 0;        // the node that calls it
};

/// `whole`: the script with its parent and libraries (link.h), which the pins are worked out
/// against. `name`: what the function is called, made unique when it is taken.
Collapsed collapse_to_function(const Registry& reg, const Script& whole, Script& script, int graph, const std::vector<int>& nodes,
                               const std::string& name);

/// The same as a macro, which can have several ways in and out, and wait.
Collapsed collapse_to_macro(const Registry& reg, const Script& whole, Script& script, int graph, const std::vector<int>& nodes,
                            const std::string& name);

}  // namespace schizo::vs
