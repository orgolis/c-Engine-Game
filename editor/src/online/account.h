#pragma once
// ============================================================================
// An account of WorldShaper: who is signed in on this computer, their groups,
// the projects shared with those, and invitations.
//
// The Hub and the editor have the same copy of the files in this folder; change
// them in the Hub's repository first and copy them over. Both use one sign-in:
// it is kept in the Windows Credential Manager, so signing in at one of them
// signs in the other.
//
// Nothing here waits. A call returns at once, the work happens on a thread of
// its own, and what came of it stands in seen() a moment later. Without a
// connection everything that works without an account keeps working.
//
// What the server allows is decided on the server (supabase/migrations/). What
// is checked here as well is only for a quicker answer.
// ============================================================================
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace worldshaper {

// ---- A web request ----------------------------------------------------------

struct WebAnswer {
    int         status = 0;      // 0: no connection
    std::string body;
    bool ok() const { return status >= 200 && status < 300; }
};
/// Waits for the answer: only from a worker thread. `headers`: "Name: value".
WebAnswer web_request(const std::string& method, const std::string& url, const std::vector<std::string>& headers = {}, const std::string& body = {});

// ---- One thread that does one thing after the other ---------------------------

class Worker {
public:
    Worker();
    ~Worker();      // does not wait for work under way (a download could take minutes)
    Worker(const Worker&) = delete;
    Worker& operator=(const Worker&) = delete;
    void add(std::function<void()> work);
    bool busy() const;

private:
    struct Shared;
    std::shared_ptr<Shared> s_;
};

// ---- What there is to see -----------------------------------------------------

struct Member { std::string id, name, github, role; };                       // role: member, admin, owner
struct OpenInvite { std::string id, whom, role; };
struct SharedProject { std::string id, name, about, repo, engine, added_by; };   // repo: "owner/name" on GitHub
struct Group {
    std::string                id, name, role;      // one's own role
    std::vector<Member>        members;
    std::vector<OpenInvite>    invites;             // only for who can invite
    std::vector<SharedProject> projects;
    bool runs() const { return role == "admin" || role == "owner"; }
};
struct Invite { std::string id, group, role, by; };

struct AccountView {
    enum class State { Starting, Out, Waiting, In };   // Waiting: for the browser
    State              state   = State::Starting;
    bool               loaded  = false;      // groups and projects have been read since the program began
    bool               offline = false;      // signed in, but the server cannot be reached now
    std::string        id, name, email, github;
    std::vector<Group> groups;
    std::vector<Invite> invites;
    std::string        error;                // of the last thing that was asked for; for people to read
    std::string        note;                 // or what went well
    std::string        code_sent_to;         // a code is on its way to this address
    const Group* group(const std::string& group_id) const {
        for (const auto& g : groups) if (g.id == group_id) return &g;
        return nullptr;
    }
};

class Account {
public:
    Account();      // looks for a kept sign-in and loads what belongs to it
    ~Account();
    Account(const Account&) = delete;
    Account& operator=(const Account&) = delete;

    /// As of now. Cheap; call it each frame.
    const AccountView& seen();
    bool busy() const;
    void clear_message();

    void sign_in_with_github();                 // opens the browser
    void stop_waiting();                        // for the browser
    void send_code(const std::string& email);   // a code by mail instead of a password
    void sign_in_with_code(const std::string& email, const std::string& code);
    void connect_github();                      // to an account that began with a mail address
    void sign_out();
    void delete_account();

    /// Groups, projects and invitations anew. Also notices a sign-in or sign-out in the other program.
    void refresh();
    void set_name(const std::string& name);
    void create_group(const std::string& name);
    void rename_group(const std::string& group, const std::string& name);
    void delete_group(const std::string& group);
    void leave_group(const std::string& group);
    void invite(const std::string& group, const std::string& whom, const std::string& role);
    void cancel_invite(const std::string& invite);
    void answer_invite(const std::string& invite, bool accept);
    void remove_member(const std::string& group, const std::string& member);
    void set_role(const std::string& group, const std::string& member, const std::string& role);
    void share_project(const std::string& group, const std::string& name, const std::string& repo, const std::string& engine);
    void set_engine(const std::string& project, const std::string& engine);
    void unshare_project(const std::string& project);

    /// How a web page is opened. Tests put their own here.
    static std::function<void(const std::string& url)>& open_page();

    struct Core;

private:
    void call(std::string function, std::string with, std::string note);      // with: JSON
    std::shared_ptr<Core> core_;
    Worker                worker_;
    AccountView           view_;
    uint64_t              view_number_ = ~0ull;
};

}  // namespace worldshaper
