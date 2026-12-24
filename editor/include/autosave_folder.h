#pragma once

// ============================================================================
// .autosave/ in a project: what was not saved when an editor went down.
//
//     .autosave/20261224_154210_51144/    one for every editor that has the project open:
//                                         since when, and its process
//         running                         held open while that editor runs
//         opening                         there until the project is open
//         copy_7/                         everything that is not saved, as files
//             main.scene, ...
//             copy.txt                    which file is what. Written last: a copy without
//                                         it is not complete, and nobody is offered it
//
// An editor that is closed takes its folder away. So a folder that nobody holds is from
// one that went down, however that happened, and the next start of the project offers
// what is in it. There is always one whole copy: the next one is made beside it, and
// only then the old one is deleted.
//
// This knows files and folders. When a copy is made and of what: autosave.h.
// ============================================================================

#include <atomic>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

namespace schizo::editor {

inline constexpr const char* kAutosaveFolder = ".autosave";

/// A file held open, so that others can see that somebody is there. The system lets go of
/// it when the process ends, whatever ended it.
class HeldFile {
public:
    HeldFile() = default;
    ~HeldFile() { let_go(); }
    HeldFile(HeldFile&& other) noexcept : handle_(other.handle_.exchange(kNone)) {}
    HeldFile& operator=(HeldFile&& other) noexcept;

    /// Makes the file when there is none. False: somebody holds it, or it cannot be made.
    bool take(const std::filesystem::path& file);
    /// One call into the system and no memory, so a crash handler can do it as well.
    void let_go() noexcept;
    bool held() const { return handle_.load() != kNone; }

private:
    static constexpr std::intptr_t kNone = -1;
    std::atomic<std::intptr_t> handle_{kNone};
};

/// One file of a copy that somebody can open again.
struct CopiedDocument {
    std::string kind;        // "scene", "logic script", ...: who can open it
    std::string original;    // its own file, from the project's folder. Empty: it has none yet
    std::string file;        // its name in the copy
};

/// What an editor that went down has left.
struct LeftOver {
    std::filesystem::path       folder;             // .autosave/<that editor>
    std::filesystem::path       copy;               // the copy in it; empty when there is none
    std::vector<CopiedDocument> documents;
    std::time_t                 saved = 0;          // when the copy was made
    bool                        opening = false;    // it went down while it opened the project
    HeldFile                    held;               // ours from now on: a second editor that starts now does not see it
};

/// The newest first. What has neither a copy nor stopped while opening is cleaned away.
std::vector<LeftOver> left_overs(const std::filesystem::path& project);

/// The files are not needed any more: they were opened and copied again, or are not wanted.
void delete_left_over(LeftOver& left);

/// The folder of this editor.
class AutosaveFolder {
public:
    /// Before anything of the project is loaded. False when the project's folder cannot be
    /// written to; then there are no copies, and why() says it.
    bool begin(const std::filesystem::path& project);
    bool active() const { return running_.held(); }
    const std::string& why() const { return why_; }

    /// The project is open: whatever happens from now on, opening it was not the reason.
    void opened();

    /// An empty folder for the next copy, and when all of its files are written, the list of
    /// them. False: the copy is not complete, and the last one is still there.
    std::filesystem::path begin_copy();
    bool finish_copy(const std::vector<CopiedDocument>& documents);

    /// Everything is saved: no copies.
    void clear();
    bool has_copy() const { return copy_ > 0; }

    /// The project is closed, or the editor. Only there: whoever leaves by another way, an
    /// exception for example, leaves the copies for the next start.
    void end();

    /// The editor has crashed, and may stay for a while to show a message. The next one
    /// must be able to offer the copies already.
    void crashed() noexcept { running_.let_go(); }

private:
    std::filesystem::path folder_;
    std::string           why_;
    int                   copy_ = 0;     // copy_<n>; 0: there is none
    int                   next_ = 1;
    HeldFile              running_;
};

}  // namespace schizo::editor
