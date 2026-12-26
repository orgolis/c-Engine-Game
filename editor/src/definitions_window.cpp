#include "definitions_window.h"

#include "asset_browser_panel.h"
#include "asset_file_ops.h"
#include "ecs/gameplay_definition_files.h"
#include "ecs_bridge.h"
#include "editor_state.h"
#include "items_panel.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace ecs = schizo::ecs;
namespace ed  = schizo::editor;
namespace fs  = std::filesystem;

int ReloadDefinitions(EditorState& st) { return st.ecs_bridge ? st.ecs_bridge->load_gameplay_data(ecs::kGameplayFolder) : 0; }

void DefinitionsSaved(EditorState& st, const std::string& path, const std::string& text) {
    std::error_code ec;
    if (ed::assetops::is_inside(ecs::path_of(path), fs::absolute(ecs::kGameplayFolder, ec))) ReloadDefinitions(st);
    else ecs::register_items_text(text);   // no game loads it from there: known until the project is opened again
}

void SplitItemsFiles(EditorState& st, const fs::path& which) {
    std::string& report = st.items_panel.report;
    const fs::path open = ecs::path_of(st.items_doc.path);
    std::error_code ec;
    if (st.items_doc.dirty && ecs::is_items_file(open) && (which.empty() || fs::equivalent(open, which, ec))) {
        report = "Not split: " + ecs::shown_path(open.filename()) + " is open with changes that are not saved. Save it first.";
        return;
    }
    const ecs::SplitResult r = ecs::split_items_files(ecs::kGameplayFolder, which.empty() ? std::vector<fs::path>{} : std::vector<fs::path>{which});
    std::string said;
    if (r.done) {
        said = std::to_string(r.things) + " things have a file of their own now, in the folders of " + ecs::kGameplayFolder +
               ". Read back, every one is the same as before.\n";
        for (const fs::path& p : r.put_away) said += "\nPut away, and no longer loaded: " + ecs::shown_path(p.filename());
        if (!r.not_taken.empty()) said += "\n\nLeft in there, because the game did not use it:";
        constexpr std::size_t kShown = 20;
        for (std::size_t i = 0; i < r.not_taken.size(); ++i) {
            if (i < kShown) said += "\n- " + r.not_taken[i];
            spdlog::info("[definitions] not taken: {}", r.not_taken[i]);
        }
        if (r.not_taken.size() > kShown) said += "\n... and " + std::to_string(r.not_taken.size() - kShown) + " more: the log has them all";
        ReloadDefinitions(st);
        if (!st.items_doc.path.empty() && !fs::exists(open, ec)) {   // it was one of them
            st.items_panel = {};
            st.items_doc   = {};
        }
        if (st.asset_browser) st.asset_browser->RefreshAssets();
    } else {
        said = "Nothing was changed.\n\n" + r.why;
    }
    spdlog::info("[definitions] split: {}", said);
    st.items_panel.report = std::move(said);
}

void ConnectDefinitions(EditorState& st) {
    st.asset_browser->on_definitions_changed = [&st] { ReloadDefinitions(st); };
    st.asset_browser->on_split_items = [&st](const fs::path& which) { SplitItemsFiles(st, which); };
}

void DrawDefinitionsMenu(EditorState& st) {
    if (!st.ecs_bridge) return;
    ImGui::Separator();
    if (ImGui::MenuItem("Reload Items, Weapons, Abilities..."))
        st.set_status("Reloaded " + std::to_string(ReloadDefinitions(st)) + " definition(s) from " + ecs::kGameplayFolder);
    if (ImGui::MenuItem("Create Example Definitions")) {
        const std::size_t made = ecs::write_definitions(ecs::kGameplayFolder, ecs::item_file_template()).size();
        ReloadDefinitions(st);
        if (st.asset_browser) st.asset_browser->RefreshAssets();
        st.set_status(made ? "Wrote " + std::to_string(made) + " example file(s) to " + ecs::kGameplayFolder
                           : std::string("No example was written: they are there already, or the folder cannot be written"));
    }
    if (ImGui::MenuItem("Split All .items Files into Single Files")) SplitItemsFiles(st, {});
    ImGui::SetItemTooltip("Every item, weapon, ability ... gets a file of its own.\nThe .items files are kept as .items.bak.");
}

void DrawItemsWindow(EditorState& st) {
    // GWS_TEST_ITEMS=<file>: open it in the Items window at start -- for a screenshot.
    static bool test_items_done = false;
    if (!test_items_done) {
        test_items_done = true;
        const char* file = std::getenv("GWS_TEST_ITEMS");
        if (file && ed::load_items_doc(file, st.items_panel.doc)) {
            st.items_doc.path       = file;
            st.items_doc.saved_text = ecs::items_doc_to_text(st.items_panel.doc);
            st.show_items           = true;
            const char* sel = std::getenv("GWS_TEST_ITEMS_SELECT");
            st.items_panel.selected = sel ? std::atoi(sel) : 0;
        }
    }
    if (st.show_items) ed::draw_items_panel(st.show_items, st.items_panel, &st.items_doc);
    if (st.items_panel.split_requested) {
        st.items_panel.split_requested = false;
        SplitItemsFiles(st, ecs::path_of(st.items_doc.path));
    }

    constexpr const char* kReport = "Split into single files##report";
    if (!st.items_panel.report.empty() && !ImGui::IsPopupOpen(kReport)) ImGui::OpenPopup(kReport);
    if (ImGui::BeginPopupModal(kReport, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::BeginChild("##text", ImVec2(560.0f, 0.0f), ImGuiChildFlags_AutoResizeY);
        ImGui::TextWrapped("%s", st.items_panel.report.c_str());
        ImGui::EndChild();
        ImGui::Separator();
        if (ImGui::Button("OK", ImVec2(120.0f, 0.0f)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            st.items_panel.report.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}
