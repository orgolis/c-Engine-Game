#include "play_record.h"

#include "asset_path_util.h"
#include "ecs_bridge.h"
#include "editor_scene.h"
#include "editor_state.h"
#include "entity.h"
#include "must_repeat.h"
#include "play_input.h"
#include "play_mode.h"
#include "play_save.h"
#include "play_settings.h"
#include "playtest/chance.h"
#include "playtest/play_tape.h"
#include "profiler/profiler.h"
#include "scene.h"
#include "scene_playback_manager.h"
#include "world_sum.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <optional>
#include <random>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace schizo::editor {
namespace fs = std::filesystem;
using playtest::Chance;
using playtest::TapeHead;

namespace {


std::string read_all(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream all;
    if (in) all << in.rdbuf();
    return all.str();
}

bool write_all(const fs::path& file, const std::string& text) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(out);
}

// A float as text that gives the same float again.
std::string exact(float v) { char b[40]; std::snprintf(b, sizeof b, "%a", static_cast<double>(v)); return b; }
float from_exact(const TapeHead& h, const char* name, float otherwise) {
    const auto it = h.settings.find(name);
    return it == h.settings.end() ? otherwise : std::strtof(it->second.c_str(), nullptr);
}
std::string text_of(const TapeHead& h, const char* name) {
    const auto it = h.texts.find(name);
    return it == h.texts.end() ? std::string() : it->second;
}

/// What the rules of the game are read from: whoever has changed it gets another game.
std::map<std::string, std::uint64_t> sums_of_rules(const fs::path& project) {
    std::map<std::string, std::uint64_t> all;
    for (const char* folder : {"assets/gameplay", "assets/scripts"}) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(project / folder, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec) || it->path().filename().string().rfind('.', 0) == 0) continue;
            if (const auto kind = it->path().extension(); kind == ".dll" || kind == ".so" || kind == ".pyc") continue;
            playtest::Sum s;
            s.add(read_all(it->path()));
            all[fs::relative(it->path(), project, ec).generic_string()] = s.value();
        }
    }
    return all;
}

/// Runs of the engine's own tests have to come out the same with no recording either.
bool has_to_repeat() { return std::getenv("GWS_FIXED_DT") != nullptr || std::getenv("GWS_TEST_REPLAY") != nullptr; }

double seconds_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    playtest::TapeReader tape(in);
    TapeHead head;
    std::string error;
    double all = 0.0;
    if (tape.head(head, error)) for (playtest::TapeFrame f; tape.frame(f);) all += static_cast<double>(f.dt);
    return all;
}

fs::path saves_folder() { return fs::path(play_save_path("x")).parent_path(); }

/// The scene as it stands, saved or not: its text, and the one of its gameplay.
bool write_scene(EditorState& st, const fs::path& folder, TapeHead& head) {
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = folder / "scene.scene";
    if (!st.editor_scene->SaveCopy(file.string())) return false;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        head.texts["scene/" + it->path().filename().string()] = read_all(it->path());
    }
    return head.texts.count("scene/scene.scene") != 0;
}

/// The numbers of a scene's objects, in its order. Enemies choose their ways by them.
std::vector<std::uint32_t> numbers_of(const scene::Scene& scene) {
    std::vector<std::uint32_t> out;
    out.reserve(scene.GetEntities().size());
    for (const auto& o : scene.GetEntities()) if (o) out.push_back(o->GetId());
    return out;
}

/// "4-9,12": written short, most are in a row.
std::string numbers_text(const std::vector<std::uint32_t>& ids) {
    std::string out;
    for (std::size_t i = 0; i < ids.size();) {
        std::size_t j = i;
        while (j + 1 < ids.size() && ids[j + 1] == ids[j] + 1) ++j;
        out += (out.empty() ? "" : ",") + std::to_string(ids[i]) + (j > i ? "-" + std::to_string(ids[j]) : std::string());
        i = j + 1;
    }
    return out;
}

/// Those a recording was made with. Before v0.9.72 it only said which one came next; the scene's own
/// stood right before it, unless it had been edited.
std::vector<std::uint32_t> numbers_in(const TapeHead& h) {
    std::vector<std::uint32_t> out;
    if (const auto it = h.settings.find("objects"); it != h.settings.end()) {
        std::istringstream all(it->second);
        for (std::string part; std::getline(all, part, ',');) {
            char* end = nullptr;
            const unsigned long from = std::strtoul(part.c_str(), &end, 10), to = *end == '-' ? std::strtoul(end + 1, nullptr, 10) : from;
            for (unsigned long id = from; id <= to && out.size() < (1u << 24); ++id) out.push_back(static_cast<std::uint32_t>(id));
        }
        return out;
    }
    const auto next = h.settings.find("next_object");
    const auto scene = h.texts.find("scene/scene.scene");
    if (next == h.settings.end() || scene == h.texts.end()) return out;
    std::uint32_t count = 0;
    for (std::size_t at = scene->second.find("\n[ENTITY_"); at != std::string::npos; at = scene->second.find("\n[ENTITY_", at + 1)) ++count;
    const auto after = static_cast<std::uint32_t>(std::strtoul(next->second.c_str(), nullptr, 10));
    for (std::uint32_t i = count; i > 0 && after > count; --i) out.push_back(after - i);
    return out;
}

}  // namespace

float& world_clock() { static float seconds = 0.0f; return seconds; }

struct PlayRecord::Run {
    bool          replay = false;
    fs::path      file, folder;           // `folder`: what this run has for itself, gone at its end
    TapeHead      head;
    // What a replay puts aside, and brings back:
    std::optional<input::ActionMap> map;
    std::string   player_name;
    float         fov = 0.0f;
    float text_size = 1.0f;
    std::string   warning;
    double        length = 0.0, goal = 0.0;
    std::uint32_t next_object = 0;        // the number the next object would have had without it
    bool          taken_over = false;
    std::thread::id thread = std::this_thread::get_id();
};

PlayRecord& play_record() { static PlayRecord r; return r; }
PlayRecord::PlayRecord() = default;
PlayRecord::~PlayRecord() = default;

bool PlayRecord::replays() const { return run_ && run_->replay && !run_->taken_over; }
bool PlayRecord::records() const { return run_ && !run_->replay; }
bool PlayRecord::on_the_way() const { return replays() && play_input().so_far().seconds < run_->goal; }
double PlayRecord::length() const { return run_ ? run_->length : 0.0; }

void PlayRecord::go_to(EditorState& st, double second) {
    if (!replays()) return;
    second = std::clamp(second, 0.0, run_->length);
    if (second >= play_input().so_far().seconds) { run_->goal = second; return; }
    const fs::path file = run_->file;
    std::string error;
    next_goal_ = second;
    if (!replay(st, file, error)) { next_goal_ = 0.0; result_ = "Not played back: " + error; st.set_status(result_); }
}

void PlayRecord::take_over() {
    if (!replays()) return;
    run_->taken_over = true;
    play_settings().map = *run_->map;      // with their own keys
    play_input().stop();
    repeat_exactly(has_to_repeat());
}

std::string PlayRecord::dying() noexcept {
    if (!records() || run_->thread != std::this_thread::get_id()) return {};
    try {
        play_input().dying();
        return utf8_text(run_->file);
    } catch (...) { return {}; }
}

fs::path PlayRecord::folder(const EditorState& st) { return PlaySettings::user_game_dir(st.project.name) / "recordings"; }

void PlayRecord::record_next(fs::path file) { next_file_ = std::move(file); }

bool PlayRecord::replay(EditorState& st, const fs::path& file, std::string& error) {
    if (st.online_game.networked()) { error = "not while you play online"; return false; }
    std::ifstream in(file, std::ios::binary);
    if (!in) { error = "cannot open " + utf8_text(file); return false; }
    TapeHead head;
    if (!playtest::TapeReader(in).head(head, error)) return false;
    if (!head.texts.count("scene/scene.scene")) { error = "the recording has no scene in it"; return false; }
    if (st.scene_playback_manager->IsPlaying()) EndPlayMode(st, st.editor_scene->GetScene());
    next_replay_ = file;
    BeginPlayMode(st, st.editor_scene->GetScene());      // (asks; it begins with the next frame)
    return true;
}

bool PlayRecord::begins_later(EditorState& st) {
    if (at_top_ || (next_replay_.empty() && next_file_.empty() && !every_play) || st.online_game.networked()) return false;
    asked_ = 2;
    return true;
}

std::shared_ptr<scene::Scene> PlayRecord::begin(EditorState& st, const std::shared_ptr<scene::Scene>& scene) {
    GWS_PROFILE_ZONE("play.record_begin");
    const fs::path from = std::exchange(next_replay_, {});
    const double goal = std::exchange(next_goal_, 0.0);
    fs::path to = std::exchange(next_file_, {});
    if (from.empty() && to.empty() && !every_play) return scene;
    if (st.online_game.networked()) {
        spdlog::info("[replay] not recorded: others play along, and what they do is not on this computer");
        return scene;
    }
    auto run = std::make_unique<Run>();
    auto& settings = play_settings();
    std::error_code ec;
    run->folder = fs::temp_directory_path(ec) / ("gws_recording_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    run->replay = !from.empty();
    run->next_object = scene::Entity::NextId();
    std::shared_ptr<scene::Scene> played = scene;
    std::string error;

    if (!run->replay) {
        TapeHead& h = run->head;
        h.engine = GWS_ENGINE_VERSION;
        h.scene = st.editor_scene->GetSceneFilepath();
        h.seed = (static_cast<std::uint64_t>(std::random_device{}()) << 32) | std::random_device{}();
        h.settings = {{"world_clock", exact(world_clock())}, {"mouse_sensitivity", exact(settings.map.mouse_sensitivity)},
                      {"pad_sensitivity", exact(settings.map.pad_sensitivity)}, {"fov", exact(settings.fov)}, {"text_size", exact(settings.text_size)},
                      {"player_name", settings.player_name}, {"next_object", std::to_string(scene::Entity::NextId())}};
        h.settings["objects"] = numbers_text(numbers_of(*scene));
        h.texts["controls"] = settings.map.text();
        h.files = sums_of_rules(st.project.project_dir);
        for (const auto& [folder, name] : {std::pair<fs::path, const char*>{saves_folder(), "saves/"}, {PlaySettings::user_game_dir(st.project.name), "player/"}})
            for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
                if (it->is_regular_file(ec) && it->file_size(ec) < (16u << 20)) h.texts[name + utf8_text(it->path().filename())] = read_all(it->path());
        ec.clear();
        if (to.empty()) {
            char when[40];
            const std::time_t t = std::time(nullptr);
            std::strftime(when, sizeof when, "%Y-%m-%d %H-%M-%S", std::localtime(&t));
            to = folder(st) / (std::string(when) + " " + utf8_text(utf8_path(h.scene).stem()) + ".play");
        }
        run->file = to;
        if (!write_scene(st, run->folder / "scene", h)) error = "the scene could not be written down";
        fs::remove_all(run->folder / "scene", ec);
        if (error.empty()) play_input().record(to, h, error);
    } else {
        run->file = from;
        run->length = seconds_of(from);
        run->goal = goal;
        std::ifstream in(from, std::ios::binary);
        if (playtest::TapeReader(in).head(run->head, error)) {
            const TapeHead& h = run->head;
            // The scene as it stood. The open one waits in play_origin, as when the game goes to another scene.
            TapeHead now;
            const auto numbers = numbers_in(h);
            const bool same = st.editor_scene->GetSceneFilepath() == h.scene && (numbers.empty() || numbers_of(*scene) == numbers) && write_scene(st, run->folder / "now", now) &&
                              std::all_of(h.texts.begin(), h.texts.end(), [&](const auto& t) {
                                  return t.first.rfind("scene/", 0) != 0 || (now.texts.count(t.first) && now.texts.at(t.first) == t.second);
                              });
            fs::remove_all(run->folder / "now", ec);
            if (!same) {
                for (const auto& [name, text] : h.texts) if (name.rfind("scene/", 0) == 0) write_all(run->folder / utf8_path(name), text);
                st.play_origin.emplace(std::move(*st.editor_scene));
                st.editor_scene->SetEcsBridge(st.ecs_bridge);
                scene::Entity::PlanIds(numbers);
                const bool loaded = st.editor_scene->LoadScene((run->folder / "scene" / "scene.scene").string());
                scene::Entity::PlanIds({});
                if (loaded) {
                    played = st.editor_scene->GetScene();
                    st.scene_navmesh = schizo::ai::NavMesh{};
                    st.play_scene_changed = true;
                } else {
                    error = "its scene cannot be opened: " + st.editor_scene->LoadError();
                    *st.editor_scene = std::move(*st.play_origin);
                    st.play_origin.reset();
                }
            }
            for (const auto& [name, text] : h.texts)
                if (name.rfind("saves/", 0) == 0 || name.rfind("player/", 0) == 0) write_all(run->folder / utf8_path(name), text);
            if (h.engine != GWS_ENGINE_VERSION) run->warning = "It was made with version " + h.engine + ". ";
            const auto rules = sums_of_rules(st.project.project_dir);
            std::string changed;
            std::size_t n = 0;
            for (const auto& [file, sum] : h.files) if (const auto it = rules.find(file); it == rules.end() || it->second != sum) { if (n++ < 3) changed += (changed.empty() ? "" : ", ") + file; }
            for (const auto& [file, sum] : rules) if (!h.files.count(file)) { if (n++ < 3) changed += (changed.empty() ? "" : ", ") + file; }
            if (n) run->warning += "Since then " + changed + (n > 3 ? " and " + std::to_string(n - 3) + " more have" : n > 1 ? " have" : " has") + " changed. ";
            if (error.empty()) play_input().replay(from, error);
        }
    }
    if (!error.empty()) {
        spdlog::warn("[replay] {}: {}", run->replay ? "not played back" : "not recorded", error);
        st.set_status((run->replay ? "Not played back: " : "Not recorded: ") + error);
        fs::remove_all(run->folder, ec);
        return played;
    }

    const TapeHead& h = run->head;
    if (run->replay) {
        run->map = settings.map;
        run->player_name = settings.player_name;
        run->fov = settings.fov;
        run->text_size = settings.text_size;
        settings.map.reset();
        settings.map.read(text_of(h, "controls"));
        settings.map.mouse_sensitivity = from_exact(h, "mouse_sensitivity", settings.map.mouse_sensitivity);
        settings.map.pad_sensitivity = from_exact(h, "pad_sensitivity", settings.map.pad_sensitivity);
        settings.fov = from_exact(h, "fov", settings.fov);
        settings.text_size = from_exact(h, "text_size", 1.0f);
        if (const auto it = h.settings.find("player_name"); it != h.settings.end()) settings.player_name = it->second;
        PlaySettings::aside() = (run->folder / "player").string();
        play_save_aside() = (run->folder / "saves").string();
        if (const auto it = h.settings.find("next_object"); it != h.settings.end())
            scene::Entity::SetNextId(static_cast<std::uint32_t>(std::strtoul(it->second.c_str(), nullptr, 10)));
        world_clock() = from_exact(h, "world_clock", 0.0f);
        result_.clear();
        came_ = Came::Nothing;
        if (!run->warning.empty()) spdlog::warn("[replay] {}", run->warning);
    }
    if (st.ecs_bridge) st.ecs_bridge->number_anew(played);
    Chance::begin(h.seed);
    repeat_exactly(true);
    spdlog::info("[replay] {} {}", run->replay ? "playing back" : "recording to", utf8_text(run->file));
    run_ = std::move(run);
    return played;
}

void PlayRecord::end(EditorState& st) {
    if (!run_) return;
    const std::unique_ptr<Run> run = std::move(run_);
    play_input().stop();
    Chance::end();
    repeat_exactly(has_to_repeat());
    const auto& r = play_input().so_far();
    char text[256];
    std::error_code ec;
    if (run->replay) {
        auto& settings = play_settings();
        settings.map = *run->map;
        settings.player_name = run->player_name;
        settings.fov = run->fov;
        settings.text_size = run->text_size;
        settings.states.clear();
        PlaySettings::aside().clear();
        play_save_aside().clear();
        scene::Entity::SetNextId(std::max(run->next_object, scene::Entity::NextId()));      // no number twice in the scene that is edited
        if (run->taken_over) {
            std::snprintf(text, sizeof text, "You played on from %.0f s. Nothing of it was kept.", r.seconds);
        } else if (r.first_other) {
            came_ = Came::Other;
            std::snprintf(text, sizeof text, "Another game than in the recording from %.0f s on: %s differ.", r.first_other_at, r.what.c_str());
        } else if (r.whole) {
            came_ = Came::Same;
            std::snprintf(text, sizeof text, "The same game to the end: %.0f s, compared %zu times.", r.seconds, r.sums);
        } else {
            came_ = Came::Broken;
            std::snprintf(text, sizeof text, "Stopped after %.0f s, the same up to there.", r.seconds);
        }
        result_ = run->warning + text;
        spdlog::info("[replay] {}", result_);
        st.set_status(result_);
    } else {
        spdlog::info("[replay] recorded {:.1f} s ({} frames, {} KB): {}", r.seconds, r.frames, fs::file_size(run->file, ec) / 1024, utf8_text(run->file));
        // Only the newest are kept. Never one that somebody has put there under a name of their own.
        if (run->file.parent_path() == folder(st)) {
            std::vector<fs::path> mine;
            for (fs::directory_iterator it(folder(st), ec), end; !ec && it != end; it.increment(ec))
                if (const std::string n = utf8_text(it->path().filename()); it->path().extension() == ".play" && n.size() > 20 && n[4] == '-' && n[7] == '-' && n[10] == ' ' && n[13] == '-') mine.push_back(it->path());
            std::sort(mine.begin(), mine.end());
            std::uintmax_t bytes = 0;
            for (std::size_t n = mine.size(); n-- > 0;) {
                bytes += fs::file_size(mine[n], ec);
                if (n + kKept < mine.size() || (bytes > kMostBytes && n + 1 < mine.size())) fs::remove(mine[n], ec);
            }
        }
    }
    fs::remove_all(run->folder, ec);
    rows_read_ = false;
}

void PlayRecord::begin_frame(EditorState& st, float& dt) {
    if (asked_ > 0 && --asked_ == 0 && !st.scene_playback_manager->IsPlaying()) {
        at_top_ = true;
        BeginPlayMode(st, st.editor_scene->GetScene());
        at_top_ = false;
    }
    if (!run_) return;
    auto& pm = *st.scene_playback_manager;
    // While the editor holds the game still, nothing happens in it that could be written down.
    if (!pm.IsPlaying() || pm.IsPaused() || st.game_pause_open) return;
    if (records() && st.online_game.networked()) {
        spdlog::info("[replay] the recording ends here: others play along now");
        play_input().stop();
        return;
    }
    if (!play_input().begin_frame(dt) && replays()) EndPlayMode(st, st.editor_scene->GetScene());
}

void PlayRecord::end_frame(EditorState& st) {
    if (!run_) return;
    const auto scene = st.editor_scene->GetScene();
    play_input().end_frame([&] { return scene && st.ecs_bridge ? sum_of_world(*scene, *st.ecs_bridge) : playtest::TapeSum{}; });
}

void PlayRecord::read_rows(const EditorState& st) {
    rows_read_ = true;
    rows_.clear();
    std::error_code ec;
    for (fs::directory_iterator it(folder(st), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".play") continue;
        const std::string name = utf8_text(it->path().stem());
        Row row;
        row.file = it->path();
        const bool dated = name.size() > 20 && name[4] == '-' && name[10] == ' ';
        row.when = dated ? name.substr(0, 13) + ":" + name.substr(14, 2) : std::string();
        row.scene = dated ? name.substr(20) : name;
        const auto bytes = it->file_size(ec);
        row.size = bytes < 1024 * 1024 ? std::to_string(bytes / 1024 + 1) + " KB" : std::to_string(bytes / (1024 * 1024)) + " MB";
        rows_.push_back(std::move(row));
    }
    std::sort(rows_.begin(), rows_.end(), [](const Row& a, const Row& b) { return b.file < a.file; });
}

/// Where it stands in the recording. Click the line to go there.
void PlayRecord::time_line(EditorState& st) {
    const auto clock = [](double s) {
        char b[24];
        std::snprintf(b, sizeof b, "%d:%02d", static_cast<int>(s) / 60, static_cast<int>(s) % 60);
        return std::string(b);
    };
    const double at = play_input().so_far().seconds, all = std::max(run_->length, 0.001);
    const double other = play_input().so_far().first_other ? play_input().so_far().first_other_at : all;
    const ImVec2 size(std::max(ImGui::GetContentRegionAvail().x, 50.0f), ImGui::GetFrameHeight());
    const ImVec2 a = ImGui::GetCursorScreenPos(), b(a.x + size.x, a.y + size.y);
    const auto   x = [&](double s) { return a.x + size.x * static_cast<float>(std::clamp(s / all, 0.0, 1.0)); };
    ImGui::InvisibleButton("##time", size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const float round = ImGui::GetStyle().FrameRounding;
    dl->AddRectFilled(a, b, ImGui::GetColorU32(ImGuiCol_FrameBg), round);
    dl->AddRectFilled(a, ImVec2(x(at), b.y), ImGui::GetColorU32(ImGuiCol_PlotHistogram), round);
    if (other < all) dl->AddRectFilled(ImVec2(x(other), b.y - 3.0f), b, IM_COL32(255, 153, 51, 255));
    if (on_the_way()) dl->AddLine(ImVec2(x(run_->goal), a.y), ImVec2(x(run_->goal), b.y), ImGui::GetColorU32(ImGuiCol_Text), 2.0f);
    const std::string says = on_the_way() ? "going to " + clock(run_->goal) + ", at " + clock(at) : clock(at) + " of " + clock(all);
    const ImVec2 text = ImGui::CalcTextSize(says.c_str());
    dl->AddText(ImVec2(a.x + (size.x - text.x) * 0.5f, a.y + (size.y - text.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), says.c_str());
    std::optional<double> to;
    if (ImGui::IsItemHovered()) {
        const double there = all * static_cast<double>((ImGui::GetIO().MousePos.x - a.x) / size.x);
        dl->AddLine(ImVec2(x(there), a.y), ImVec2(x(there), b.y), ImGui::GetColorU32(ImGuiCol_TextDisabled));
        ImGui::SetTooltip("Go to %s\nBack means: from the start once more, without a picture until it is there.", clock(there).c_str());
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) to = there;
    }
    if (ImGui::Button("10 s back")) to = at - 10.0;
    ImGui::SameLine();
    if (ImGui::Button("10 s on")) to = at + 10.0;
    ImGui::SameLine();
    if (ImGui::Button("The last 20 s")) to = all - 20.0;
    ImGui::SameLine();
    if (on_the_way()) {
        if (ImGui::Button("Stay here")) run_->goal = 0.0;
    } else {
        if (ImGui::Button("Play on from here")) take_over();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The recording ends here and the game goes on, with you. Your saved games stay as they are.");
    }
    if (to) go_to(st, *to);
}

void PlayRecord::window(EditorState& st, bool* open) {
    if (!*open) return;
    const float em = ImGui::GetFontSize();
    ImGui::SetNextWindowSize(ImVec2(em * 40.0f, em * 24.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Recordings of Play", open)) { ImGui::End(); return; }
    ImGui::Checkbox("Record every Play", &every_play);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("What you press is written down from Play to Stop, and the same game can be played again.\n"
                          "Large maps load less smoothly meanwhile: the game waits for everything it needs.");
    if (run_) {
        const auto& r = play_input().so_far();
        ImGui::SameLine(0.0f, em);
        ImGui::Text(run_->taken_over ? "You play, from %.0f s on" : run_->replay ? "Playing back: %.0f s" : "Recording: %.0f s", r.seconds);
        if (run_->replay && r.first_other) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "another game from %.0f s on", r.first_other_at); }
        if (replays()) time_line(st);
    }
    if (!result_.empty() && !(run_ && run_->replay)) ImGui::TextWrapped("%s", result_.c_str());
    ImGui::Separator();
    if (!rows_read_) read_rows(st);
    if (rows_.empty()) ImGui::TextDisabled("No recordings of this project yet.");
    std::string error;
    fs::path to_play, to_delete;
    if (!rows_.empty() && ImGui::BeginTable("recordings", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Recorded");
        ImGui::TableSetupColumn("Scene");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("##do");
        ImGui::TableHeadersRow();
        for (std::size_t i = 0; i < rows_.size(); ++i) {
            const Row& row = rows_[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn(); ImGui::TextUnformatted(row.when.c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(row.scene.c_str());
            ImGui::TableNextColumn(); ImGui::TextUnformatted(row.size.c_str());
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(records());
            if (ImGui::SmallButton("Play back")) to_play = row.file;
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(run_ && run_->file == row.file);
            if (ImGui::SmallButton("Delete")) to_delete = row.file;
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::End();
    if (!to_delete.empty()) { std::error_code ec; fs::remove(to_delete, ec); rows_read_ = false; }
    if (!to_play.empty() && !replay(st, to_play, error)) { result_ = "Not played back: " + error; st.set_status(result_); }
}

}  // namespace schizo::editor
