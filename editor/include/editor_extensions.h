#pragma once
// ============================================================================
// editor_extensions — user-written editor extensions (Phase 4.8)
//
// Scripts in a project's editor_scripts/ folder that add commands to the editor
// itself. This is the item the command palette was built for: command_palette.h
// says the registry exists so that "an agent or a script can drive the editor
// without a bespoke hook per feature", and until now nothing could.
//
// WHY THIS IS NOT ScriptSystem. ScriptSystem is per-ENTITY and play-mode-only:
// it instantiates a script when its entity is first seen while playing and tears
// every instance down on Stop. An editor extension is the opposite on both
// counts -- it has no entity and it must be alive in edit mode, which is when
// the editor is being used. The two share the ScriptHost backends (all three
// languages) and share nothing else, so this is a sibling rather than a flag on
// the existing loop.
//
// AN EXTENSION IS AN ORDINARY SCRIPT. It uses the same on_start(e) hook every
// gameplay script uses, called once with entity 0, and registers its commands
// from there. Nothing in the three backends had to learn a new entry point for
// LOADING -- only for calling back in, which is ScriptInstance::invoke.
//
// THE FAILURE THIS FILE IS SHAPED AROUND is reload. Hot reload re-runs on_start,
// which registers the commands again; without removing the previous set first,
// every reload appends a duplicate of each command. Every duplicate still works,
// so nothing appears broken -- the palette just slowly fills with copies. Hence
// CommandRegistry::owner and remove_owned_by, and hence the ordering rule that
// removal happens BEFORE the script is re-run, never after.
// ============================================================================

#include "command_palette.h"
#include "script_system.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace schizo::editor {

struct LoadedExtension {
    std::string name;                    // file stem; doubles as the command owner tag
    std::string path;
    std::string language;                // from the backend, for the panel
    std::string error;                   // empty == healthy
    std::vector<std::string> commands;   // titles this extension registered
    // What it adds besides (extension_windows.h draws it). `token`: the function of the script.
    struct Panel   { std::string title, token, error; bool open = false; };
    struct Menu    { std::string path, token; };                     // "Level/Count lamps"
    struct Section { std::string component, title, token, error; };  // "" for every object
    struct Reader  { std::vector<std::string> endings; std::string token; };   // ".csv"
    std::vector<Panel>   panels;
    std::vector<Menu>    menus;
    std::vector<Section> sections;
    std::vector<Reader>  readers;
    uint64_t    mtime = 0;
    std::unique_ptr<ScriptInstance> inst;
};

class ExtensionSystem {
public:
    /// Map a file extension (".py") to a backend. Same hosts as ScriptSystem;
    /// separate instances, because a VM shared between an editor extension and a
    /// gameplay script would let one clobber the other's globals.
    void register_host(const std::string& ext, std::unique_ptr<ScriptHost> host) {
        hosts_[ext] = std::move(host);
    }
    bool has_host(const std::string& ext) const { return hosts_.count(ext) != 0; }

    /// Load every script in `dir` that has a registered backend, in place of what is
    /// loaded. Safe to call when the folder does not exist -- most projects have no
    /// extensions.
    void load_all(const std::filesystem::path& dir, CommandRegistry& cmds, const ScriptApi& api);

    /// None of them, and none of their commands: the project is closed, or it was opened
    /// without them (a safe start). dir() is empty then.
    void unload_all(CommandRegistry& cmds);

    /// Re-run any extension whose file changed on disk. Call once per frame;
    /// the stat is throttled internally.
    void poll(CommandRegistry& cmds, const ScriptApi& api, float dt);

    void reload(size_t index, CommandRegistry& cmds, const ScriptApi& api);
    /// The folder as it is now: with the files that are new, without those that are gone.
    /// When it is an extension that asks for it, that happens in the next poll(): a script
    /// cannot be taken away while it runs.
    void reload_all(CommandRegistry& cmds, const ScriptApi& api);

    /// Where register_command lands while an extension's on_start is running.
    /// Returns false when nothing is loading -- a gameplay script that somehow
    /// reached this entry cannot register editor commands.
    bool register_command_from_script(CommandRegistry& cmds, const char* title,
                                      const char* category, const char* token);

    /// The same for a window, an entry of the Extensions menu, a section of the Inspector for
    /// objects with `component`, and for files with these endings (".csv .tsv"). A window that
    /// was open is open again after a reload, and a command "title" opens it.
    bool register_panel(CommandRegistry& cmds, const char* title, const char* token);
    bool register_menu(const char* path, const char* token);
    bool register_section(const char* component, const char* title, const char* token);
    bool register_importer(const char* endings, const char* token);

    LoadedExtension::Panel&   panel(size_t index, size_t i) { return exts_[index].panels[i]; }
    LoadedExtension::Section& section(size_t index, size_t i) { return exts_[index].sections[i]; }
    void show(size_t index, size_t panel, bool open);

    /// Runs a function of an extension, as a command does: what goes wrong is its error.
    /// `what` is what the user has asked for, in words.
    bool run(size_t index, const std::string& token, const std::string& what);
    /// Runs one that draws: only there the parts of a window work. `error` says what went wrong.
    bool draw(size_t index, const std::string& token, const std::string& what, std::string& error);
    bool drawing() const { return drawing_; }

    /// A file from outside for the first extension that reads such files. False when there is none.
    bool import_file(const std::string& file, std::string& error);
    /// Which extension would read it: its name, or empty.
    std::string reader_of(const std::string& file) const;
    /// The file that is being imported right now, with its whole path.
    const std::string& importing() const { return importing_; }

    /// Stand round every call into an extension (extension_edits.h: undo). `what` as above.
    std::function<void(const std::string& what)> before_call;
    std::function<void()>                        after_call;

    /// Report an error against the extension currently loading (or the one whose
    /// command is running), so a failure shows up in the panel next to the
    /// script that caused it instead of only in the log.
    void note_error(const std::string& message);

    const std::vector<LoadedExtension>& extensions() const { return exts_; }
    const std::filesystem::path&        dir() const { return dir_; }
    size_t total_commands() const;
    size_t failed_count() const;

    /// Write a working starter extension to `path`. Returns false if it exists.
    static bool write_template(const std::filesystem::path& path, std::string* err);

private:
    void load_one(size_t index, CommandRegistry& cmds, const ScriptApi& api);
    bool call(size_t index, const std::string& token, const std::string& what, bool draws, std::string& error);
    LoadedExtension* loading(const char* function, const char* name, const char* token);
    const LoadedExtension::Reader* reader(const std::string& file, size_t& index) const;

    std::vector<LoadedExtension> exts_;
    std::unordered_map<std::string, std::unique_ptr<ScriptHost>> hosts_;
    std::filesystem::path dir_;
    float  watch_timer_ = 0.0f;
    size_t loading_     = static_cast<size_t>(-1);   // index whose on_start is running
    size_t running_     = static_cast<size_t>(-1);   // index whose command is running
    bool   reload_      = false;                     // asked for by one of them
    bool   drawing_     = false;
    std::string           importing_;
    std::set<std::string> open_;                     // titles of the windows that are open
    std::filesystem::path open_in_;                  // and the folder they are of
};

/// Draw the Extensions window: what loaded, what each registered, what failed,
/// and a Reload button. Declared here but implemented in extensions_panel.cpp so
/// this header stays ImGui-free -- extension_check compiles the loader without
/// linking a UI, which is the only reason the loader is testable at all.
void ShowExtensionsPanel(bool* open, ExtensionSystem& sys, CommandRegistry& cmds,
                         const ScriptApi& api);

}  // namespace schizo::editor
