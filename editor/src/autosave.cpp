#include "autosave.h"

#include "profiler/profiler.h"
#include "save_files.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <system_error>
#include <utility>

namespace schizo::editor {

namespace fs = std::filesystem;

namespace {

// How long after the project is open a crash is still one of opening it: what stands in
// the scene is loaded in the background, and drawn when it is there.
constexpr double kSettled      = 10.0;
constexpr double kSettledLatest = 120.0;
// How often it is looked for changes.
constexpr double kLook = 0.5;
// The part of the time that copies may take: one that takes 70 ms is not made more often
// than every 14 seconds, whatever is chosen.
constexpr double kRest = 200.0;

using schizo::scene::disk_path;
using schizo::scene::path_text;

fs::file_time_type file_time(const std::string& file) {
    std::error_code ec;
    const auto time = file.empty() ? fs::file_time_type::min() : fs::last_write_time(disk_path(file), ec);
    return ec ? fs::file_time_type::min() : time;
}

// From the project's folder, when it is in there: a project that was moved finds it too.
std::string in_project(const std::string& file, const fs::path& project) {
    const fs::path path = disk_path(file);
    if (file.empty() || path.is_relative()) return file;
    std::error_code ec;
    const fs::path inside = fs::relative(path, project, ec);
    return ec || inside.empty() || *inside.begin() == ".." ? path_text(path) : path_text(inside);
}

std::vector<UnsavedWork> to_copy(const Autosave::Unsaved& unsaved) {
    std::vector<UnsavedWork> work = unsaved ? unsaved() : std::vector<UnsavedWork>{};
    std::erase_if(work, [](const UnsavedWork& w) { return !w.copy; });
    return work;
}

}  // namespace

Autosave& autosave() {
    static Autosave one;
    return one;
}

std::string when_text(std::time_t when) {
    const std::time_t now = std::time(nullptr);
    std::tm t{}, today{};
#ifdef _WIN32
    localtime_s(&t, &when);
    localtime_s(&today, &now);
#else
    localtime_r(&when, &t);
    localtime_r(&now, &today);
#endif
    static const char* const months[] = {"January", "February", "March", "April", "May", "June", "July",
                                         "August", "September", "October", "November", "December"};
    char text[64];
    if (t.tm_year == today.tm_year && t.tm_yday == today.tm_yday)
        std::snprintf(text, sizeof text, "today, %02d:%02d", t.tm_hour, t.tm_min);
    else
        std::snprintf(text, sizeof text, "%d %s, %02d:%02d", t.tm_mday, months[std::clamp(t.tm_mon, 0, 11)], t.tm_hour, t.tm_min);
    return text;
}

double Autosave::every() const {
    // GWS_TEST_AUTOSAVE=<seconds>: for a run that nobody watches.
    static const double test = [] {
        const char* e = std::getenv("GWS_TEST_AUTOSAVE");
        return e ? std::atof(e) : 0.0;
    }();
    return test > 0.0 ? test : minutes * 60.0;
}

void Autosave::begin(const fs::path& project) {
    if (!on || (folder_.active() && project == project_)) return;
    end();
    project_    = project;
    open_since_ = -1.0;
    opening_    = folder_.begin(project);
    if (opening_) return;
    problem_ = folder_.why();
    spdlog::warn("[autosave] no copies of what is not saved: {}", problem_);
}

void Autosave::no_copies() {
    folder_.clear();
    copied_.clear();
    changed_at_ = -1.0;
}

Autosave::State Autosave::compare(const std::vector<UnsavedWork>& work) const {
    // Something in the copy was saved since, or closed. Opened again after a crash, it
    // would be older than its file.
    for (const Copied& c : copied_) {
        const bool still = std::any_of(work.begin(), work.end(), [&](const UnsavedWork& w) { return w.kind == c.kind && w.original == c.original; });
        if (!still || file_time(c.original) != c.file) return State::OutOfDate;
    }
    const bool same = std::equal(work.begin(), work.end(), copied_.begin(), copied_.end(), [](const UnsavedWork& w, const Copied& c) {
        return w.kind == c.kind && w.original == c.original && w.version == c.version;
    });
    return same ? State::Same : State::Changed;
}

void Autosave::frame(const Moment& moment, const Unsaved& unsaved) {
    if (!folder_.active()) return;
    now_ = moment.now;
    if (opening_) {
        if (open_since_ < 0.0) open_since_ = now_;
        const double open = now_ - open_since_;
        if (open >= kSettledLatest || (open >= kSettled && !moment.loading)) {
            folder_.opened();
            opening_ = false;
        }
    }
    if (moment.playing || now_ < look_at_) return;
    look_at_ = now_ + kLook;

    const std::vector<UnsavedWork> work = to_copy(unsaved);
    if (work.empty()) {                           // everything is saved
        no_copies();
        delete_left_over(kept_);
        problem_.clear();
        return;
    }
    if (every() <= 0.0) {                         // no copies are wanted
        no_copies();
        return;
    }
    const State is = compare(work);
    if (is == State::Same) {
        changed_at_ = -1.0;
        return;
    }
    if (changed_at_ < 0.0) changed_at_ = now_;
    if (now_ < not_before_ || (is == State::Changed && now_ - changed_at_ < every())) return;
    if (moment.busy) {                            // the first frame in which nobody does
        look_at_ = now_;
        return;
    }
    copy(work);
}

bool Autosave::copy(const std::vector<UnsavedWork>& work) {
    GWS_PROFILE_ZONE("autosave.copy");
    const auto began = std::chrono::steady_clock::now();
    std::vector<CopiedDocument> documents;
    std::vector<Copied>         copied;
    std::string                 why;
    const fs::path              copy = folder_.begin_copy();
    if (copy.empty()) why = folder_.why();
    for (const UnsavedWork& w : work) {
        if (!why.empty()) break;
        const std::string name = w.original.empty() ? "new " + w.kind : path_text(disk_path(w.original).filename());
        const std::string file = std::to_string(documents.size() + 1) + "_" + name;    // two can have the same name
        why = w.copy(path_text(copy / disk_path(file)));
        documents.push_back({w.kind, in_project(w.original, project_), file});
        copied.push_back({w.kind, w.original, w.version, file_time(w.original)});
    }
    if (why.empty() && !folder_.finish_copy(documents)) why = folder_.why();
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();

    if (!why.empty()) {                           // the copy before this one is still there
        if (why != problem_) spdlog::error("[autosave] what is not saved could not be copied: {}", why);
        problem_    = why;
        not_before_ = now_ + std::max(every(), 10.0);
        return false;
    }
    spdlog::info("[autosave] a copy of {} document(s) that are not saved, {:.0f} ms", documents.size(), took * 1000.0);
    problem_.clear();
    copied_     = std::move(copied);
    last_       = std::time(nullptr);
    changed_at_ = -1.0;
    not_before_ = now_ + kRest * took;
    delete_left_over(kept_);                      // what was opened from it is in this one now
    return true;
}

bool Autosave::copy_now(const Unsaved& unsaved) {
    if (!folder_.active() || every() <= 0.0) return folder_.has_copy();
    const std::vector<UnsavedWork> work = to_copy(unsaved);
    if (work.empty()) return false;
    return compare(work) == State::Same || copy(work);
}

void Autosave::before_play(const Unsaved& unsaved) {
    if (!folder_.active()) return;
    if (opening_) folder_.opened();               // a crash from now on is one of the game
    opening_ = false;
    copy_now(unsaved);
}

void Autosave::keep(LeftOver left) {
    delete_left_over(kept_);
    kept_ = std::move(left);
}

void Autosave::end() {
    delete_left_over(kept_);
    folder_.end();
    no_copies();
    project_.clear();
    problem_.clear();
    opening_ = false;
}

bool Autosave::crashed() noexcept {
    const bool there = folder_.has_copy() || !kept_.copy.empty();
    folder_.crashed();
    kept_.held.let_go();
    return there;
}

void Autosave::menu() {
    if (!ImGui::BeginMenu("Autosave")) return;
    for (const int m : {0, 1, 2, 5, 10}) {
        const std::string name = m == 0 ? "Off" : m == 1 ? "Every minute" : "Every " + std::to_string(m) + " minutes";
        if (ImGui::MenuItem(name.c_str(), nullptr, minutes == m)) minutes = m;
    }
    ImGui::Separator();
    if (!problem_.empty())      ImGui::TextColored(ImVec4(0.98f, 0.70f, 0.25f, 1.0f), "No copy: %s", problem_.c_str());
    else if (folder_.has_copy()) ImGui::Text("The last copy: %s", when_text(last_).c_str());
    ImGui::TextDisabled("Copies what is not saved, also before every Play.");
    ImGui::TextDisabled("After a crash, the editor offers the copy at the next start.");
    ImGui::TextDisabled("Your files are only written when you save.");
    ImGui::EndMenu();
}

}  // namespace schizo::editor
