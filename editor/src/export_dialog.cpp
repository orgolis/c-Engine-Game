// Project > Export Game: the window with the settings, the task, what came of it, and the export
// without a window. The export itself: game_export.cpp.
#include "export_dialog.h"

#include "crash_send.h"
#include "editor_state.h"
#include "game_export.h"
#include "open_documents.h"
#include "project.h"
#include "project_paths.h"
#include "script_system.h"

#include "gws/platform/copy_file.h"
#include "gws/platform/file_dialog.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "script_os.h"   // (and windows.h)
#ifdef _WIN32
#include <shellapi.h>
#endif

namespace schizo::editor {
namespace {

struct ExportDialogText {
    char title[128]{}, version[32]{}, icon[260]{}, output[520]{}, crash_reports[300]{}, exclude[4096]{}, include[2048]{};
};
ExportDialogText& export_text() { static ExportDialogText b; return b; }

void export_copy(char* dst, size_t n, const std::string& s) { std::snprintf(dst, n, "%s", s.c_str()); }

std::string export_trim(const std::string& s) {
    const size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    return s.substr(b, s.find_last_not_of(" \t\r\n") - b + 1);
}

std::vector<std::string> export_lines(const char* text) {
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line))
        if (!export_trim(line).empty()) out.push_back(export_trim(line));
    return out;
}

std::string export_size(uint64_t b) {
    char buf[32];
    if (b >= 1024ull * 1024 * 1024) std::snprintf(buf, sizeof buf, "%.1f GB", b / (1024.0 * 1024 * 1024));
    else if (b >= 1024ull * 1024)   std::snprintf(buf, sizeof buf, "%.1f MB", b / (1024.0 * 1024));
    else                            std::snprintf(buf, sizeof buf, "%.0f KB", b / 1024.0);
    return buf;
}

std::filesystem::path this_program() {
#ifdef _WIN32
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf);
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
}

void start_program(const std::filesystem::path& program, const std::filesystem::path& folder) {
#ifdef _WIN32
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + program.wstring() + L"\"";
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.wstring().c_str(), &si, &pi)) return;
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
#else
    // (started by a program that ends at once: nobody here has to wait for it)
    (void)std::system(("cd " + script_os::in_quotes(folder.string()) + " && " + script_os::in_quotes(program.string()) + " >/dev/null 2>&1 &").c_str());
#endif
}

void open_folder(const std::filesystem::path& folder) {
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", folder.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    (void)std::system(("xdg-open " + script_os::in_quotes(folder.string()) + " >/dev/null 2>&1 &").c_str());
#endif
}

void load_settings_window(EditorState& es) {
    namespace gx = gexport;
    es.export_settings = gx::load_settings(es.project.project_dir);
    if (es.export_settings.start_scene.empty()) es.export_settings.start_scene = es.project.default_scene;
    auto& b = export_text();
    const auto& s = es.export_settings;
    export_copy(b.title, sizeof b.title, s.title.empty() ? es.project.name : s.title);
    export_copy(b.version, sizeof b.version, s.version);
    export_copy(b.icon, sizeof b.icon, s.icon);
    export_copy(b.output, sizeof b.output, s.output_dir);
    export_copy(b.crash_reports, sizeof b.crash_reports, s.crash_reports);
    std::string ex, in;
    for (const auto& e : s.exclude) ex += e + "\n";
    for (const auto& i : s.include) in += i + "\n";
    export_copy(b.exclude, sizeof b.exclude, ex);
    export_copy(b.include, sizeof b.include, in);
    es.export_plan_dirty = true;
    es.export_plan_changed_at = -1.0;
    es.export_settings_changed = false;
    es.export_save_scene = true;
}

void settings_from_text(EditorState& es) {
    auto& s = es.export_settings;
    const auto& b = export_text();
    s.title = export_trim(b.title);
    s.version = export_trim(b.version);
    s.icon = export_trim(b.icon);
    s.output_dir = export_trim(b.output);
    s.crash_reports = export_trim(b.crash_reports);
    s.exclude = export_lines(b.exclude);
    s.include = export_lines(b.include);
}

void start_export(EditorState& es) {
    namespace gx = gexport;
    gx::Request rq;
    rq.project_dir = std::filesystem::absolute(es.project.project_dir);
    rq.project_name = es.project.name;
    rq.default_scene = es.project.default_scene;
    rq.engine_version = GWS_ENGINE_VERSION;
    rq.settings = es.export_settings;
    rq.runtime_exe = this_program();
    rq.engine_root = base_dir();
    rq.build_native = [](const std::string& rel, const std::filesystem::path& out, std::string& err) {
        return export_cpp_script(rel, out.string(), err);
    };
    rq.build_csharp = [](const std::string& rel, const std::filesystem::path& out, std::string& err) {
        return export_cs_script(rel, out.string(), err);
    };
    auto result = std::make_shared<gx::Result>();
    es.game_export_running = true;
    es.game_export_succeeded = false;
    es.game_export_platform = gx::kSystem;
    es.game_export_result.clear();
    es.game_export_warnings.clear();
    es.game_export_folder.clear();
    es.game_export_exe.clear();
    es.show_game_export_dialog = true;
    es.set_status("Exporting the game...");
    const uint64_t task_id = es.tasks.submit(
        "Export game",
        [rq, result](gws::tasks::TaskContext& ctx) {
            gx::Request r = rq;
            r.progress = [&ctx](float f, const std::string& what) { ctx.set_progress(f, what); };
            *result = gx::run(r);
            if (!result->ok) throw std::runtime_error(result->message);
        },
        [&es, result](const gws::tasks::TaskInfo& info) {
            es.game_export_running = false;
            es.game_export_succeeded = info.state == gws::tasks::TaskState::Succeeded;
            es.game_export_result = es.game_export_succeeded ? result->message
                                    : (info.error.empty() ? std::string("The export was cancelled.") : info.error);
            es.game_export_warnings = result->warnings;
            es.game_export_folder = result->folder;
            es.game_export_exe = result->exe;
            es.set_status(es.game_export_succeeded ? "Game exported" : "Game export failed");
            spdlog::info("[export] {}", es.game_export_succeeded ? "done: " + result->folder.string() : "failed: " + es.game_export_result);
        });
    if (task_id == 0) {
        es.game_export_running = false;
        es.game_export_result = "The background export task could not be created.";
    } else {
        es.game_export_task_id = task_id;
    }
}

#ifndef _WIN32
// A Windows game from Linux, with the engine's source and a compiler for Windows.
std::filesystem::path cross_script() { return base_dir() / "tools" / "export_game_windows_cross.sh"; }

void start_windows_export(EditorState& es, const std::string& to) {
    const std::string manifest = (std::filesystem::path(es.project.project_dir) / project::kManifestFilename).string();
    const std::string command = script_os::in_quotes(cross_script().string()) + " " + script_os::in_quotes(manifest) + " " +
                                script_os::in_quotes((std::filesystem::path(to) / "windows").string());
    es.game_export_running = true;
    es.game_export_succeeded = false;
    es.game_export_platform = "Windows";
    es.game_export_result.clear();
    es.game_export_warnings.clear();
    es.game_export_folder.clear();
    es.game_export_exe.clear();
    es.show_game_export_dialog = true;
    auto said = std::make_shared<std::string>();
    es.game_export_task_id = es.tasks.submit(
        "Export game for Windows",
        [command, said](gws::tasks::TaskContext& ctx) {
            FILE* p = script_os::start_command(command);
            if (!p) throw std::runtime_error("The exporter could not be started.");
            char line[1024];
            while (std::fgets(line, sizeof line, p)) {
                *said += line;
                if (said->size() > 2400) said->erase(0, said->size() - 2400);
                // "[3/8] Building ..."
                int step = 0, of = 0;
                if (std::sscanf(line, "[%d/%d]", &step, &of) == 2 && of > 0) ctx.set_progress(static_cast<float>(step - 1) / static_cast<float>(of), line);
            }
            if (script_os::end_command(p) != 0) throw std::runtime_error(said->empty() ? "The exporter failed without a word." : *said);
        },
        [&es, said](const gws::tasks::TaskInfo& info) {
            es.game_export_running = false;
            es.game_export_succeeded = info.state == gws::tasks::TaskState::Succeeded;
            es.game_export_result = es.game_export_succeeded ? *said : info.error.empty() ? std::string("The export was cancelled.") : info.error;
            es.set_status(es.game_export_succeeded ? "Game exported" : "Game export failed");
        });
    if (es.game_export_task_id != 0) return;
    es.game_export_running = false;
    es.game_export_result = "The background export task could not be created.";
}
#endif

void show_settings(EditorState& es) {
    namespace gx = gexport;
    namespace fs = std::filesystem;
    if (es.show_game_export_options) {
        es.show_game_export_options = false;
        load_settings_window(es);
        ImGui::OpenPopup("Export Game##settings");
    }
    ImGui::SetNextWindowSize(ImVec2(820.0f, 0.0f), ImGuiCond_Always);   // height: what it holds
    if (!ImGui::BeginPopupModal("Export Game##settings", nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_AlwaysAutoResize)) return;
    auto& b = export_text();
    auto& s = es.export_settings;
    const fs::path proj = es.project.project_dir;
    bool changed = false;
    const float label_w = 140.0f;
    auto label = [&](const char* text) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(text);
        ImGui::SameLine(label_w);
    };

    ImGui::Text("Export %s as a %s game", es.project.name.c_str(), gx::kSystem);
    ImGui::TextDisabled("A folder players run, and a %s to share. Settings are kept in config/export.ini.", gx::kArchiveEnding);
    ImGui::Separator();
    ImGui::Spacing();

    label("Title");
    ImGui::SetNextItemWidth(360.0f);
    changed |= ImGui::InputText("##title", b.title, sizeof b.title);
    ImGui::SameLine();
    ImGui::TextUnformatted("Version");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120.0f);
    changed |= ImGui::InputText("##version", b.version, sizeof b.version);

    label("Start scene");
    ImGui::SetNextItemWidth(460.0f);
    if (ImGui::BeginCombo("##start", s.start_scene.c_str())) {
        for (const auto& f : es.export_plan.files) {
            if (f.size() < 6 || f.compare(f.size() - 6, 6, ".scene") != 0) continue;
            if (ImGui::Selectable(f.c_str(), f == s.start_scene)) { s.start_scene = f; changed = true; }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("the game starts here");

    label("Icon");
    ImGui::SetNextItemWidth(460.0f);
    changed |= ImGui::InputTextWithHint("##icon", "an image in the project, e.g. config/icon.png", b.icon, sizeof b.icon);
    ImGui::SameLine();
    if (ImGui::Button("Choose...##icon")) {
        const std::string picked = gws::platform::browse_file("Choose the game's icon (a .png)");
        if (!picked.empty()) {
            std::error_code ec;
            fs::path rel = fs::relative(fs::path(picked), proj, ec);
            if (ec || rel.empty() || *rel.begin() == "..") {
                // From outside the project: copied in, so it travels with it.
                const fs::path dst = proj / "config" / ("icon" + fs::path(picked).extension().string());
                fs::create_directories(dst.parent_path(), ec);
                gws::platform::copy_over(picked, dst, ec);
                rel = fs::relative(dst, proj, ec);
                es.set_status("Copied the icon into the project: " + rel.generic_string());
            }
            export_copy(b.icon, sizeof b.icon, rel.generic_string());
            changed = true;
        }
    }

    ImGui::SetCursorPosX(label_w);
    changed |= ImGui::Checkbox("Start in full screen (players switch with F11 or Alt+Enter)", &s.fullscreen);
    ImGui::SetCursorPosX(label_w);
    changed |= ImGui::Checkbox("Photo mode: players stop the game and take pictures (F8)", &s.photo_mode);
    ImGui::SetCursorPosX(label_w);
    changed |= ImGui::Checkbox((std::string("Also make a ") + gx::kArchiveEnding + " to share###zip").c_str(), &s.make_zip);
    ImGui::SetCursorPosX(label_w);
    {
        const std::string& from = es.export_plan.update_from;
        const std::string text = from.empty() ? "Also make a small update (from the second version on)"
                                              : "Also make a small update for players who have " + from;
        ImGui::BeginDisabled(from.empty());
        changed |= ImGui::Checkbox((text + "###update").c_str(), &s.make_update);
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("One file with what has changed. Players put it into the game's folder and start the game.\n"
                              "It is made from the list (.files) that an export leaves beside the game: keep those.");
    }
    label("Crash reports to");
    ImGui::SetNextItemWidth(460.0f);
    changed |= ImGui::InputTextWithHint("##crash_reports", "an address: a Discord webhook, or https://... (empty: they stay with the player)", b.crash_reports, sizeof b.crash_reports);
    ImGui::SetItemTooltip("After a crash the game asks the player, shows the report and sends it only after a yes.\n"
                          "Any address that takes an HTTP POST. In your own network: gws crash receive");
    if (!s.crash_reports.empty() && !crash_send::usable_address(s.crash_reports)) {
        ImGui::SetCursorPosX(label_w);
        ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.38f, 1.0f), "This has to begin with https:// (http:// only in your own network).");
    }
    const bool unsaved = es.editor_scene && es.editor_scene->HasUnsavedChanges();
    if (unsaved) {
        ImGui::SetCursorPosX(label_w);
        ImGui::Checkbox("Save the open scene first (it has unsaved changes)", &es.export_save_scene);
    }

    ImGui::Spacing();
    ImGui::BeginGroup();
    ImGui::TextUnformatted("Leave out (patterns, one a line)");
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::IsItemHovered()) {
        std::string tip = "Always left out:\n";
        int col = 0;
        for (const auto& d : gx::default_excludes()) { tip += d + (++col % 6 == 0 ? "\n" : "   "); }
        tip += "\n\n*.ext anywhere; name/ a folder; a path with / from the project root.";
        ImGui::SetTooltip("%s", tip.c_str());
    }
    changed |= ImGui::InputTextMultiline("##exclude", b.exclude, sizeof b.exclude, ImVec2(390.0f, 64.0f));
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::TextUnformatted("Keep anyway (patterns)");
    changed |= ImGui::InputTextMultiline("##include", b.include, sizeof b.include, ImVec2(-1.0f, 64.0f));
    ImGui::EndGroup();

    if (changed) {
        settings_from_text(es);
        es.export_plan_dirty = true;
        es.export_settings_changed = true;
        es.export_plan_changed_at = ImGui::GetTime();
    }
    if (es.export_plan_dirty && ImGui::GetTime() - es.export_plan_changed_at > 0.35) {
        settings_from_text(es);
        es.export_plan = gx::make_plan(proj, es.project.name, es.project.default_scene, s);
        es.export_plan_dirty = false;
    }
    const gx::Plan& p = es.export_plan;

    ImGui::Spacing();
    ImGui::BeginChild("##export_plan", ImVec2(0.0f, 210.0f), true);
    if (es.export_plan_dirty) {
        ImGui::TextDisabled("Looking at the project...");
    } else {
        ImGui::Text("Goes in: %zu project files, %s", p.files.size(), export_size(p.bytes).c_str());
        if (!p.native_scripts.empty() || !p.csharp_scripts.empty()) {
            std::string what;
            auto part = [&](size_t n, const char* lang) {
                if (n == 0) return;
                if (!what.empty()) what += " and ";
                what += std::to_string(n) + " " + lang + (n == 1 ? " script" : " scripts");
            };
            part(p.native_scripts.size(), "C++");
            part(p.csharp_scripts.size(), "C#");
            ImGui::Text("Built for the game now: %s (players need no compiler)", what.c_str());
        }
        if (!p.left_out.empty()) {
            ImGui::TextDisabled("Left out:");
            if (ImGui::BeginTable("##left_out", 3, ImGuiTableFlags_SizingFixedFit)) {
                ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthFixed, 260.0f);
                ImGui::TableSetupColumn("size", ImGuiTableColumnFlags_WidthFixed, 90.0f);
                ImGui::TableSetupColumn("files", ImGuiTableColumnFlags_WidthFixed, 90.0f);
                int shown = 0;
                for (const auto& lo : p.left_out) {
                    if (++shown > 6) break;
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("   %s", lo.what.c_str());
                    ImGui::TableNextColumn();
                    const std::string sz = export_size(lo.bytes);
                    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 80.0f - ImGui::CalcTextSize(sz.c_str()).x);
                    ImGui::TextDisabled("%s", sz.c_str());
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("%d file%s", lo.files, lo.files == 1 ? "" : "s");
                }
                ImGui::EndTable();
            }
            if (p.left_out.size() > 6) ImGui::TextDisabled("   ... and %zu more", p.left_out.size() - 6);
        }
        for (const auto& w : p.warnings) ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f), "%s", w.c_str());
        for (const auto& e : p.errors) ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.38f, 1.0f), "%s", e.c_str());
    }
    ImGui::EndChild();

    ImGui::Spacing();
    label("Export to");
    ImGui::SetNextItemWidth(560.0f);
    if (ImGui::InputTextWithHint("##out", "a folder outside the project", b.output, sizeof b.output)) {
        settings_from_text(es);
        es.export_plan_dirty = true;
        es.export_settings_changed = true;
        es.export_plan_changed_at = ImGui::GetTime();
    }
    ImGui::SameLine();
    // GWS_TEST_EXPORT_PICK=<frame>[,<frame>]: this button pressed at those frames (tests).
    static const std::vector<int> pick_frames = [] {
        std::vector<int> v;
        if (const char* e = std::getenv("GWS_TEST_EXPORT_PICK")) {
            std::stringstream ss(e);
            std::string tok;
            while (std::getline(ss, tok, ',')) v.push_back(std::atoi(tok.c_str()));
        }
        return v;
    }();
    const bool test_pick = std::find(pick_frames.begin(), pick_frames.end(), ImGui::GetFrameCount()) != pick_frames.end();
    if (ImGui::Button("Choose...##out") || test_pick) {
        const std::string picked = gws::platform::browse_folder("Choose where to export the game");
        spdlog::info("[export] folder picker returned '{}'", picked);
        if (!picked.empty()) {
            export_copy(b.output, sizeof b.output, picked);
            settings_from_text(es);
            es.export_plan_dirty = true;
            es.export_settings_changed = true;
            es.export_plan_changed_at = -1.0;
        }
    }
    if (!p.folder.empty()) {
        std::error_code ec;
        ImGui::SetCursorPosX(label_w);
        const std::string makes = "Makes the folder \"" + p.folder.filename().string() + "\"" +
                                  (p.archive.empty() ? std::string() : " and " + p.archive.filename().string());
        ImGui::TextDisabled("%s", makes.c_str());
        if (fs::exists(p.folder / gx::kMarkerFile, ec)) {
            ImGui::SetCursorPosX(label_w);
            ImGui::TextDisabled("(the earlier export there is replaced)");
        }
    }

    ImGui::Spacing();
    ImGui::Separator();
    const bool can_export = !es.export_plan_dirty && p.errors.empty() && !s.output_dir.empty() && !es.game_export_running;
    ImGui::BeginDisabled(!can_export);
    if (ImGui::Button("Export", ImVec2(130.0f, 0.0f))) {
        gx::save_settings(proj, s);
        // Not saved: no export either, it would be the scene as it was before.
        const std::string sp = es.editor_scene->GetSceneFilepath();
        if (!unsaved || !es.export_save_scene || sp.empty() || SaveSceneTo(es, sp))
            start_export(es);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Close", ImVec2(110.0f, 0.0f))) {
        if (es.export_settings_changed) gx::save_settings(proj, s);
        ImGui::CloseCurrentPopup();
    }
#ifndef _WIN32
    if (std::error_code ec; fs::is_regular_file(cross_script(), ec) && fs::is_regular_file(base_dir() / "CMakeLists.txt", ec)) {
        ImGui::SameLine();
        ImGui::BeginDisabled(!can_export);
        if (ImGui::Button("A Windows game too...", ImVec2(190.0f, 0.0f))) {
            gx::save_settings(proj, s);
            start_windows_export(es, s.output_dir);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndDisabled();
        ImGui::SetItemTooltip("Compiles the engine for Windows (the first time it loads a compiler of 84 MB). It starts at the\n"
                              "project's first scene and has no C++ or C# scripts: the complete one is made by the editor on Windows.");
    }
#endif
    ImGui::EndPopup();
}
// How far it is, and what came of it.
void show_result(EditorState& editor_state) {
    if (editor_state.show_game_export_dialog) {
        ImGui::OpenPopup("Export Game");
        editor_state.show_game_export_dialog = false;
    }
    ImGui::SetNextWindowSize(ImVec2(720.0f, 400.0f), ImGuiCond_Always);
    if (ImGui::BeginPopupModal("Export Game", nullptr, ImGuiWindowFlags_NoResize)) {
        if (editor_state.game_export_running) {
            gws::tasks::TaskInfo export_task;
            bool task_found = false;
            for (const auto& task : editor_state.tasks.snapshot()) {
                if (task.id == editor_state.game_export_task_id) {
                    export_task = task;
                    task_found = true;
                    break;
                }
            }
            const float progress = task_found ? export_task.progress : 0.0f;
            const int percent = static_cast<int>(std::clamp(progress, 0.0f, 1.0f) * 100.0f);
            const std::string heading = "Building " + editor_state.game_export_platform + " game";
            ImGui::TextUnformatted(heading.c_str());
            ImGui::Dummy(ImVec2(0.0f, 8.0f));
            const std::string overlay = std::to_string(percent) + "%";
            ImGui::ProgressBar(std::clamp(progress, 0.0f, 1.0f),
                               ImVec2(-1.0f, 24.0f), overlay.c_str());
            ImGui::Dummy(ImVec2(0.0f, 8.0f));
            if (task_found && !export_task.status.empty())
                ImGui::TextWrapped("%s", export_task.status.c_str());
            else
                ImGui::TextDisabled("Preparing export...");
            ImGui::TextDisabled("Keep the editor open until the export is complete.");
        } else if (editor_state.game_export_succeeded) {
            ImGui::TextColored(ImVec4(0.30f, 0.86f, 0.55f, 1.0f),
                               "Export completed successfully");
            ImGui::ProgressBar(1.0f, ImVec2(-1.0f, 24.0f), "100%");
            ImGui::TextUnformatted("Exported package:");
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.38f, 1.0f),
                               "Export failed");
            ImGui::ProgressBar(0.0f, ImVec2(-1.0f, 24.0f), "Failed");
        }
        if (!editor_state.game_export_running) {
            ImGui::BeginChild("##game_export_result", ImVec2(0.0f, -42.0f), true);
            ImGui::PushTextWrapPos(0.0f);
            ImGui::TextWrapped("%s", editor_state.game_export_result.c_str());
            for (const auto& w : editor_state.game_export_warnings)
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.35f, 1.0f), "%s", w.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndChild();
            ImGui::Separator();
            if (editor_state.game_export_succeeded && !editor_state.game_export_exe.empty()) {
                // The exported program itself, from its folder, as a player starts it.
                if (ImGui::Button("Play", ImVec2(110.0f, 0.0f))) start_program(editor_state.game_export_exe, editor_state.game_export_folder);
                ImGui::SameLine();
                if (ImGui::Button("Open Folder", ImVec2(130.0f, 0.0f))) open_folder(editor_state.game_export_folder);
                ImGui::SameLine();
            }
            if (ImGui::Button("OK", ImVec2(110.0f, 0.0f))) ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

}  // namespace

void show_export_windows(EditorState& st) {
    show_settings(st);
    show_result(st);
}

void export_with_saved_settings(EditorState& st) {
    load_settings_window(st);
    settings_from_text(st);
    start_export(st);
}

int export_without_window(const std::string& manifest, const std::string& out_dir) {
    namespace gx = gexport;
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path out = fs::absolute(out_dir, ec);
    project::ProjectManifest pm;
    if (!project::ProjectManifest::load(manifest, pm)) {
        std::fprintf(stderr, "[export] cannot read %s\n", manifest.c_str());
        return 2;
    }
    fs::current_path(pm.project_dir, ec);   // scripts build from the project, as in the editor
    gx::Request rq;
    rq.project_dir = fs::absolute(pm.project_dir);
    rq.project_name = pm.name;
    rq.default_scene = pm.default_scene;
    rq.engine_version = GWS_ENGINE_VERSION;
    rq.settings = gx::load_settings(pm.project_dir);
    rq.settings.output_dir = out.string();
    rq.runtime_exe = this_program();
    rq.engine_root = base_dir();
    rq.build_native = [](const std::string& rel, const fs::path& o, std::string& err) {
        return export_cpp_script(rel, o.string(), err);
    };
    rq.build_csharp = [](const std::string& rel, const fs::path& o, std::string& err) {
        return export_cs_script(rel, o.string(), err);
    };
    int last = -1;
    rq.progress = [&last](float f, const std::string& what) {
        const int pct = static_cast<int>(f * 100.0f);
        if (pct == last) return;
        last = pct;
        std::printf("[export] %3d%%  %s\n", pct, what.c_str());
        std::fflush(stdout);
    };
    const gx::Result r = gx::run(rq);
    for (const auto& w : r.warnings) std::printf("[export] warning: %s\n", w.c_str());
    std::printf("%s\n", r.message.c_str());
    std::fflush(stdout);
    return r.ok ? 0 : 1;
}

}  // namespace schizo::editor
