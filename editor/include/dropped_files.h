#pragma once

#include <functional>
#include <string>
#include <vector>

namespace gws::tasks { class TaskRunner; }

namespace schizo::editor {

/// Files dropped on the window from outside the editor: copies those the project
/// can use (assetdrop::belongs_in_project) into assets/models, each on a worker,
/// and empties `files`. A file that is in the project already stays where it is.
/// `on_copied` runs on the editor's thread after each one that is done, with its place in the project.
void copy_dropped_files(std::vector<std::string>& files, gws::tasks::TaskRunner& tasks,
                        std::function<void(const std::string& file)> on_copied);

} // namespace schizo::editor
