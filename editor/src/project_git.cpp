#include "project_git.h"

#include "editor_state.h"
#include "online/repository.h"
#include "scene_words.h"

#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

using worldshaper::ask_git;
using schizo::editor::FileDifference;

namespace {

struct Lock { std::string id, who; bool mine = false; };
struct File { std::string path; char state = 'M'; };

/// What the thread has found out, and what it is doing.
struct Shared {
    std::mutex                            m;
    bool                                  looked = false, in_git = false, busy = false, locks_known = false;
    std::string                           branch, message, prefix;
    int                                   ahead = 0, behind = 0;      // versions only here, only there
    bool                                  there = false;              // somewhere to send them to
    std::vector<File>                     files;
    std::map<std::string, char>           states;
    std::map<std::string, Lock>           locks;
    std::map<std::string, FileDifference> words;      // of the files that were asked for
};

struct Git {
    std::shared_ptr<Shared> s = std::make_shared<Shared>();
    worldshaper::Worker     worker;
    std::string             folder;
    std::set<std::string>   left_out;      // not for the next version
    std::string             chosen, asked;
    char                    text[400] = "";
    std::chrono::steady_clock::time_point next{}, next_locks{};
} git;

std::string here() {
    std::error_code no;
    const auto p = std::filesystem::current_path(no).generic_u8string();
    return std::string(p.begin(), p.end());
}

/// The file beside a scene belongs to it: one change, one line in the list.
bool beside(const std::string& path) {
    const auto at = path.find(".scene.");
    return at != std::string::npos;
}
std::string scene_of(const std::string& path) { return path.substr(0, path.find(".scene.") + 6); }

void look(const std::shared_ptr<Shared>& s, const std::string& folder) {
    std::vector<File>           files;
    std::map<std::string, char> states;
    const auto                  prefix = ask_git(folder, {"rev-parse", "--show-prefix"});
    std::string                 above = prefix.out, branch;
    int                         ahead = 0, behind = 0;
    bool                        there = false;
    while (!above.empty() && (above.back() == '\n' || above.back() == '\r')) above.pop_back();
    if (prefix.ok) {
        const auto r = ask_git(folder, {"--no-optional-locks", "-c", "core.quotepath=off", "status", "--porcelain=v1", "--branch", "--no-renames", "-uall", "-z", "--", "."});
        std::string_view all = r.out;
        while (!all.empty()) {
            const std::size_t      end = all.find('\0');
            const std::string_view one = all.substr(0, end);
            all.remove_prefix(end == std::string_view::npos ? all.size() : end + 1);
            if (one.starts_with("## ")) {      // ## main...origin/main [ahead 1, behind 2]
                const std::string line(one.substr(3));
                const auto        dots = line.find("...");
                branch = line.substr(0, dots);
                there  = dots != std::string::npos;
                if (const auto at = line.find("ahead "); at != std::string::npos) std::sscanf(line.c_str() + at, "ahead %d", &ahead);
                if (const auto at = line.find("behind "); at != std::string::npos) std::sscanf(line.c_str() + at, "behind %d", &behind);
                continue;
            }
            if (one.size() < 4) continue;
            std::string path(one.substr(3));
            if (path.compare(0, above.size(), above) == 0) path.erase(0, above.size());
            const char a = one[0], b = one[1];
            const char state = a == 'U' || b == 'U' || (a == 'A' && b == 'A') || (a == 'D' && b == 'D') ? 'U' : a == '?' || a == 'A' ? 'A' : a == 'D' || b == 'D' ? 'D' : 'M';
            states[path] = state;
            if (beside(path)) states.try_emplace(scene_of(path), 'M');
        }
        for (const auto& [path, state] : states)
            if (!beside(path) || !states.count(scene_of(path))) files.push_back({path, state});
    }
    std::lock_guard lock(s->m);
    s->looked = true;
    s->in_git = prefix.ok;
    s->prefix = above;
    s->branch = branch;
    s->ahead  = ahead;
    s->behind = behind;
    s->there  = there;
    s->files  = std::move(files);
    if (s->states != states) s->words.clear();
    s->states = std::move(states);
}

void look_at_locks(const std::shared_ptr<Shared>& s, const std::string& folder, bool may_ask) {
    std::string above;
    { std::lock_guard lock(s->m); above = s->prefix; }
    const auto r = ask_git(folder, {"lfs", "locks", "--verify", "--json"}, may_ask);
    const auto j = nlohmann::json::parse(r.out, nullptr, false);
    std::map<std::string, Lock> locks;
    if (r.ok && j.is_object())
        for (const bool mine : {true, false})
            if (const auto list = j.find(mine ? "ours" : "theirs"); list != j.end() && list->is_array())
                for (const auto& l : *list) {
                    std::string path = l.value("path", "");
                    if (path.compare(0, above.size(), above) != 0) continue;
                    path.erase(0, above.size());
                    const auto who = l.find("owner");
                    locks[path] = {l.value("id", ""), who != l.end() && who->is_object() ? who->value("name", "") : std::string("somebody"), mine};
                }
    std::lock_guard lock(s->m);
    s->locks       = std::move(locks);
    s->locks_known = r.ok;
}

/// Large files that cannot be merged are in this project: then it matters who works on which.
bool has_large_files(const std::string& folder) {
    std::ifstream in(std::filesystem::u8path(folder) / ".gitattributes", std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(in), {}}.find("filter=lfs") != std::string::npos;
}

void compare(const std::shared_ptr<Shared>& s, const std::string& folder, const std::string& path) {
    const auto was = [&](const std::string& p) { const auto r = ask_git(folder, {"show", "HEAD:./" + p}); return r.ok ? r.out : std::string(); };
    const auto is  = [&](const std::string& p) {
        std::ifstream in(std::filesystem::u8path(folder) / std::filesystem::u8path(p), std::ios::binary);
        return std::string{std::istreambuf_iterator<char>(in), {}};
    };
    const bool scene = path.ends_with(".scene");
    auto d = schizo::editor::difference_of(path, {was(path), scene ? was(path + ".gameplay") : ""}, {is(path), scene ? is(path + ".gameplay") : ""});
    std::lock_guard lock(s->m);
    s->words[path] = std::move(d);
}

/// Something on the thread, and then another look.
void work(std::function<std::string(const std::string& folder)> what) {
    { std::lock_guard lock(git.s->m); git.s->busy = true; git.s->message.clear(); }
    git.worker.add([s = git.s, folder = git.folder, what = std::move(what)] {
        std::string said = what(folder);
        look(s, folder);
        std::lock_guard lock(s->m);
        s->message = std::move(said);
        s->busy    = false;
    });
}

void make_version(std::vector<std::string> files, const std::string& text) {
    {   // What lies beside a scene goes with it.
        std::lock_guard       lock(git.s->m);
        const std::set<std::string> chosen(files.begin(), files.end());
        for (const auto& [path, state] : git.s->states)
            if (beside(path) && !chosen.count(path) && chosen.count(scene_of(path))) files.push_back(path);
    }
    work([files = std::move(files), text](const std::string& folder) -> std::string {
        // The names in a file: thousands of them are too long for a command line.
        std::error_code no;
        const auto      list = std::filesystem::temp_directory_path(no) / ("worldshaper_files_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        { std::ofstream out(list, std::ios::binary); for (const auto& f : files) out << f << '\0'; }
        const auto        name = list.generic_u8string();
        const std::string from = "--pathspec-from-file=" + std::string(name.begin(), name.end());
        auto r = ask_git(folder, {"--literal-pathspecs", "add", "-A", from, "--pathspec-file-nul"});
        if (r.ok) r = ask_git(folder, {"--literal-pathspecs", "commit", "--quiet", "-m", text, from, "--pathspec-file-nul"});
        std::filesystem::remove(list, no);
        if (!r.ok && r.why.find("email") != std::string::npos) return "Git does not know who you are yet. In a terminal: git config --global user.name \"Your Name\", and the same with user.email.";
        return r.ok ? "A new version was made on this computer. \"Send\" gives it to the others." : r.why;
    });
}

void get_newest() {
    work([](const std::string& folder) -> std::string {
        const auto r = ask_git(folder, {"pull", "--no-rebase", "--no-edit"}, true);
        if (r.ok) return "This is the newest version now.";
        const auto both = ask_git(folder, {"-c", "core.quotepath=off", "diff", "--name-only", "--diff-filter=U"});
        if (both.out.empty()) return r.why;
        ask_git(folder, {"merge", "--abort"});
        return "Nothing was changed here: these files were changed on both sides, and Git cannot bring that together by itself:\n" + both.out;
    });
}

void send() {
    work([](const std::string& folder) -> std::string {
        const auto r = ask_git(folder, {"push"}, true);
        if (r.ok) return "Sent.";
        return r.why.find("rejected") != std::string::npos || r.why.find("fetch first") != std::string::npos ? "Somebody else has sent something in the meantime. Get the newest first." : r.why;
    });
}

const char* word_for(char state) { return state == 'A' ? "new" : state == 'D' ? "deleted" : state == 'U' ? "both" : "changed"; }
ImVec4 colour_for(char state) {
    return state == 'A' ? ImVec4(0.45f, 0.85f, 0.5f, 1.0f) : state == 'D' ? ImVec4(0.9f, 0.45f, 0.4f, 1.0f) : state == 'U' ? ImVec4(1.0f, 0.5f, 0.9f, 1.0f) : ImVec4(0.95f, 0.8f, 0.4f, 1.0f);
}

/// Once in a while, also with the window shut: the marks in the Asset Browser are from here.
void keep_up() {
    const auto now = std::chrono::steady_clock::now();
    if (const std::string folder = here(); folder != git.folder) {
        git.folder = folder;
        git.s      = std::make_shared<Shared>();
        git.next = git.next_locks = {};
        git.chosen.clear();
        git.left_out.clear();
    }
    if (now < git.next || git.worker.busy()) return;
    bool in_git = true;
    { std::lock_guard lock(git.s->m); in_git = git.s->in_git || !git.s->looked; }
    git.next = now + std::chrono::seconds(in_git ? 5 : 30);
    const bool locks = in_git && now >= git.next_locks;
    if (locks) git.next_locks = now + std::chrono::minutes(5);
    git.worker.add([s = git.s, folder = git.folder, locks] {
        look(s, folder);
        bool there = false;
        { std::lock_guard lock(s->m); there = s->there; }
        if (locks && there && has_large_files(folder)) look_at_locks(s, folder, false);
    });
}

}  // namespace

char GitStateOf(const std::string& path) {
    std::lock_guard lock(git.s->m);
    const auto at = git.s->states.find(path);
    return at == git.s->states.end() ? '\0' : at->second;
}

std::string LockedBy(const std::string& path) {
    std::lock_guard lock(git.s->m);
    const auto at = git.s->locks.find(path);
    return at == git.s->locks.end() || at->second.mine ? std::string() : at->second.who;
}

void ShowProjectGit(EditorState& st, bool* open) {
    keep_up();
    if (open && !*open) return;
    ImGui::SetNextWindowSize(ImVec2(640, 520), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Changes (Git)", open)) { ImGui::End(); return; }
    // A copy, so that nothing waits for the thread while it is drawn.
    bool looked, in_git, busy, locks_known, there;
    int  ahead, behind;
    std::string branch, message;
    std::vector<File> files;
    std::map<std::string, Lock> locks;
    FileDifference words;
    bool have_words = false;
    {
        std::lock_guard lock(git.s->m);
        looked = git.s->looked; in_git = git.s->in_git; busy = git.s->busy; locks_known = git.s->locks_known;
        ahead = git.s->ahead; behind = git.s->behind; there = git.s->there;
        branch = git.s->branch; message = git.s->message; files = git.s->files; locks = git.s->locks;
        if (const auto at = git.s->words.find(git.chosen); at != git.s->words.end()) { words = at->second; have_words = true; }
    }
    if (!in_git) {
        ImGui::TextWrapped(!looked ? "Looking..." : worldshaper::Repositories::has_git()
                               ? "This project is in no Git repository yet. \"git init\" in its folder makes one."
                               : "Git is not installed.");
        ImGui::End();
        return;
    }
    ImGui::Text("Branch %s", branch.c_str());
    if (there) {
        ImGui::SameLine();
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton(behind ? ("Get Newest (" + std::to_string(behind) + ")").c_str() : "Get Newest")) get_newest();
        ImGui::SameLine();
        ImGui::BeginDisabled(!ahead);
        if (ImGui::SmallButton(ahead ? ("Send (" + std::to_string(ahead) + ")").c_str() : "Send")) send();
        ImGui::EndDisabled();
        ImGui::EndDisabled();
    }
    ImGui::SameLine();
    ImGui::TextDisabled(files.size() == 1 ? "%zu file is not in a version yet" : "%zu files are not in a version yet", files.size());

    const float bottom = ImGui::GetFrameHeightWithSpacing() * 2.0f + ImGui::GetTextLineHeightWithSpacing() * 1.5f;
    const float height = std::max(120.0f, ImGui::GetContentRegionAvail().y - bottom);
    ImGui::BeginChild("files", ImVec2(ImGui::GetContentRegionAvail().x * 0.45f, height), true);
    ImGuiListClipper rows;
    rows.Begin(static_cast<int>(files.size()));
    while (rows.Step())
        for (int i = rows.DisplayStart; i < rows.DisplayEnd; ++i) {
            const File& f = files[static_cast<std::size_t>(i)];
            ImGui::PushID(i);
            bool in = !git.left_out.count(f.path);
            if (ImGui::Checkbox("##in", &in)) { if (in) git.left_out.erase(f.path); else git.left_out.insert(f.path); }
            ImGui::SameLine();
            const auto at = locks.find(f.path);
            ImGui::PushStyleColor(ImGuiCol_Text, colour_for(f.state));
            if (ImGui::Selectable((f.path + (at != locks.end() ? at->second.mine ? "  (locked)" : "  (locked by " + at->second.who + ")" : std::string())).c_str(), git.chosen == f.path)) git.chosen = f.path;
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s: %s", f.path.c_str(), word_for(f.state));
            ImGui::PopID();
        }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("words", ImVec2(0, height), true);
    if (git.chosen.empty()) {
        ImGui::TextDisabled("Select a file to see what has changed in it.");
    } else {
        if (!have_words && git.asked != git.chosen) {
            git.asked = git.chosen;
            git.worker.add([s = git.s, folder = git.folder, path = git.chosen] { compare(s, folder, path); });
        }
        if (have_words) git.asked.clear();
        ImGui::TextWrapped("%s", have_words ? words.in_short.c_str() : "Comparing...");
        ImGui::Separator();
        for (const auto& one : words.all) {
            if (!one.object.empty()) { ImGui::TextUnformatted(one.object.c_str()); ImGui::SameLine(); }
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("%s", one.what.c_str());
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndChild();

    std::vector<std::string> chosen;
    for (const File& f : files) if (!git.left_out.count(f.path) && f.state != 'U') chosen.push_back(f.path);
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##text", "What have you changed?", git.text, sizeof git.text);
    ImGui::BeginDisabled(busy || chosen.empty() || git.text[0] == 0);
    if (ImGui::Button(("Make a Version of " + std::to_string(chosen.size()) + (chosen.size() == 1 ? " File" : " Files")).c_str())) {
        make_version(chosen, git.text);
        git.text[0] = 0;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Look Again")) work([s = git.s](const std::string& folder) { ask_git(folder, {"fetch", "--quiet"}, true); look_at_locks(s, folder, true); return std::string(); });
    if (!git.chosen.empty()) {
        const auto at = locks.find(git.chosen);
        ImGui::SameLine();
        if (at == locks.end() ? ImGui::Button("Lock") : at->second.mine && ImGui::Button("Unlock"))
            work([s = git.s, path = git.chosen, on = at == locks.end()](const std::string& folder) {
                const auto r = ask_git(folder, {"lfs", on ? "lock" : "unlock", path}, true);
                look_at_locks(s, folder, true);
                return r.ok ? path + (on ? " is locked: the others see that you work on it." : " is free again.") : r.why;
            });
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("For files that cannot be merged, such as pictures and models: the others see that\nyou are working on it, and are warned before they change it. Needs Git LFS on the server.");
    }
    ImGui::EndDisabled();
    if (busy) ImGui::TextDisabled("Git is working...");
    else if (!message.empty()) ImGui::TextWrapped("%s", message.c_str());
    else if (!locks_known) ImGui::TextDisabled("\"Look Again\" also asks the server what is new there, and who has locked what.");
    (void)st;
    ImGui::End();
}
