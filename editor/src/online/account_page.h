#pragma once
// ============================================================================
// What one sees of an account: signing in, groups, and the projects in them.
// Drawn with ImGui into whatever window is open, so the Hub (a page) and the
// editor (a window) show the same.
//
// The Hub and the editor have the same copy of this file (see account.h).
// ============================================================================
#include "account.h"
#include "repository.h"

#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace worldshaper {

struct LocalProject { std::string folder, name, engine; };

class AccountPage {
public:
    /// `keep_in`: a folder for a small file that says who has been given access.
    explicit AccountPage(std::string keep_in);

    // What the program around it knows and does.
    std::function<std::vector<LocalProject>()>     projects;       // on this computer
    std::function<void(const std::string& folder)> added;          // a project was downloaded
    std::function<void(const std::string& folder)> open;           // empty: no such button
    std::function<std::string()>                   folder_for;     // where downloads go

    void update();         // each frame, also when nothing of it is shown
    void draw_account();   // signing in, one's name, GitHub, signing out
    void draw_groups();    // groups, people, invitations, shared projects
    /// The one that is open: how it stands to its repository, newest version, sending.
    void draw_project(const LocalProject& p);

    Account      account;
    Repositories repositories;

private:
    void sign_in();
    void messages();
    void group(const Group& g);
    void share(const Group& g);
    void access();
    void version_buttons(const std::string& folder, const RepositoryState& s);

    struct Share { std::string group, name, engine; } share_;      // while its project is being put on GitHub
    std::map<std::string, std::set<std::string>> given_;           // repository -> GitHub accounts that were let in
    std::map<std::string, std::set<std::string>> wanted_;          // what set_access is doing now
    std::string keep_in_, chosen_, sure_;
    int         job_number_ = 0;
    double      next_refresh_ = 0.0, next_access_ = 0.0;
    std::vector<LocalProject> local_;
    double      next_local_ = 0.0;
    char        email_[256] = {}, code_[16] = {}, name_[64] = {}, group_name_[128] = {}, whom_[256] = {}, changed_[256] = {}, rename_[128] = {};
    std::string name_of_;
    int         invite_as_ = 0;
    bool        mail_ = false;
};

}  // namespace worldshaper
