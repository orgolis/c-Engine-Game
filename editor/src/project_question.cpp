#include "project_question.h"

#include "autosave.h"
#include "save_files.h"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <system_error>
#include <utility>

namespace schizo::editor {

namespace fs = std::filesystem;

namespace {

std::string file_name(const std::string& path) { return path.substr(path.find_last_of("/\\") + 1); }

// "main.scene", and when the file was written after the copy was made, that and when.
std::string line_of(const CopiedDocument& d, const fs::path& project, std::time_t saved) {
    if (d.original.empty()) return "a new " + d.kind;
    std::error_code ec;
    const auto time = fs::last_write_time(project / schizo::scene::disk_path(d.original), ec);
    if (ec) return file_name(d.original) + "   (its file is not there any more)";
    const auto ago = std::chrono::duration_cast<std::chrono::seconds>(fs::file_time_type::clock::now() - time);
    const std::time_t written = std::time(nullptr) - static_cast<std::time_t>(ago.count());
    if (written <= saved + 1) return file_name(d.original);
    return file_name(d.original) + "   (its file is newer than the copy: " + when_text(written) + ")";
}

}  // namespace

std::optional<ProjectQuestion> ProjectQuestion::before(const fs::path& project, std::string name, bool without_scripts) {
    ProjectQuestion q;
    q.left_ = left_overs(project);
    if (q.left_.empty()) return std::nullopt;
    q.name_           = std::move(name);
    q.opening_        = q.left_.front().opening;
    q.without_scripts = without_scripts || q.opening_;
    q.offer_newest();
    return q;
}

void ProjectQuestion::offer_newest() {
    copy_ = static_cast<std::size_t>(std::find_if(left_.begin(), left_.end(), [](const LeftOver& l) { return !l.copy.empty(); }) - left_.begin());
    lines_.clear();
    if (copy_ == left_.size()) return;
    const LeftOver& l       = left_[copy_];
    const fs::path  project = l.folder.parent_path().parent_path();
    for (const CopiedDocument& d : l.documents) lines_.push_back(line_of(d, project, l.saved));
}

void ProjectQuestion::delete_copy() {
    delete_left_over(left_[copy_]);
    left_.erase(left_.begin() + static_cast<std::ptrdiff_t>(copy_));
    offer_newest();
}

LeftOver ProjectQuestion::take_copy() {
    if (copy_ == left_.size()) return {};
    LeftOver l = std::move(left_[copy_]);
    left_.erase(left_.begin() + static_cast<std::ptrdiff_t>(copy_));
    offer_newest();
    return l;
}

ProjectQuestion::Answer ProjectQuestion::frame() {
    const std::string title = name_ + " was not closed properly###project_question";
    if (!shown_) {
        ImGui::OpenPopup(title.c_str());
        shown_ = true;
    } else if (!ImGui::IsPopupOpen(title.c_str())) {     // closed from outside: Escape, with keyboard navigation
        return Answer::Back;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(title.c_str(), nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return Answer::None;

    Answer     answer   = Answer::None;
    const bool has_copy = copy_ < left_.size();
    ImGui::TextUnformatted(opening_ ? "The editor stopped while it was opening this project."
                                    : "The editor stopped before everything was saved.");
    if (has_copy) {
        ImGui::Text("What was not saved is in a copy: %s.", when_text(left_[copy_].saved).c_str());
        for (const std::string& line : lines_) ImGui::BulletText("%s", line.c_str());
        const auto older = std::count_if(left_.begin(), left_.end(), [](const LeftOver& l) { return !l.copy.empty(); }) - 1;
        if (older > 0) ImGui::TextDisabled("There are older copies too (%d). They are offered at the next start.", static_cast<int>(older));
        ImGui::TextDisabled("Opening the copy changes none of your files: save what you want to keep.");
    }
    ImGui::Spacing();
    ImGui::Checkbox("Without scripts and editor extensions", &without_scripts);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("For a script or an extension that brings the editor down.\n"
                          "Later, Tools > Load Scripts and Extensions brings them back.");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const auto button = [&](const char* text, Answer is, const char* tip) {
        if (ImGui::Button(text, ImVec2(ImGui::CalcTextSize(text).x + 32.0f, 0.0f))) answer = is;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tip);
    };
    if (has_copy) {
        button("Open the copy", Answer::Copy, "As it was, and not saved yet.");
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        button("Open what was saved", Answer::Saved, "The copy stays, and is offered again at the next start.");
    } else {
        button("Open", Answer::Saved, "The project with the scene it starts with.");
        ImGui::SetItemDefaultFocus();
    }
    ImGui::SameLine();
    button("Open an empty scene", Answer::Empty, "For a scene that brings the editor down. Its file stays as it is.");
    ImGui::SameLine();
    button("Back to the projects", Answer::Back, "Opens nothing, and changes nothing.");

    const bool asked_twice = deleting_;
    if (has_copy) {
        ImGui::Spacing();
        if (!deleting_) {
            if (ImGui::SmallButton("Delete the copy...")) deleting_ = true;
        } else {
            ImGui::TextUnformatted("Delete it? What was not saved is gone then.");
            ImGui::SameLine();
            const bool yes = ImGui::SmallButton("Delete it");
            ImGui::SameLine();
            if (ImGui::SmallButton("Keep it") || yes) deleting_ = false;
            if (yes) delete_copy();
        }
    }

    // (Not in its first frame: the key may still be the one that has chosen the project. And
    // Enter on something that has the keys is for that.)
    if (!ImGui::IsWindowAppearing() && answer == Answer::None) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) answer = Answer::Back;
        if (!asked_twice && !ImGui::IsAnyItemFocused() &&
            (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)))
            answer = has_copy ? Answer::Copy : Answer::Saved;
    }
    if (answer != Answer::None) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();

    // That an editor stopped while it opened the project is told now. (Those without a copy
    // have nothing else to say.)
    if (answer != Answer::None && answer != Answer::Back) {
        for (LeftOver& l : left_)
            if (l.copy.empty()) delete_left_over(l);
        std::erase_if(left_, [](const LeftOver& l) { return l.folder.empty(); });
        offer_newest();
    }
    return answer;
}

}  // namespace schizo::editor
