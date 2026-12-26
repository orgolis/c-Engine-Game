#include "assistant_link.h"

#include "assistant_scene.h"
#include "assistant_text.h"
#include "console_panel.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "frame_capture.h"
#include "gws/platform/local_link.h"
#include "gws/platform/user_dirs.h"
#include "open_documents.h"
#include "play_mode.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "undo_commands.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <optional>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace schizo::editor {
namespace {

namespace as = assistant;
using gws::renderer::gpu::VulkanDevice;
using gws::renderer::gpu::VulkanSwapchain;

constexpr double kPersonAnswers = 90.0;    // seconds a request waits for the person's Allow
constexpr double kHandsOff      = 20.0;    // and for the end of what they are dragging or typing
constexpr double kPicture       = 20.0;
constexpr int    kFramesOut     = 3;       // after so many frames the card has made the copy

int this_process() {
#ifdef _WIN32
    return _getpid();
#else
    return static_cast<int>(getpid());
#endif
}

std::string clock_now() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char b[16];
    std::strftime(b, sizeof b, "%H:%M:%S", &tm);
    return b;
}

/// "Viewport", without what stands behind ## in an ImGui name.
std::string title_of(const ImGuiWindow* w) {
    const std::string name = w->Name;
    return name.substr(0, name.find("##"));
}

struct Windows {
    std::string shown, behind, in_use, question;
};
Windows windows_now() {
    Windows out;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    const auto add = [](std::string& list, const std::string& name) { if (!name.empty()) list += (list.empty() ? "" : ", ") + name; };
    for (const ImGuiWindow* w : g.Windows) {
        if ((w->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Tooltip)) && !w->DockIsActive) continue;
        if ((w->Flags & ImGuiWindowFlags_NoTitleBar) && !w->DockIsActive) continue;      // bars and signs
        if (!w->Active || w->IsFallbackWindow || (w->Flags & ImGuiWindowFlags_DockNodeHost)) continue;
        const bool behind = w->DockIsActive && !w->DockTabIsVisible;
        if (w->Flags & ImGuiWindowFlags_Popup) { if (w->Flags & ImGuiWindowFlags_Modal) add(out.question, title_of(w)); continue; }
        add(behind ? out.behind : out.shown, title_of(w));
    }
    if (const ImGuiWindow* n = g.NavWindow) out.in_use = title_of(n->RootWindow ? n->RootWindow : n);
    return out;
}

/// Whether the person is in the middle of something that a step now would cut in two.
bool hands_on(const EditorState& st) {
    // A text field that nobody types in any more is none: the cursor often stays in one.
    static double typed = -10.0;
    const ImGuiContext& g = *ImGui::GetCurrentContext();
    if (g.IO.InputQueueCharacters.Size > 0) typed = ImGui::GetTime();
    const bool text = g.ActiveId != 0 && g.ActiveId == g.InputTextState.ID;
    const bool terminal = g.ActiveIdWindow && std::string(g.ActiveIdWindow->RootWindow->Name).rfind("Terminal", 0) == 0;
    const bool widget = ImGui::IsAnyItemActive() && !terminal && (!text || ImGui::GetTime() - typed < 3.0);
    return widget || ImGui::IsMouseDown(ImGuiMouseButton_Left) || ImGui::IsMouseDown(ImGuiMouseButton_Right) || st.gizmo_dragging ||
           st.river_dragging || st.stack_dragging || st.unsaved_question.open();
}

bool changes_something(const std::string& verb) {
    static const char* const kReads[] = {"state", "log", "events", "find", "show", "picture", "commands", "ground"};
    return std::none_of(std::begin(kReads), std::end(kReads), [&](const char* v) { return verb == v; });
}

}  // namespace

struct AssistantLink::Impl {
    gws::platform::LocalServer server;
    std::filesystem::path      folder;       // pictures, and the notes that say who is there
    std::string                version, note;
    std::function<void()>      wake;
    std::filesystem::path      note_file;

    // The request that waits.
    std::optional<as::Request> request;
    double                     since = 0.0;
    bool                       allowed = false, refused = false;
    // The last thing that was done, for the sign in the corner.
    std::string sign;
    double      sign_until = 0.0;

    // ---- what happens in the editor ----
    std::deque<std::pair<std::uint64_t, std::string>> events;
    std::uint64_t event_count = 0;
    struct Seen {
        const void* scene = nullptr;
        std::string path, undo, redo, status, window, question;
        std::size_t steps = 0;
        uint32_t    selected = 0;
        bool        playing = false, paused = false, unsaved = false;
        double      status_time = 0.0;
        bool        any = false;
    } seen;
    void tell(std::string what) {
        events.emplace_back(++event_count, clock_now() + " " + std::move(what));
        if (events.size() > 500) events.pop_front();
    }
    void watch(EditorState& st);

    // ---- pictures ----
    enum class Picture { None, Wanted, OnItsWay, Writing } picture = Picture::None;
    bool              of_window = false;
    FrameCapture      capture;
    int               frames = 0;
    std::future<bool> written;
    std::string       file;
    int               number = 0;

    void reply(bool ok, const std::string& text) {
        server.answer((ok ? "OK\n" : "NO\n") + text);
        request.reset();
    }
    void announce(const EditorState& st, bool launcher);
    void answer(EditorState& st, Where where, bool loading);
    bool begin_picture(EditorState& st, Where where);
    std::string state(EditorState& st, Where where, bool loading);
};

AssistantLink::AssistantLink() : impl_(std::make_unique<Impl>()) {}
AssistantLink::~AssistantLink() = default;

AssistantLink& assistant_link() {
    static AssistantLink one;
    return one;
}

void AssistantLink::begin(const std::string& version, std::function<void()> wake) {
    Impl& i = *impl_;
    i.version = version;
    i.wake = std::move(wake);
    i.folder = gws::platform::user_dir(gws::platform::UserDir::Cache);
    if (i.folder.empty()) return;
    i.folder /= "assistant";
}

void AssistantLink::end() {
    Impl& i = *impl_;
    if (i.request) i.reply(false, "the editor was closed\n");
    i.server.close();
    if (i.written.valid()) i.written.wait();
    std::error_code ec;
    if (!i.note_file.empty()) std::filesystem::remove(i.note_file, ec);
    i.note_file.clear();
    i.note.clear();
}

/// A small file says that this editor is there and what is open in it: `gws editor` looks for these.
void AssistantLink::Impl::announce(const EditorState& st, bool launcher) {
    std::string now = "pid=" + std::to_string(this_process()) + "\nversion=" + version + "\nproject=" + (launcher ? "" : st.project.name) +
                      "\nscene=" + (launcher || !st.editor_scene ? "" : st.editor_scene->GetSceneFilepath()) + "\n";
    if (now == note) return;
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    note_file = folder / ("editor-" + std::to_string(this_process()) + ".txt");
    std::ofstream(note_file, std::ios::binary | std::ios::trunc) << now;
    note = std::move(now);
}

void AssistantLink::Impl::watch(EditorState& st) {
    Seen now;
    now.any = true;
    const auto scene = st.editor_scene ? st.editor_scene->GetScene() : nullptr;
    now.scene = scene.get();
    if (st.editor_scene) { now.path = st.editor_scene->GetSceneFilepath(); now.unsaved = st.editor_scene->HasUnsavedChanges(); }
    now.selected = st.selected_entity_id;
    now.steps = st.undo_redo_manager.GetUndoCount();
    if (st.undo_redo_manager.CanUndo()) now.undo = st.undo_redo_manager.GetUndoDescription().substr(6);      // without "Undo: "
    if (st.undo_redo_manager.CanRedo()) now.redo = st.undo_redo_manager.GetRedoDescription().substr(6);
    if (const auto* p = st.scene_playback_manager.get()) { now.playing = p->IsPlaying(); now.paused = now.playing && p->IsPaused(); }
    now.status = st.status_message;
    now.status_time = st.status_message_time;
    const Windows w = windows_now();
    now.window = w.in_use;
    now.question = w.question;

    if (seen.any) {
        const std::string scene_name = now.path.empty() ? "a new scene" : now.path;
        if (now.scene != seen.scene || now.path != seen.path) tell("open: " + scene_name);
        else if (seen.unsaved && !now.unsaved) tell("saved: " + scene_name);
        if (now.playing != seen.playing) tell(now.playing ? "Play" : "Stop");
        else if (now.paused != seen.paused) tell(now.paused ? "paused" : "goes on after the pause");
        if (now.steps > seen.steps || (now.steps == seen.steps && now.undo != seen.undo)) tell(seen.redo == now.undo && seen.redo != now.redo ? "redone: " + now.undo : "done: " + now.undo);
        else if (now.steps < seen.steps && now.redo == seen.undo && !now.redo.empty()) tell("undone: " + now.redo);
        if (now.selected != seen.selected) {
            const auto o = now.selected ? FindEntityById(scene, now.selected) : nullptr;
            tell(o ? "selected: " + as::called(*o) : std::string("nothing is selected"));
        }
        if (now.window != seen.window && !now.window.empty()) tell("in use: " + now.window);
        if (now.question != seen.question && !now.question.empty()) tell("the editor asks: " + now.question);
        if (now.status_time != seen.status_time && !now.status.empty()) tell("the editor says: " + now.status);
    } else tell("the editor is open");
    seen = std::move(now);
}

std::string AssistantLink::Impl::state(EditorState& st, Where where, bool loading) {
    std::string out = "editor: GameWorldshaper " + version + ", process " + std::to_string(this_process()) + "\n";
    if (where == Where::Launcher) return out + "no project is open: the editor shows the list of projects\n";
    out += "project: " + st.project.name + " in " + st.project.project_dir + "\n";
    const auto scene = st.editor_scene->GetScene();
    out += "scene: " + (st.editor_scene->GetSceneFilepath().empty() ? "a new one without a file" : st.editor_scene->GetSceneFilepath()) +
           (st.editor_scene->HasUnsavedChanges() ? ", with changes that are not saved" : ", saved") + ", " + std::to_string(scene ? scene->GetEntities().size() : 0) + " objects\n";
    const auto* play = st.scene_playback_manager.get();
    out += std::string("game: ") + (!play || !play->IsPlaying() ? "not running" : play->IsPaused() ? "paused" : "running") + "\n";
    const auto chosen = st.selected_entity_id ? FindEntityById(scene, st.selected_entity_id) : nullptr;
    out += "selected: " + (chosen ? as::called(*chosen) : std::string("nothing")) + "\n";
    const glm::vec3 eye = st.viewport_camera.GetPosition() - st.world_streaming.total_shift(), to = eye + st.viewport_camera.GetForward() * 10.0f;
    char line[256];
    std::snprintf(line, sizeof line, "camera: %.2f,%.2f,%.2f looks at %.2f,%.2f,%.2f\n", eye.x, eye.y, eye.z, to.x, to.y, to.z);
    out += line;
    if (where == Where::Minimised) out += "the editor's window is minimised\n";
    else {
        const Windows w = windows_now();
        out += "windows: " + w.shown + "\n";
        if (!w.behind.empty()) out += "behind other tabs: " + w.behind + "\n";
        if (!w.in_use.empty()) out += "in use: " + w.in_use + "\n";
        if (!w.question.empty()) out += "the editor asks: " + w.question + "\n";
    }
    if (st.undo_redo_manager.CanUndo()) out += "last step: " + st.undo_redo_manager.GetUndoDescription().substr(6) + "\n";
    if (st.undo_redo_manager.CanRedo()) out += "can be redone: " + st.undo_redo_manager.GetRedoDescription().substr(6) + "\n";
    if (!st.status_message.empty() && ImGui::GetTime() - st.status_message_time < 60.0) out += "status line: " + st.status_message + "\n";
    std::snprintf(line, sizeof line, "speed: %.1f ms a frame%s\n", 1000.0 / std::max(1.0, static_cast<double>(ImGui::GetIO().Framerate)), loading ? ", and it is still loading" : "");
    out += line;
    std::uint64_t now = 0;
    const auto wrong = log_lines(0, 3, 5000, now);
    out += "log: " + std::to_string(wrong.size()) + " warnings and errors (`log warnings`)\n";
    return out + "events: " + std::to_string(event_count) + " so far (`events`)\n";
}

bool AssistantLink::Impl::begin_picture(EditorState& st, Where where) {
    of_window = !request->words.empty() && request->words.front() == "window";
    if (!request->words.empty() && !of_window) { reply(false, "`picture` is the 3D view, `picture window` the whole editor\n"); return false; }
    if (where == Where::Minimised) { reply(false, "the editor's window is minimised: there is no picture\n"); return false; }
    if (!of_window && (where == Where::Launcher || !st.viewport_drawn)) { reply(false, "the Viewport is closed or behind another tab: `picture window` shows what is there\n"); return false; }
    picture = Picture::Wanted;
    return true;
}

void AssistantLink::record_view(VulkanDevice& device, VkImage image, uint32_t w, uint32_t h, VkCommandBuffer cmd) {
    Impl& i = *impl_;
    if (i.picture == Impl::Picture::Wanted && !i.of_window && record_picture_capture(device, image, w, h, cmd, i.capture)) {
        i.picture = Impl::Picture::OnItsWay;
        i.frames = 0;
    }
}

void AssistantLink::record_window(VulkanDevice& device, VulkanSwapchain* swapchain, uint32_t image_index, VkCommandBuffer cmd) {
    Impl& i = *impl_;
    if (i.picture == Impl::Picture::Wanted && i.of_window && record_swapchain_capture(device, swapchain, image_index, cmd, i.capture)) {
        i.picture = Impl::Picture::OnItsWay;
        i.frames = 0;
    } else if (i.picture == Impl::Picture::OnItsWay && ++i.frames >= kFramesOut) {
        // The card is done with that frame. The file is written beside the frames.
        std::error_code ec;
        std::filesystem::create_directories(i.folder, ec);
        i.file = (i.folder / ("picture-" + std::to_string(this_process()) + "-" + std::to_string(i.number++ % 20) + ".png")).string();
        CapturedPicture p = take_capture(device, i.capture);
        i.written = std::async(std::launch::async, [p = std::move(p), file = i.file] { return write_png(p, file); });
        i.picture = Impl::Picture::Writing;
    }
}

void AssistantLink::Impl::answer(EditorState& st, Where where, bool loading) {
    const as::Request r = *request;
    const auto done = [&](std::string what) {
        sign = std::move(what);
        sign_until = ImGui::GetTime() + 4.0;
    };
    bool ok = true;

    if (r.verb == "state") return reply(true, state(st, where, loading));
    if (r.verb == "log") {
        float n = 40.0f;
        int   level = 2;
        for (const auto& w : r.words) {
            if (w == "warnings") level = 3;
            else if (w == "errors") level = 4;
            else if (!as::numbers(w, 1, &n) || n < 1.0f || n > 5000.0f) return reply(false, "`log 40`, `log warnings`, `log errors 100`\n");
        }
        std::uint64_t now = 0;
        std::string   out;
        for (const auto& l : log_lines(0, level, static_cast<std::size_t>(n), now)) out += l + "\n";
        return reply(true, out.empty() ? "nothing\n" : out);
    }
    if (r.verb == "events") {
        const std::uint64_t from = r.words.empty() ? 0 : std::strtoull(r.words.front().c_str(), nullptr, 10);
        std::string out;
        for (const auto& [n, what] : events) if (n > from) out += std::to_string(n) + " " + what + "\n";
        return reply(true, out.empty() ? "nothing since " + std::to_string(event_count) + "\n" : out);
    }
    if (where == Where::Launcher) return reply(false, "no project is open: the editor shows the list of projects\n");

    const auto scene = st.editor_scene->GetScene();
    auto&      undo  = st.undo_redo_manager;
    const bool playing = st.scene_playback_manager && st.scene_playback_manager->IsPlaying();
    if (r.verb == "find") { const std::string out = as::find_objects(st, r.words, ok); return reply(ok, out); }
    if (r.verb == "show") {
        if (r.rest == "scene") return reply(true, as::show_scene(st));
        const bool all = r.words.size() > 1 && r.words.back() == "all";
        std::string why, who = all ? as::trimmed(r.rest.substr(0, r.rest.rfind("all"))) : r.rest;
        const auto o = who.empty() && st.selected_entity_id ? FindEntityById(scene, st.selected_entity_id) : as::object_called(st, who, why);
        return o ? reply(true, as::show_object(st, *o, all)) : reply(false, why + "\n");
    }
    if (r.verb == "ground") {
        float at[2];
        if (!as::numbers(r.rest, 2, at)) return reply(false, "`ground x,z` says how high the ground is there\n");
        char b[48];
        std::snprintf(b, sizeof b, "%.3f\n", static_cast<double>(as::ground_at(st, at[0], at[1])));
        return reply(true, b);
    }
    if (r.verb == "commands") {
        std::string out;
        for (const auto& c : st.commands.all()) if (c.category != "File" && c.category != "Edit") out += c.title + "  (" + c.category + ")\n";
        return reply(true, out);
    }
    if (r.verb == "do") {
        std::string out = as::change_scene(st, r.body, ok);
        if (ok) {
            const std::string step = undo.CanUndo() ? undo.GetUndoDescription().substr(6) : std::string();
            done(step.rfind(as::kStep, 0) == 0 ? step.substr(4) : "looked at the scene");
            spdlog::info("[assistant] {}", step);
            if (out.size() > 60000) out = out.substr(0, 60000) + "...\n";
        }
        return reply(ok, out);
    }
    if (r.verb == "undo" || r.verb == "redo") {
        const bool back = r.verb == "undo";
        if (back ? !undo.CanUndo() : !undo.CanRedo()) return reply(false, "there is nothing to " + r.verb + "\n");
        const std::string step = (back ? undo.GetUndoDescription() : undo.GetRedoDescription()).substr(6);
        if (step.rfind(as::kStep, 0) != 0) return reply(false, "the last step is the person's own: " + step + "\n");
        back ? undo.Undo() : undo.Redo();
        done((back ? "Undo " : "Redo ") + step.substr(4));
        return reply(true, (back ? "undone: " : "redone: ") + step + "\n");
    }
    if (r.verb == "select") {
        std::string why;
        const auto o = r.rest == "none" ? nullptr : as::object_called(st, r.rest, why);
        if (!o && r.rest != "none") return reply(false, why + "\n");
        st.selected_entity_id = o ? o->GetId() : 0;
        done(o ? "Select " + o->GetName() : "Select nothing");
        return reply(true, o ? "selected: " + as::called(*o) + "\n" : "nothing is selected\n");
    }
    if (r.verb == "look") {
        if (playing) return reply(false, "the game is running and has the camera\n");
        const glm::vec3 shift = st.world_streaming.total_shift();
        float v[6];
        if (as::numbers(r.rest, 6, v)) {
            st.viewport_camera.LookAt(glm::vec3(v[0], v[1], v[2]) + shift, glm::vec3(v[3], v[4], v[5]) + shift);
        } else {
            std::string why, who = r.rest;
            float metres = 10.0f;
            if (r.words.size() > 1 && r.words.back().rfind("from=", 0) == 0) {
                if (!as::numbers(r.words.back().substr(5), 1, &metres) || metres <= 0.0f) return reply(false, "from= takes metres\n");
                who = as::trimmed(r.rest.substr(0, r.rest.rfind("from=")));
            }
            const auto o = as::object_called(st, who, why);
            if (!o) return reply(false, why + "\n`look x,y,z,tx,ty,tz` or `look #12 from=10`\n");
            const glm::vec3 to = o->GetTransform()->GetWorldPosition();
            st.viewport_camera.LookAt(to + glm::normalize(glm::vec3(0.6f, 0.45f, 0.8f)) * metres, to);
        }
        done("Look around");
        return reply(true, "the camera is there with the next frame\n");
    }
    if (r.verb == "play") {
        if (playing) { st.scene_playback_manager->SetPaused(false); return reply(true, "the game is running\n"); }
        BeginPlayMode(st, scene);
        done("Play");
        return reply(true, "Play begins\n");
    }
    if (r.verb == "stop") {
        if (!playing) return reply(false, "the game is not running\n");
        EndPlayMode(st, scene);
        done("Stop");
        return reply(true, "the scene is what it was before Play\n");
    }
    if (r.verb == "pause") {
        if (!playing) return reply(false, "the game is not running\n");
        st.scene_playback_manager->SetPaused(true);
        done("Pause");
        return reply(true, "paused; `play` goes on\n");
    }
    if (r.verb == "save") {
        const std::string path = st.editor_scene->GetSceneFilepath();
        if (path.empty()) return reply(false, "the scene has no file yet: the person has to give it a name (Ctrl+S)\n");
        if (!SaveSceneTo(st, path)) return reply(false, (playing ? st.status_message : st.editor_scene->SaveError()) + "\n");
        done("Save");
        return reply(true, "saved: " + path + "\n");
    }
    if (r.verb == "open") {
        if (r.rest.empty()) return reply(false, "`open scenes/north.scene`\n");
        if (playing) return reply(false, "the game is running: `stop` first\n");
        if (!UnsavedOf(st, false).empty()) return reply(false, "the open scene has changes that are not saved: `save`, or the person decides\n");
        if (!OpenSceneFile(st, r.rest)) return reply(false, "it was not opened: " + st.editor_scene->LoadError() + "\n");
        done("Open " + r.rest);
        return reply(true, "open: " + r.rest + "\n");
    }
    if (r.verb == "run") {
        const auto& all = st.commands.all();
        const auto  c = std::find_if(all.begin(), all.end(), [&](const Command& x) { return x.title == r.rest && x.category != "File" && x.category != "Edit"; });
        if (c == all.end()) return reply(false, "there is no such command: `commands` lists them\n");
        st.commands.run_by_title(r.rest);
        done(r.rest);
        return reply(true, "done: " + r.rest + "\n");
    }
    reply(false, "there is no `" + r.verb + "`. `gws editor help` lists all there is\n");
}

void AssistantLink::frame(EditorState& st, Where where, bool loading) {
    Impl& i = *impl_;
    if (i.version.empty() || i.folder.empty()) return;
    if (access == Access::Never) {
        if (i.server.is_open()) end();
        return;
    }
    if (!i.server.is_open()) {
        if (!i.server.open("editor-" + std::to_string(this_process()), i.wake)) {
            spdlog::warn("[assistant] cannot listen; View > AI assistant does nothing in this editor");
            i.version.clear();
            return;
        }
    }
    i.announce(st, where == Where::Launcher);
    if (where == Where::Editor) i.watch(st);

    const double now = ImGui::GetTime();
    if (!i.request) {
        if (auto text = i.server.take()) {
            i.request = as::request_of(*text);
            i.since = now;
        }
    }
    if (i.request) {
        GWS_PROFILE_ZONE("assistant.request");
        const double waited = now - i.since;
        if (i.refused && access != Access::Always) {
            i.reply(false, "the person said no. They can change that under View > AI assistant\n");
        } else if (access != Access::Always && !i.allowed) {
            if (where == Where::Minimised) i.reply(false, "the editor's window is minimised, and the person has not allowed this yet\n");
            else if (waited > kPersonAnswers) i.reply(false, "the person has not answered yet: the editor asks them whether this is allowed\n");
        } else if (i.picture != Impl::Picture::None) {
            if (i.picture == Impl::Picture::Writing && i.written.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                i.picture = Impl::Picture::None;
                i.written.get() ? i.reply(true, i.file + "\n") : i.reply(false, "the picture could not be written to " + i.file + "\n");
            } else if (i.picture == Impl::Picture::Wanted && waited > kPicture) {
                i.picture = Impl::Picture::None;
                i.reply(false, "no picture was drawn\n");
            }
        } else if (i.request->verb == "picture") {
            i.begin_picture(st, where);
        } else if (where == Where::Editor && changes_something(i.request->verb) && hands_on(st)) {
            if (waited > kHandsOff) i.reply(false, "busy: the person is dragging or typing something, or the editor asks them something\n");
        } else {
            i.answer(st, where, loading);
        }
    }
    if (where == Where::Minimised) return;

    // The first request of this editor asks the person.
    if (i.request && access == Access::Ask && !i.allowed && !i.refused) {
        const ImVec2 middle = ImGui::GetMainViewport()->GetCenter();
        ImGui::SetNextWindowPos(middle, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::Begin("AI assistant", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextUnformatted("A program on this computer wants to work in this editor: an AI assistant.\n"
                               "It would see what is open, get pictures of the window and change the open scene.\n"
                               "Each change is a step that Ctrl+Z takes back.");
        ImGui::Spacing();
        if (ImGui::Button("Allow")) i.allowed = true;
        ImGui::SetItemTooltip("Until this editor is closed.");
        ImGui::SameLine();
        if (ImGui::Button("Always allow")) access = Access::Always;
        ImGui::SetItemTooltip("Also the next time. View > AI assistant changes it.");
        ImGui::SameLine();
        if (ImGui::Button("No")) i.refused = true;
        ImGui::End();
    }

    // A sign in the corner while it works here.
    if (now < i.sign_until) {
        const ImGuiViewport* v = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(ImVec2(v->WorkPos.x + v->WorkSize.x * 0.5f, v->WorkPos.y + v->WorkSize.y - 12.0f), ImGuiCond_Always, ImVec2(0.5f, 1.0f));
        ImGui::SetNextWindowBgAlpha(0.85f);
        ImGui::Begin("##assistant_sign", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextColored(ImVec4(0.55f, 0.85f, 1.0f, 1.0f), "AI assistant:");
        ImGui::SameLine();
        ImGui::TextUnformatted(i.sign.c_str());
        ImGui::End();
    }
}

void AssistantLink::menu() {
    if (!ImGui::BeginMenu("AI assistant")) return;
    const auto entry = [&](const char* name, Access a, const char* tip) {
        if (ImGui::MenuItem(name, nullptr, access == a)) {
            access = a;
            impl_->refused = false;
            impl_->allowed = false;
        }
        ImGui::SetItemTooltip("%s", tip);
    };
    entry("Ask first", Access::Ask, "The first request of each start of the editor asks you.");
    entry("Always allow", Access::Always, "An AI assistant on this computer, run by you, may see this editor and change the open scene.\nEach change is a step that Ctrl+Z takes back.");
    entry("Never", Access::Never, "The editor does not listen at all.");
    ImGui::EndMenu();
}

}  // namespace schizo::editor
