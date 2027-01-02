#include "project_check_panel.h"

#include "asset_browser_panel.h"
#include "asset_file_ops.h"
#include "credits_panel.h"
#include "editor_state.h"
#include "editor_scene.h"
#include "project_links.h"
#include "project_upgrade.h"

#include <imgui.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using gws::assets::ProjectLinks;
using schizo::editor::OldFile;

namespace {

// One file in a table: pressing it shows where it is.
void file_cell(const fs::path& folder, const std::string& rel, int line = 0) {
    std::error_code ec;
    const std::string shown = line > 0 ? rel + " (" + std::to_string(line) + ")" : rel;
    if (ImGui::Selectable(shown.c_str())) schizo::editor::AssetBrowserPanel::OsReveal((folder / fs::path(rel)).make_preferred().string());
    ImGui::SetItemTooltip("%s", "Show it in its folder");
}

void broken_table(const fs::path& folder, const ProjectLinks& links) {
    if (!ImGui::BeginTable("broken", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Named in (line)", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("What is wrong", ImGuiTableColumnFlags_WidthStretch, 0.6f);
    ImGui::TableHeadersRow();
    ImGuiListClipper rows;
    rows.Begin(static_cast<int>(links.broken.size()));
    while (rows.Step()) {
        for (int i = rows.DisplayStart; i < rows.DisplayEnd; ++i) {
            const auto& m = links.broken[static_cast<size_t>(i)];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            file_cell(folder, m.file, m.line);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(m.path.c_str());
            ImGui::TableNextColumn();
            using State = gws::assets::Mention::State;
            ImGui::TextUnformatted(m.state == State::OtherCase ? "other capitals (fails on Linux)"
                                   : m.state == State::Outside ? "outside the project"
                                   : m.in_script               ? "missing, if the script uses it"
                                                               : "missing");
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
}

void unused_table(const fs::path& folder, const ProjectLinks& links) {
    if (!ImGui::BeginTable("unused", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV)) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("File", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFontSize() * 5.0f);
    ImGui::TableHeadersRow();
    ImGuiListClipper rows;
    rows.Begin(static_cast<int>(links.unused.size()));
    while (rows.Step()) {
        for (int i = rows.DisplayStart; i < rows.DisplayEnd; ++i) {
            const auto& u = links.unused[static_cast<size_t>(i)];
            ImGui::PushID(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            file_cell(folder, u.file);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(schizo::editor::assetops::human_size(u.bytes).c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndTable();
}

// Files an older editor has written, and the button that makes them new.
void old_tab(EditorState& st, const fs::path& folder, std::vector<OldFile>& old, schizo::editor::UpgradeResult& done) {
    ImGui::PushTextWrapPos();
    if (!old.empty()) {
        ImGui::TextUnformatted("These were saved by an older editor. They open as they are. Brought up to date, every object has an ID that stays, "
                               "so several people can work on one scene and Git recognises an object.");
        const bool unsaved = st.editor_scene && st.editor_scene->HasUnsavedChanges();
        ImGui::BeginDisabled(unsaved);
        if (ImGui::Button("Bring them up to date")) {
            done = schizo::editor::upgrade_files(folder, old);
            old = schizo::editor::old_files(folder);
        }
        ImGui::EndDisabled();
        if (unsaved) { ImGui::SameLine(); ImGui::TextDisabled("Save the open scene first."); }
        else { ImGui::SameLine(); ImGui::TextDisabled("The files as they are now are kept in .old_files."); }
    }
    ImGui::PopTextWrapPos();
    if (ImGui::BeginChild("files")) {
        for (const auto& f : done.failed) ImGui::BulletText("Not changed: %s", f.c_str());
        for (const auto& f : done.said) ImGui::BulletText("%s", f.c_str());
        for (const auto& f : old) ImGui::BulletText("%s", f.file.c_str());
    }
    ImGui::EndChild();
}

}  // namespace

void ShowProjectCheck(EditorState& st) {
    struct Found { ProjectLinks links; std::vector<OldFile> old; };
    static std::future<Found> working;
    static ProjectLinks links;
    static std::vector<OldFile> old;
    static schizo::editor::UpgradeResult done;
    static fs::path folder;
    static bool was_open = false, have = false;
    // Once, after the project was opened: whether an older editor has written some of it.
    static std::future<size_t> first = std::async(std::launch::async, [at = fs::current_path()] { return schizo::editor::old_files(at).size(); });
    if (first.valid() && first.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        if (const size_t n = first.get(); n > 0)
            st.set_status(std::to_string(n) + (n == 1 ? " file was" : " files were") + " saved by an older editor. They work as they are; View > Check Project brings them up to date.");
    const bool opened = st.show_project_check && !was_open;
    was_open = st.show_project_check;
    if (!st.show_project_check) return;
    const auto look = [&] {
        if (working.valid()) return;
        std::error_code ec;
        folder = fs::current_path(ec);     // a project is opened by going into its folder
        working = std::async(std::launch::async, [at = folder] { return Found{gws::assets::check_links(at), schizo::editor::old_files(at)}; });
    };
    if (opened) look();
    if (working.valid() && working.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        Found f = working.get();
        links = std::move(f.links);
        old = std::move(f.old);
        have = true;
        FilesWithoutCredit(true);
    }
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 56.0f, ImGui::GetFontSize() * 30.0f), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Check Project", &st.show_project_check)) {
        ImGui::BeginDisabled(working.valid());
        if (ImGui::Button("Check again")) look();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        if (working.valid()) ImGui::TextDisabled("Looking through the project...");
        else if (have) ImGui::TextDisabled("%zu files read, %zu names in them. It reads what is saved on the disk.", links.files, links.mentions);
        if (have && ImGui::BeginTabBar("kinds")) {
            if (ImGui::BeginTabItem(("Broken (" + std::to_string(links.broken.size()) + ")###broken").c_str())) {
                if (links.broken.empty()) ImGui::TextUnformatted("Every file that is named is there.");
                else broken_table(folder, links);
                ImGui::EndTabItem();
            }
            uint64_t bytes = 0;
            for (const auto& u : links.unused) bytes += u.bytes;
            if (ImGui::BeginTabItem(("Not used (" + std::to_string(links.unused.size()) + ", " + schizo::editor::assetops::human_size(bytes) + ")###unused").c_str())) {
                ImGui::PushTextWrapPos();
                ImGui::TextDisabled("No scene, screen, gameplay file or script names these. Look before you delete: a script can put a name together while it runs.");
                ImGui::PopTextWrapPos();
                if (!links.unused.empty()) unused_table(folder, links);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem(("Credits (" + std::to_string(FilesWithoutCredit(false)) + " missing)###credits").c_str())) {
                ShowCreditsTab(st);
                ImGui::EndTabItem();
            }
            if ((!old.empty() || !done.said.empty() || !done.failed.empty()) &&
                ImGui::BeginTabItem(("Older files (" + std::to_string(old.size()) + ")###old").c_str())) {
                old_tab(st, folder, old, done);
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
    }
    ImGui::End();
}
