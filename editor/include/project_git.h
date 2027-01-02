#pragma once
/**
 * @file project_git.h
 * @brief The project's files as Git sees them: which have been changed and what in them, in words
 *        (scene_words.h), making a version of them, and locks on files that cannot be merged.
 *
 * Git works on a thread of its own; what is shown is as of the last look.
 */

#include <string>

struct EditorState;

/// The window "Changes (Git)". Once a frame; `open` may be null.
void ShowProjectGit(EditorState& st, bool* open);

/// For the Asset Browser: 'A' new, 'M' changed, 'D' deleted, 'U' both sides changed it, 0 as it was.
/// `path` counts from the project's folder. Cheap.
char GitStateOf(const std::string& path);

/// Who has locked this file, when it is somebody else; empty: nobody. Saving it would make two
/// versions of which only one can stay.
std::string LockedBy(const std::string& path);
