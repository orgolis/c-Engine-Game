#pragma once
/**
 * @file credits_panel.h
 * @brief Who made a model, picture or sound of the project, and under which licence: asked for
 *        when a file comes in, listed in View > Check Project. The file: assets/asset_credits.h.
 */

#include <string>
#include <vector>

struct EditorState;

/// Opens the question for these files or folders (from the project's folder; a folder ends with
/// '/'). `new_files`: they have just come in, and what something is said about already is left out.
void AskWhoMade(const std::vector<std::string>& paths, bool new_files);

/// Once a frame; draws nothing while there is no question.
void ShowWhoMade(EditorState& st);

/// What is inside the tab "Credits" of Check Project.
void ShowCreditsTab(EditorState& st);
/// How many files nothing is said about, for the tab's name; counted when `again` is true.
size_t FilesWithoutCredit(bool again);
