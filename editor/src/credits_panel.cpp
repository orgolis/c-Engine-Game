#include "credits_panel.h"

#include "asset_credits.h"
#include "asset_path_util.h"
#include "editor_state.h"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using gws::assets::Credit;
using gws::assets::Credits;
using gws::assets::CreditReport;

namespace {

struct Question {
    std::vector<std::string> paths;
    char licence[128] = "";
    char from[512] = "";
    bool whole_folder = false;
    bool opened = false;      // bring it to the front once
    bool failed = false;
};
Question g_ask;
Credit g_last;                // what was said last: files come in groups

CreditReport g_report;        // of the whole project

fs::path project() { std::error_code ec; return fs::current_path(ec); }   // a project is opened by going into its folder

std::string folder_of(const std::string& path) {
    const size_t cut = path.find_last_of('/', path.empty() || path.back() != '/' ? std::string::npos : path.size() - 2);
    return cut == std::string::npos ? std::string() : path.substr(0, cut + 1);
}

// Every model, picture and sound under assets/ and what is said about it.
CreditReport look() {
    std::vector<std::string> files;
    std::error_code ec;
    const fs::path at = project();
    for (fs::recursive_directory_iterator it(at / "assets", fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code skip;
        if (!it->is_regular_file(skip)) continue;
        const std::u8string rel = it->path().lexically_relative(at).generic_u8string();
        std::string name(rel.begin(), rel.end());
        if (gws::assets::has_a_maker(name)) files.push_back(std::move(name));
    }
    return gws::assets::credit_report(Credits::read(at), files);
}

void fill(const Credit& c) {
    std::snprintf(g_ask.licence, sizeof g_ask.licence, "%s", c.licence.c_str());
    std::snprintf(g_ask.from, sizeof g_ask.from, "%s", c.from.c_str());
}

void licence_field() {
    ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() - ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::InputTextWithHint("##licence", "Choose one, or type its name", g_ask.licence, sizeof g_ask.licence);
    ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
    if (ImGui::BeginCombo("##known", nullptr, ImGuiComboFlags_NoPreview | ImGuiComboFlags_PopupAlignLeft)) {
        for (const auto& l : gws::assets::known_licences()) {
            if (ImGui::Selectable(l.name)) std::snprintf(g_ask.licence, sizeof g_ask.licence, "%s", l.name);
            if (l.not_for_sale) ImGui::SetItemTooltip("%s", "Not in a game that is sold or earns money");
            else if (l.name_the_maker) ImGui::SetItemTooltip("%s", "Asks for the maker's name");
        }
        ImGui::EndCombo();
    }
}

}  // namespace

void AskWhoMade(const std::vector<std::string>& paths, bool new_files) {
    const Credits said = Credits::read(project());
    if (!new_files) g_ask = {};
    const bool first = g_ask.paths.empty();
    for (const std::string& p : paths) {
        if (new_files && (!gws::assets::has_a_maker(p) || said.of(p))) continue;
        if (std::find(g_ask.paths.begin(), g_ask.paths.end(), p) == g_ask.paths.end()) g_ask.paths.push_back(p);
    }
    if (g_ask.paths.empty() || !first) return;
    const Credit* now = new_files ? nullptr : said.of(g_ask.paths.front());
    fill(now ? *now : g_last);
    g_ask.opened = true;
}

void ShowWhoMade(EditorState& st) {
    if (g_ask.paths.empty()) return;
    const float em = ImGui::GetFontSize();
    if (std::exchange(g_ask.opened, false)) {
        ImGui::SetNextWindowFocus();
        const ImGuiViewport* v = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(v->WorkPos.x + v->WorkSize.x * 0.5f, v->WorkPos.y + v->WorkSize.y * 0.4f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    }
    ImGui::SetNextWindowSize(ImVec2(em * 34.0f, 0.0f));
    bool open = true;
    if (ImGui::Begin("Who made this?", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        const size_t shown = std::min<size_t>(g_ask.paths.size(), 5);
        for (size_t i = 0; i < shown; ++i) ImGui::BulletText("%s", g_ask.paths[i].c_str());
        if (g_ask.paths.size() > shown) ImGui::TextDisabled("and %zu more", g_ask.paths.size() - shown);
        ImGui::Spacing();
        ImGui::TextUnformatted("Licence");
        licence_field();
        const auto* known = gws::assets::known_licence(g_ask.licence);
        const bool own = known && std::string(known->name) == gws::assets::kOwnWork;
        ImGui::BeginDisabled(own);
        ImGui::TextUnformatted("Who made it, and where you found it");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##from", "Name, https://...", g_ask.from, sizeof g_ask.from);
        ImGui::EndDisabled();
        const std::string folder = folder_of(g_ask.paths.front());
        const bool one_folder = !folder.empty() && g_ask.paths.front().back() != '/' &&
                                std::all_of(g_ask.paths.begin(), g_ask.paths.end(), [&](const std::string& p) { return folder_of(p) == folder; });
        if (one_folder) {
            ImGui::Checkbox(("For everything in " + folder).c_str(), &g_ask.whole_folder);
            ImGui::SetItemTooltip("%s", "Also for what comes into it later. A file with a line of its own keeps it.");
        }
        ImGui::PushTextWrapPos();
        if (known && known->not_for_sale) ImGui::TextUnformatted("This licence does not allow it in a game that is sold or earns money.");
        else if (known && known->name_the_maker && !*g_ask.from) ImGui::TextUnformatted("This licence asks for the maker's name.");
        else ImGui::TextDisabled("The exported game gets a CREDITS.txt with the work of others.");
        if (g_ask.failed) ImGui::TextUnformatted("config/credits.txt could not be written.");
        ImGui::PopTextWrapPos();
        ImGui::BeginDisabled(!*g_ask.licence && !*g_ask.from);
        if (ImGui::Button("Save", ImVec2(em * 8.0f, 0.0f))) {
            Credits c = Credits::read(project());
            g_last = {"", g_ask.licence, own ? "" : g_ask.from};
            if (one_folder && g_ask.whole_folder) c.set({folder, g_last.licence, g_last.from});
            else for (const std::string& p : g_ask.paths) c.set({p, g_last.licence, g_last.from});
            if (c.write(project())) {
                st.set_status("Written to config/credits.txt");
                open = false;
                g_report = look();
            } else {
                g_ask.failed = true;
            }
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Not now", ImVec2(em * 8.0f, 0.0f))) open = false;
        ImGui::SetItemTooltip("%s", "View > Check Project > Credits lists what is missing");
    }
    ImGui::End();
    if (!open) g_ask = {};
}

size_t FilesWithoutCredit(bool again) {
    if (again) g_report = look();
    return g_report.nothing_said.size();
}

void ShowCreditsTab(EditorState&) {
    ImGui::PushTextWrapPos();
    ImGui::TextDisabled("Who made the models, pictures and sounds, and under which licence. The exported game gets a CREDITS.txt with the work of others.");
    ImGui::PopTextWrapPos();
    if (!ImGui::BeginChild("credits")) { ImGui::EndChild(); return; }
    int id = 0;
    const auto change = [&](const std::string& path, const char* text) {
        ImGui::PushID(id++);
        if (ImGui::SmallButton(text)) AskWhoMade({path}, false);
        ImGui::PopID();
        ImGui::SameLine();
    };
    if (!g_report.nothing_said.empty() && ImGui::CollapsingHeader(("Nothing said yet (" + std::to_string(g_report.nothing_said.size()) + ")###none").c_str(), ImGuiTreeNodeFlags_DefaultOpen)) {
        std::map<std::string, std::vector<const std::string*>> by_folder;
        for (const auto& f : g_report.nothing_said) by_folder[folder_of(f)].push_back(&f);
        for (const auto& [folder, files] : by_folder) {
            change(folder, "Say it");
            if (ImGui::TreeNode(folder.c_str(), "%s  (%zu)", folder.c_str(), files.size())) {
                for (const std::string* f : files) {
                    change(*f, "Say it");
                    ImGui::TextUnformatted(f->c_str() + folder.size());
                }
                ImGui::TreePop();
            }
        }
    }
    const auto list = [&](const char* title, const std::vector<std::string>& files) {
        if (files.empty() || !ImGui::CollapsingHeader((std::string(title) + " (" + std::to_string(files.size()) + ")###" + title).c_str(), ImGuiTreeNodeFlags_DefaultOpen)) return;
        for (const auto& f : files) { change(f, "Change"); ImGui::TextUnformatted(f.c_str()); }
    };
    list("The licence asks for the maker's name", g_report.no_maker);
    list("Not allowed in a game that is sold or earns money", g_report.not_for_sale);
    if (!g_report.used.empty() && ImGui::CollapsingHeader("The work of others", ImGuiTreeNodeFlags_DefaultOpen)) {
        for (const auto& u : g_report.used) {
            change(u.credit.path, "Change");
            ImGui::Text("%s", u.credit.path.c_str());
            ImGui::SameLine();
            ImGui::TextDisabled("%s%s%s", u.credit.licence.c_str(), u.credit.from.empty() ? "" : ", ", u.credit.from.c_str());
        }
    }
    if (g_report.nothing_said.empty() && g_report.used.empty()) ImGui::TextUnformatted("Nothing of others is in this project.");
    ImGui::EndChild();
}
