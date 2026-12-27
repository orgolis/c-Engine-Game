#pragma once

// ============================================================================
// Items editor -- a file that defines things (ecs/gameplay_definitions.h) as a
// form, not as text.
// ============================================================================
//
// Opened from the Asset Browser. A file with one thing in it (.weapon, .item,
// .perk ...) shows that thing; an older .items file, and the skills of a
// .skilltree, have a list on the left. The form comes from the description of the
// type's fields (definition_form.h); "as text" shows the block as it is written.
// Saving writes the file back (ecs::items_doc_to_text: only the lines that were
// changed are others, comments and what this version does not know stay) and loads
// the project's definitions again, so Play and the Inspector see the change without
// a restart.

#include "document_bar.h"
#include "ecs/gameplay_item_file.h"

#include <string>

namespace schizo::editor {

struct ItemsPanelState {
    ecs::ItemsDoc doc;
    int           selected = 0;
    char          filter[64] = "";
    bool          as_text = false;           // the block, not the form
    ecs::DefinitionNames names;              // what a field can choose from
    double        names_at = -1.0;           // when they were read; below 0: read them again
    bool          split_requested = false;   // the button for it; done by the owner
    std::string   report;                    // how a split went, until it was read
};

/// Read a definition file into the document. False when it cannot be read.
bool load_items_doc(const std::string& path, ecs::ItemsDoc& out);

/// The panel. `doc` is the file it edits (path, dirty, Save button).
void draw_items_panel(bool& open, ItemsPanelState& st, DocumentFile* doc);

}  // namespace schizo::editor
