#pragma once

// ============================================================================
// vscript/interface.h -- what a script promises others that it can do.
//
// An interface is a logic script whose functions and custom events are the
// promise: their names, what they are handed, what they give back. A script
// that names the file (Script::interfaces) has them:
//   - a function of its own by that name is the one that runs; for one it does
//     not have, what the interface itself does stands in (link.h),
//   - Program::interfaces knows it, so "Implements Interface" can ask any
//     object, and "Objects with Interface" finds them all.
//
// Whoever calls takes the pins from the interface as well (Node::iface), and
// they are taken again each time the scripts are linked: when the interface
// changes, every caller follows.
//
// An interface goes by its file's name, without folder and ending.
// ============================================================================

#include "vscript/graph.h"
#include "vscript/link.h"

#include <string>
#include <vector>

namespace schizo::vs {

/// "assets/scripts/Door.lgraph" -> "door".
std::string interface_name(const std::string& file);

/// One function or event of an interface.
struct Promise {
    std::string        name;
    bool               event = false;
    bool               pure = false;
    std::vector<Param> in, out;
};
/// What `interface_script` promises. Its types are numbered as in that script.
std::vector<Promise> promises_of(const Script& interface_script);

/// Renumber the types of `params`, which come from `from`, for `into`. An enum or struct `into`
/// does not have yet (by name) is added to it.
void take_types(const Script& from, Script& into, std::vector<Param>& params);

/// How a script keeps one promise.
enum class Kept { Yes, Missing, Different };
/// `whole`: the script with its parent and libraries. `why` is filled when it is different.
Kept kept(const Script& whole, const Script& interface_script, const Promise& p, std::string& why);

/// Makes `script` have it: adds the function or event, or gives the one it has the interface's pins.
/// Returns the graph's index.
int keep(Script& script, const Script& interface_script, const Promise& p);

/// Gives every node that took its pins from an interface the pins it has now. An interface that
/// cannot be read leaves them as they are. True when something changed.
bool refresh_interface_pins(Script& script, const ScriptLoader& load);

}  // namespace schizo::vs
