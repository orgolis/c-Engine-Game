#include "unsaved_question.h"

#include <imgui.h>

#include <utility>

namespace schizo::editor {

void UnsavedQuestion::ask(std::string what, std::function<std::vector<UnsavedWork>()> unsaved, std::function<void()> then) {
    what_    = std::move(what);
    unsaved_ = std::move(unsaved);
    then_    = std::move(then);
}

void UnsavedQuestion::cancel() {
    then_  = nullptr;
    shown_ = false;
}

void UnsavedQuestion::go() {
    const auto then = std::move(then_);
    cancel();   // first: what happens now may itself ask for something
    then();
}

void UnsavedQuestion::frame() {
    if (!then_) return;
    const std::vector<UnsavedWork> work = unsaved_ ? unsaved_() : std::vector<UnsavedWork>{};
    constexpr const char* kTitle = "Save the changes?";
    if (work.empty() && !shown_) { go(); return; }

    if (!shown_) {
        ImGui::OpenPopup(kTitle);
        shown_ = true;
    } else if (!ImGui::IsPopupOpen(kTitle)) {   // closed from outside: Escape, with keyboard navigation
        cancel();
        return;
    }
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(kTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;

    if (work.size() == 1) {
        ImGui::Text("%s has changes that are not saved.", work.front().name.c_str());
    } else {
        ImGui::TextUnformatted("These have changes that are not saved:");
        for (const auto& w : work) ImGui::BulletText("%s", w.name.c_str());
    }
    ImGui::Text("%s Without saving, the changes are lost.", what_.c_str());
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    enum class Answer { None, Save, Drop, Cancel } answer = Answer::None;
    if (ImGui::Button("Save", ImVec2(120, 0))) answer = Answer::Save;
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    if (ImGui::Button("Don't save", ImVec2(120, 0))) answer = Answer::Drop;
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(120, 0))) answer = Answer::Cancel;
    // (Not in its first frame: the key may still be the one that closed a file dialog.)
    if (!ImGui::IsWindowAppearing() && answer == Answer::None) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) answer = Answer::Cancel;
        if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false)) answer = Answer::Save;
    }
    if (work.empty()) answer = Answer::Drop;   // saved in the meantime: there is nothing left to ask
    if (answer != Answer::None) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();

    if (answer == Answer::Save) {
        // One that cannot be saved keeps everything open; its own message says why.
        for (const auto& w : work)
            if (!w.save || !w.save()) answer = Answer::Cancel;
    }
    if (answer == Answer::Cancel) cancel();
    else if (answer != Answer::None) go();
}

}  // namespace schizo::editor
