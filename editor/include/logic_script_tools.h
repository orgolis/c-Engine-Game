#pragma once
// ============================================================================
// logic_script_tools -- the strip under the graph of the script editor: "Find"
// (a word, or every use of a variable, function or event, in this script or in
// all of the project's) and "Watch" (the calls that led to where a script is
// stopped, and values worked out from what somebody types).
//
// It is handed what it may look at and answers with a place to go to; the
// script editor (logic_script_panel.cpp) keeps the documents.
// ============================================================================

#include "logic_debug.h"

#include "vscript/find.h"
#include "vscript/graph.h"
#include "vscript/registry.h"

#include <cstdint>
#include <string>
#include <vector>

namespace schizo::editor {

struct LogicToolsState {
    bool open = false;
    int  show = -1;                 // the tab to bring forward: 0 find, 1 watch
    bool focus = false;             // ... with the cursor in its field

    // Find
    char                 words[128] = {};
    std::string          use_of;    // not empty: the uses of this name are shown, not the words
    vs::NameOf           use_kind = vs::NameOf::Variable;
    bool                 everywhere = false;
    struct Other { std::string path; vs::Script script; };
    std::vector<Other>   others;    // the project's other scripts, as they are on disk
    bool                 read_others = true;

    // Watch
    char                     typed[256] = {};
    std::vector<std::string> watches;
    struct NodeWatch { int graph = 0, node = 0; };
    std::vector<NodeWatch>   nodes;
    std::vector<Other>       called;       // the scripts of the calls, for their nodes' names
    int                      call = 0;     // whose parameters the words mean: 0 is where it stopped

    void find_uses_of(vs::NameOf kind, const std::string& name) {
        use_kind = kind;
        use_of   = name;
        open = true, show = 0;
    }
};

/// What the strip sees of the script that is being edited.
struct LogicToolsView {
    const vs::Registry& reg;
    const vs::Script&   script;
    const vs::Script&   whole;      // with its parent and libraries
    std::string         path;       // the file's; empty: not saved yet
    std::string         key;        // the same as the debugger spells it
    LogicDebugger*      dbg = nullptr;       // set while an object runs this script
    uint32_t            entity = 0;
    bool                stopped = false;     // some script is stopped
};

/// Where somebody clicked to go.
struct LogicPlace {
    bool        go = false;
    std::string path;               // empty: the script that is being edited
    int         graph = -1, node = 0, box = 0;
    uint32_t    entity = 0;         // the object whose run is to be shown; 0: as it is
};

void draw_logic_tools(LogicToolsState& tools, const LogicToolsView& view, LogicPlace& place);

/// The project's logic scripts.
std::vector<std::string> find_logic_scripts();

}  // namespace schizo::editor
