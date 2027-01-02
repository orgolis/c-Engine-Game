#include "account_page.h"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace worldshaper {
namespace {

const ImVec4 kBad(1.0f, 0.55f, 0.48f, 1.0f), kGood(0.55f, 0.88f, 0.62f, 1.0f), kSoft(0.62f, 0.68f, 0.75f, 1.0f);

float em(float n) { return ImGui::GetFontSize() * n; }

bool strong(const char* label, ImVec2 size = ImVec2(0, 0)) {
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.08f, 0.47f, 0.57f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.10f, 0.62f, 0.73f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.08f, 0.70f, 0.82f, 1.0f));
    const bool hit = ImGui::Button(label, size);
    ImGui::PopStyleColor(3);
    return hit;
}

void heading(const char* text) {
    ImGui::Dummy(ImVec2(0, em(0.5f)));
    ImGui::TextUnformatted(text);
    ImGui::Separator();
}

void soft(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, kSoft);
    ImGui::TextWrapped("%s", text.c_str());
    ImGui::PopStyleColor();
}

const char* role_name(const std::string& role) { return role == "owner" ? "Owner" : role == "admin" ? "Admin" : "Member"; }

std::string lower(std::string s) { for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }

std::string files(int n) { return std::to_string(n) + (n == 1 ? " file" : " files"); }

}  // namespace

AccountPage::AccountPage(std::string keep_in) : keep_in_(std::move(keep_in)) {
    std::ifstream f(std::filesystem::path(std::u8string(keep_in_.begin(), keep_in_.end())) / "repository_access.txt");
    for (std::string repo, who; f >> repo >> who;) given_[repo].insert(who);
}

void AccountPage::update() {
    const double now = ImGui::GetTime();
    const auto&  v   = account.seen();
    const auto&  j   = repositories.job();
    repositories.set_author(v.name, v.github);

    if (job_number_ != j.number) {
        job_number_ = j.number;
        next_local_ = 0.0;
        if (!j.published.empty() && !share_.group.empty()) account.share_project(share_.group, share_.name, j.published, share_.engine);
        share_ = {};
        if (j.what.rfind("Downloading", 0) == 0 && !j.folder.empty() && added) added(j.folder);
        if (!wanted_.empty() && j.what.rfind("Setting who", 0) == 0) {
            if (j.error.empty()) {
                for (auto& [repo, who] : wanted_) given_[repo] = who;
                std::ofstream f(std::filesystem::path(std::u8string(keep_in_.begin(), keep_in_.end())) / "repository_access.txt");
                for (const auto& [repo, all] : given_) for (const auto& who : all) f << repo << ' ' << who << '\n';
            } else next_access_ = now + 600.0;      // not again and again
            wanted_.clear();
        }
    }
    if (!j.running && now >= next_access_) { next_access_ = now + 5.0; access(); }
    if (v.state == AccountView::State::In && now >= next_refresh_) {
        if (next_refresh_ > 0.0 && !account.busy()) account.refresh();
        next_refresh_ = now + 60.0;
    }
}

/// Who owns a repository lets in who joined the group, and out who left it.
void AccountPage::access() {
    const auto& v = account.seen();
    if (v.state != AccountView::State::In || !v.loaded || v.offline || v.github.empty() || !Repositories::has_git()) return;
    std::map<std::string, std::set<std::string>> want;
    for (const auto& g : v.groups)
        for (const auto& p : g.projects) {
            if (lower(p.repo.substr(0, p.repo.find('/'))) != lower(v.github)) continue;
            auto& who = want[p.repo];
            for (const auto& m : g.members) if (m.id != v.id && !m.github.empty()) who.insert(m.github);
        }
    for (const auto& [repo, who] : given_) want.try_emplace(repo);      // not shared any more: everybody out
    for (const auto& [repo, who] : want) {
        if (lower(repo.substr(0, repo.find('/'))) != lower(v.github)) continue;
        const auto& had = given_[repo];
        std::vector<std::string> in, out;
        std::set_difference(who.begin(), who.end(), had.begin(), had.end(), std::back_inserter(in));
        std::set_difference(had.begin(), had.end(), who.begin(), who.end(), std::back_inserter(out));
        if (in.empty() && out.empty()) continue;
        wanted_ = {{repo, who}};
        repositories.set_access(repo, in, out);
        return;      // one after the other
    }
}

void AccountPage::messages() {
    const auto& v = account.seen();
    const auto& j = repositories.job();
    const auto line = [&](const ImVec4& color, const std::string& text, bool of_account) {
        ImGui::PushID(of_account);
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::PushTextWrapPos(ImGui::GetContentRegionMax().x - em(5.0f));
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::SameLine(ImGui::GetContentRegionMax().x - em(3.6f));
        if (ImGui::SmallButton("Close")) { if (of_account) account.clear_message(); else repositories.clear_message(); }
        ImGui::PopID();
    };
    if (v.offline) soft("No connection. What you see is as of the last time.");
    if (!v.error.empty()) line(kBad, v.error, true);
    else if (!v.note.empty()) line(kGood, v.note, true);
    if (j.running) {
        ImGui::TextUnformatted((j.what + "...").c_str());
        ImGui::ProgressBar(j.part < 0.0f ? 0.0f : j.part, ImVec2(ImGui::GetContentRegionAvail().x - em(5.5f), 0), j.step.empty() ? " " : j.step.c_str());
        ImGui::SameLine();
        if (ImGui::Button("Stop", ImVec2(em(4.5f), 0))) repositories.stop();
    } else if (!j.error.empty()) line(kBad, j.error, false);
    else if (!j.note.empty()) line(kGood, j.note, false);
    if (!j.running && !j.both.empty()) {
        std::string all;
        for (const auto& f : j.both) all += (all.empty() ? "" : "\n") + f;
        ImGui::TextColored(kBad, "You and somebody else changed the same:");
        soft(all);
        const bool sending = j.what.rfind("Sending", 0) == 0;
        const std::string folder = j.folder;
        const auto again = [&](Repositories::Whose whose) { if (sending) repositories.send(folder, changed_, whose); else repositories.get_newest(folder, whose); };
        if (ImGui::Button("Keep mine")) again(Repositories::Whose::Mine);
        else { ImGui::SameLine(); if (ImGui::Button("Take theirs")) again(Repositories::Whose::Theirs); }
        ImGui::SameLine();
        if (ImGui::Button("Leave it for now")) repositories.clear_message();
        soft("This is only about these files; everything else of both is kept. The other version stays in the history.");
    }
}

void AccountPage::sign_in() {
    const auto& v = account.seen();
    if (v.state == AccountView::State::Starting) { soft("Looking for your sign-in..."); return; }
    if (v.state == AccountView::State::Waiting) {
        ImGui::TextWrapped("Your browser is open. Sign in there, then come back.");
        if (ImGui::Button("Cancel", ImVec2(em(8.0f), 0))) account.stop_waiting();
        return;
    }
    ImGui::BeginDisabled(account.busy());
    ImGui::TextWrapped("With an account you can be in groups and work on the same projects. Everything else works without one.");
    ImGui::Dummy(ImVec2(0, em(0.4f)));
    if (strong("Sign in with GitHub", ImVec2(em(16.0f), em(2.2f)))) account.sign_in_with_github();
    soft("The first time makes your account. WorldShaper only learns your GitHub name and address; it gets no access to your repositories.");
    ImGui::Dummy(ImVec2(0, em(0.4f)));
    // The server's mails reach nobody outside its own team until it has a mail service of its own.
    static const bool mails = std::getenv("GWS_ACCOUNT_MAIL") != nullptr;
    if (!mails) {}
    else if (!mail_) { if (ImGui::Button("Without GitHub: with a mail address")) mail_ = true; }
    else {
        ImGui::SetNextItemWidth(em(18.0f));
        ImGui::InputTextWithHint("##email", "Your mail address", email_, sizeof email_);
        ImGui::SameLine();
        if (ImGui::Button("Send me a code") && email_[0]) account.send_code(email_);
        if (!v.code_sent_to.empty()) {
            soft("A code is on its way to " + v.code_sent_to + ".");
            ImGui::SetNextItemWidth(em(8.0f));
            const bool enter = ImGui::InputTextWithHint("##code", "Code", code_, sizeof code_, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CharsNoBlank);
            ImGui::SameLine();
            if ((strong("Sign in") || enter) && code_[0]) { account.sign_in_with_code(v.code_sent_to, code_); code_[0] = '\0'; }
        }
    }
    ImGui::EndDisabled();
}

void AccountPage::draw_account() {
    const auto& v = account.seen();
    messages();
    if (v.state != AccountView::State::In) { sign_in(); return; }
    if (name_of_ != v.id + v.name) { name_of_ = v.id + v.name; std::snprintf(name_, sizeof name_, "%s", v.name.c_str()); }

    ImGui::BeginDisabled(account.busy());
    heading("Your account");
    ImGui::SetNextItemWidth(em(16.0f));
    ImGui::InputText("Name", name_, sizeof name_);
    if (v.name != name_) { ImGui::SameLine(); if (strong("Save")) account.set_name(name_); }
    soft("Others see this name, and invite you by it. Your address (" + v.email + ") is seen by nobody.");

    heading("GitHub");
    if (!v.github.empty()) ImGui::Text("Connected as %s", v.github.c_str());
    else {
        ImGui::TextWrapped("Not connected. Shared projects are on GitHub, so you need it to work on them.");
        if (strong("Connect GitHub")) account.connect_github();
    }
    if (!Repositories::has_git()) {
        ImGui::TextColored(kBad, "Git is not installed. Shared projects are downloaded with it.");
        if (ImGui::Button("Get Git")) Repositories::get_git();
    }

    heading("This computer");
    if (ImGui::Button("Sign out", ImVec2(em(8.0f), 0))) { account.sign_out(); next_refresh_ = 0.0; }
    ImGui::SameLine();
    if (sure_ != "account") { if (ImGui::Button("Delete account...")) sure_ = "account"; }
    else {
        ImGui::NewLine();
        ImGui::TextWrapped("Your account goes for good. Groups that only you are in go with it; others get another owner. Your repositories on GitHub and projects on this computer stay.");
        if (ImGui::Button("Delete my account")) { account.delete_account(); sure_.clear(); }
        ImGui::SameLine();
        if (ImGui::Button("Keep it")) sure_.clear();
    }
    ImGui::EndDisabled();
}

void AccountPage::version_buttons(const std::string& folder, const RepositoryState& s) {
    const bool running = repositories.job().running;
    ImGui::BeginDisabled(running);
    if (s.behind > 0 ? strong("Get newest") : ImGui::Button("Get newest")) repositories.get_newest(folder);
    ImGui::SameLine();
    if (ImGui::Button("Send changes...")) { changed_[0] = '\0'; ImGui::OpenPopup("send"); }
    ImGui::EndDisabled();
    if (ImGui::BeginPopup("send")) {
        ImGui::TextUnformatted("What did you change?");
        ImGui::SetNextItemWidth(em(24.0f));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputText("##changed", changed_, sizeof changed_, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::BeginDisabled(!changed_[0]);
        if ((strong("Send") || enter) && changed_[0]) { repositories.send(folder, changed_); ImGui::CloseCurrentPopup(); }
        ImGui::EndDisabled();
        ImGui::EndPopup();
    }
}

namespace {
std::string standing(const RepositoryState& s) {
    if (!s.known) return "Looking...";
    std::string t;
    if (s.behind) t = std::to_string(s.behind) + (s.behind == 1 ? " newer version" : " newer versions");
    if (s.changed) t += (t.empty() ? "" : ", ") + files(s.changed) + " changed by you";
    if (s.ahead) t += (t.empty() ? "" : ", ") + std::to_string(s.ahead) + " not sent yet";
    if (t.empty()) t = "Newest version";
    return s.offline ? t + " (no connection)" : t;
}
}  // namespace

void AccountPage::share(const Group& g) {
    if (!ImGui::BeginPopup("share")) return;
    ImGui::TextUnformatted("Which project?");
    soft("It becomes a private repository on your GitHub account. Everybody in the group gets access.");
    bool any = false;
    for (const auto& p : local_) {
        const std::string repo = Repositories::repo_of(p.folder);
        if (std::any_of(g.projects.begin(), g.projects.end(), [&](const SharedProject& s) { return !repo.empty() && lower(s.repo) == lower(repo); })) continue;
        any = true;
        ImGui::PushID(p.folder.c_str());
        if (ImGui::Selectable(p.name.c_str())) {
            share_ = {g.id, p.name, p.engine};
            repositories.publish(p.folder, p.name);
        }
        ImGui::SetItemTooltip("%s", (repo.empty() ? p.folder : p.folder + "\nOn GitHub already: " + repo).c_str());
        ImGui::PopID();
    }
    if (!any) soft("There is no other project on this computer.");
    ImGui::EndPopup();
}

void AccountPage::group(const Group& g) {
    const auto& v = account.seen();
    const auto& j = repositories.job();
    const auto  ask = [&](const std::string& what, const char* button, const char* text, const auto& then) {
        if (sure_ != what) return;
        ImGui::TextWrapped("%s", text);
        if (ImGui::Button(button)) { then(); sure_.clear(); }
        ImGui::SameLine();
        if (ImGui::Button("No")) sure_.clear();
    };

    heading("Projects");
    if (g.projects.empty()) soft("No project is shared with this group yet.");
    if (!g.projects.empty() && ImGui::BeginTable("projects", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX)) {
        ImGui::TableSetupColumn("Project", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("##do", ImGuiTableColumnFlags_WidthFixed);
        for (const auto& p : g.projects) {
            ImGui::PushID(p.id.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(p.name.c_str());
            ImGui::SetItemTooltip("%s", ("github.com/" + p.repo + "\nEngine " + p.engine).c_str());
            const auto here = std::find_if(local_.begin(), local_.end(), [&](const LocalProject& l) { return lower(Repositories::repo_of(l.folder)) == lower(p.repo); });
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            const RepositoryState s = here != local_.end() ? repositories.state(here->folder) : RepositoryState{};
            ImGui::TextDisabled("%s", here == local_.end() ? "Not on this computer" : standing(s).c_str());
            ImGui::TableNextColumn();
            if (here == local_.end()) {
                ImGui::BeginDisabled(j.running);
                if (strong("Download")) repositories.download(p.repo, folder_for ? folder_for() : std::string());
                ImGui::EndDisabled();
            } else {
                if (open) { if (ImGui::Button("Open")) open(here->folder); ImGui::SameLine(); }
                version_buttons(here->folder, s);
            }
            if (g.runs() || p.added_by == v.id) {
                ImGui::SameLine();
                if (ImGui::Button("x")) sure_ = p.id;
                ImGui::SetItemTooltip("Take it out of the group");
                ask(p.id, "Take it out", "The group loses access. The repository stays.", [&] { account.unshare_project(p.id); });
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::BeginDisabled(j.running || v.github.empty() || !Repositories::has_git());
    if (ImGui::Button("Share a project...")) ImGui::OpenPopup("share");
    ImGui::EndDisabled();
    if (v.github.empty()) { ImGui::SameLine(); soft("Connect GitHub under Account first."); }
    share(g);

    heading("People");
    if (ImGui::BeginTable("people", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_PadOuterX)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("GitHub", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("##role", ImGuiTableColumnFlags_WidthFixed);
        for (const auto& m : g.members) {
            ImGui::PushID(m.id.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s%s", m.name.c_str(), m.id == v.id ? "  (you)" : "");
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", m.github.empty() ? "No GitHub connected" : m.github.c_str());
            ImGui::TableNextColumn();
            if (g.role == "owner") {
                ImGui::SetNextItemWidth(em(7.0f));
                if (ImGui::BeginCombo("##as", role_name(m.role))) {
                    for (const char* r : {"member", "admin", "owner"}) if (ImGui::Selectable(role_name(r), m.role == r) && m.role != r) account.set_role(g.id, m.id, r);
                    ImGui::EndCombo();
                }
            } else { ImGui::AlignTextToFramePadding(); ImGui::TextDisabled("%s", role_name(m.role)); }
            if (m.id != v.id && (g.role == "owner" || (g.role == "admin" && m.role == "member"))) {
                ImGui::SameLine();
                if (ImGui::Button("x")) sure_ = m.id;
                ImGui::SetItemTooltip("Take them out of the group");
                ask(m.id, "Take them out", "They keep what they have downloaded.", [&] { account.remove_member(g.id, m.id); });
            }
            ImGui::PopID();
        }
        for (const auto& i : g.invites) {
            ImGui::PushID(i.id.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", i.whom.c_str());
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Invited as %s", i.role.c_str());
            ImGui::TableNextColumn();
            if (ImGui::Button("Take back")) account.cancel_invite(i.id);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (g.runs()) {
        ImGui::SetNextItemWidth(em(15.0f));
        const bool enter = ImGui::InputTextWithHint("##whom", "Name or mail address", whom_, sizeof whom_, ImGuiInputTextFlags_EnterReturnsTrue);
        if (g.role == "owner") {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(em(7.0f));
            ImGui::Combo("##invite_as", &invite_as_, "Member\0Admin\0");
        } else invite_as_ = 0;
        ImGui::SameLine();
        if ((ImGui::Button("Invite") || enter) && whom_[0]) { account.invite(g.id, whom_, invite_as_ ? "admin" : "member"); whom_[0] = '\0'; }
    }

    heading("This group");
    if (g.runs()) {
        ImGui::SetNextItemWidth(em(15.0f));
        ImGui::InputTextWithHint("##rename", g.name.c_str(), rename_, sizeof rename_);
        ImGui::SameLine();
        if (ImGui::Button("Rename") && rename_[0]) { account.rename_group(g.id, rename_); rename_[0] = '\0'; }
        ImGui::SameLine();
    }
    if (ImGui::Button("Leave...")) sure_ = "leave";
    if (g.role == "owner") { ImGui::SameLine(); if (ImGui::Button("Delete...")) sure_ = "delete"; }
    ask("leave", "Leave the group", "You lose access to its projects. What you have downloaded stays.", [&] { account.leave_group(g.id); });
    ask("delete", "Delete the group", "The group goes for everybody. Its repositories on GitHub stay.", [&] { account.delete_group(g.id); });
}

void AccountPage::draw_groups() {
    const auto& v = account.seen();
    messages();
    if (v.state != AccountView::State::In) { sign_in(); return; }
    if (ImGui::GetTime() >= next_local_) { next_local_ = ImGui::GetTime() + 5.0; local_ = projects ? projects() : std::vector<LocalProject>{}; }

    for (const auto& i : v.invites) {
        ImGui::PushID(i.id.c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%s invites you to %s.", i.by.empty() ? "Somebody" : i.by.c_str(), i.group.c_str());
        ImGui::SameLine();
        if (strong("Join")) account.answer_invite(i.id, true);
        ImGui::SameLine();
        if (ImGui::Button("No, thanks")) account.answer_invite(i.id, false);
        ImGui::PopID();
    }

    if (!v.group(chosen_)) chosen_ = v.groups.empty() ? std::string() : v.groups.front().id;
    const Group* g = v.group(chosen_);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Group");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(em(16.0f));
    if (ImGui::BeginCombo("##group", g ? g->name.c_str() : "None yet")) {
        for (const auto& one : v.groups) {
            ImGui::PushID(one.id.c_str());
            if (ImGui::Selectable(one.name.c_str(), one.id == chosen_)) { chosen_ = one.id; sure_.clear(); }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("New group...")) { group_name_[0] = '\0'; ImGui::OpenPopup("new_group"); }
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) { account.refresh(); for (const auto& p : local_) if (!Repositories::repo_of(p.folder).empty()) repositories.look_again(p.folder); }
    if (ImGui::BeginPopup("new_group")) {
        ImGui::SetNextItemWidth(em(16.0f));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        const bool enter = ImGui::InputTextWithHint("##name", "Its name", group_name_, sizeof group_name_, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        if ((strong("Make it") || enter) && group_name_[0]) { account.create_group(group_name_); ImGui::CloseCurrentPopup(); }
        ImGui::EndPopup();
    }
    if (g) { const Group shown = *g; ImGui::BeginDisabled(account.busy() && !repositories.job().running); group(shown); ImGui::EndDisabled(); }
    else soft("A group is you and the people you make things with. Make one and invite them, or wait for an invitation: it shows up here.");
}

void AccountPage::draw_project(const LocalProject& p) {
    messages();
    const RepositoryState s = repositories.state(p.folder);
    if (s.known && s.repo.empty()) { soft(p.name + " is only on this computer. Share it with a group to work on it together."); return; }
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%s: %s", p.name.c_str(), standing(s).c_str());
    version_buttons(p.folder, s);
    ImGui::SameLine();
    if (ImGui::Button("Look again")) repositories.look_again(p.folder);
}

}  // namespace worldshaper
