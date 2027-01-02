#pragma once
// ============================================================================
// logic_script_interfaces -- interfaces (vscript/interface.h) in the script
// editor: what this script promises and how it keeps it, and the calls every
// script can make because some script of the project is an interface.
// ============================================================================

#include "vscript/graph.h"
#include "vscript/interface.h"

#include <functional>
#include <string>
#include <vector>

namespace schizo::editor {

struct ProjectInterface {
    std::string              path;       // assets/scripts/door.lgraph
    std::string              name;       // door
    vs::Script               script;     // with its parent and libraries
    std::vector<vs::Promise> promises;
};
/// The project's scripts that are interfaces. Read from disk again when `again` is set (only the
/// files that changed are).
const std::vector<ProjectInterface>& project_interfaces(bool again = false);

/// What the section asks the script editor to do.
struct InterfaceWish {
    bool        changed = false;     // the script was: an undo step, and compile
    int         show_graph = -1;     // something was added there
    std::string open;                // a script to open
};
/// The section "Interfaces" of the side panel. `whole`: with parent, libraries and interfaces.
/// `path`: the script's file. `stands_in`: whether a function is only there because an interface has it.
InterfaceWish draw_interfaces(vs::Script& script, const vs::Script& whole, const std::string& path,
                              const std::function<bool(const std::string&)>& stands_in);

/// For a node that calls another object: which interface its pins are from, and its choice.
/// True when the script changed. `taken` is set while the pins are an interface's.
bool draw_interface_of_node(vs::Node& node, bool& taken);

}  // namespace schizo::editor
