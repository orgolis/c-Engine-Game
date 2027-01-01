#include "account_window.h"

#include "editor_state.h"
#include "online/account_page.h"
#include "project.h"

#include <imgui.h>

#include <cstdlib>
#include <filesystem>
#include <memory>

namespace schizo::editor {

bool accounts_open() {
    static const bool open = std::getenv("GWS_ACCOUNTS") != nullptr;
    return open;
}

void ShowAccountWindow(EditorState& st) {
    static std::unique_ptr<worldshaper::AccountPage> page;
    if (page) page->update();
    if (!st.show_account) return;
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 46.0f, ImGui::GetFontSize() * 40.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Account and Groups", &st.show_account)) { ImGui::End(); return; }
    if (std::getenv("GWS_ONLINE_DISABLE")) {
        ImGui::TextDisabled("Switched off (GWS_ONLINE_DISABLE).");
        ImGui::End();
        return;
    }
    if (!page) {
        namespace fs = std::filesystem;
        page = std::make_unique<worldshaper::AccountPage>(fs::path(schizo::project::ProjectsRegistry::config_path()).parent_path().string());
        page->projects = [] {
            std::vector<worldshaper::LocalProject> all;
            schizo::project::ProjectsRegistry known;
            known.load();
            for (const auto& p : known.items()) {
                schizo::project::ProjectManifest m;
                if (schizo::project::ProjectManifest::load(p.manifest_path, m)) all.push_back({fs::path(p.manifest_path).parent_path().string(), m.name.empty() ? p.name : m.name, m.engine_version});
            }
            return all;
        };
        page->folder_for = [] { return schizo::project::default_projects_dir(); };
        page->added = [](const std::string& folder) {
            const std::string manifest = (fs::path(folder) / schizo::project::kManifestFilename).string();
            schizo::project::ProjectManifest m;
            if (!schizo::project::ProjectManifest::load(manifest, m)) return;
            schizo::project::ProjectsRegistry known;
            known.load();
            known.add({m.name, manifest});
            known.save();
        };
    }
    if (ImGui::BeginTabBar("account")) {
        if (!st.project.project_dir.empty() && ImGui::BeginTabItem("This project")) {
            page->draw_project({st.project.project_dir, st.project.name, st.project.engine_version});
            ImGui::TextDisabled("Save your scene first: what is sent is what the files say.");
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Groups")) { page->draw_groups(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Account")) { page->draw_account(); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::End();
}

}  // namespace schizo::editor
