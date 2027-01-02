#pragma once
// ============================================================================
// Projects in repositories on GitHub: download one, get the newest version,
// send one's own changes, and put a project there for the first time.
//
// It is git that does the work, with its own sign-in to GitHub (the Git
// Credential Manager opens the browser the first time). So whoever works on a
// project has exactly the rights GitHub gives them, and WorldShaper's server
// never holds a key to anybody's repository.
//
// Large files go through Git LFS. GitHub takes no file over 100 MB without it:
// rules for the usual kinds are written before the first upload, and a large
// file of another kind gets a rule of its own before it is committed.
//
// Nothing of one's own is ever overwritten without asking. Where git cannot
// bring both sides of a file together, nothing happens at all: the files are
// named, and somebody says whose count.
//
// The Hub and the editor have the same copy of this file (see account.h).
// ============================================================================
#include "account.h"

#include <memory>
#include <string>
#include <vector>

namespace worldshaper {

/// How a project on this computer stands to its repository.
struct RepositoryState {
    bool        known = false;       // looked at
    std::string repo;                // "owner/name" on GitHub; empty: in none
    int         changed = 0;         // files of one's own that are not committed
    int         ahead = 0, behind = 0;   // versions only here, and only there
    bool        offline = false;     // ahead and behind are as of the last time
};

struct RepositoryJob {
    bool        running = false;
    std::string what;                // "Downloading Game"
    std::string step;                // git's last line: "Receiving objects:  42%"
    float       part = -1.0f;        // 0..1, or -1 when nobody knows
    std::string error, note;         // of the last one that ended
    std::string folder;              // the project it was about; of a download: where it is now
    std::string published;           // "owner/name", when it put a project on GitHub
    std::vector<std::string> both;   // files that both sides changed: get_newest or send again with whose count
    int         number = 0;          // counts those that ended
};

/// Git once, in a folder, for what the jobs below do not do (the editor's list of changes). On a
/// thread of one's own: it waits. `why` is what git said when it did not work.
struct GitAnswer { bool ok = false; std::string out, why; };
/// `may_ask`: it may open the sign-in to GitHub.
GitAnswer ask_git(const std::string& folder, const std::vector<std::string>& words, bool may_ask = false);

class Repositories {
public:
    Repositories();
    ~Repositories();

    /// As of now. Cheap; call it each frame.
    const RepositoryJob& job();
    /// The same for a project folder; looks it up (on its own thread) when it was never asked for.
    RepositoryState state(const std::string& folder);
    void look_again(const std::string& folder);      // also asks GitHub what is new there
    void clear_message();
    void stop();                                     // the job that is running

    /// Into `parent`/<name of the repository>.
    void download(const std::string& repo, const std::string& parent);
    /// For files that both sides changed (RepositoryJob::both).
    enum class Whose { Ask, Mine, Theirs };
    void get_newest(const std::string& folder, Whose whose = Whose::Ask);
    void send(const std::string& folder, const std::string& what_changed, Whose whose = Whose::Ask);
    /// Makes a private repository for the project and sends it there (RepositoryJob::published).
    void publish(const std::string& folder, const std::string& name);
    /// Who may work on the repository: lets these GitHub accounts in, and those out. Only for who owns it.
    void set_access(const std::string& repo, const std::vector<std::string>& in, const std::vector<std::string>& out);

    /// Who made a change, for those who have told git nothing about themselves.
    void set_author(const std::string& name, const std::string& github_login);

    /// Git is there. Without it nothing here works; get_git() opens the page it comes from.
    static bool has_git();
    static void get_git();

    /// "owner/name" when the folder is a working copy of a GitHub repository. Reads one small file.
    static std::string repo_of(const std::string& folder);
    /// Nothing in it that a path or git could take for something else.
    static bool valid_repo(const std::string& repo);

    struct Core;

private:
    void start(std::string what, std::string folder, std::function<void(Core&)> work);
    std::shared_ptr<Core> core_;
    Worker                worker_, looks_;
    RepositoryJob         view_;
};

}  // namespace worldshaper
