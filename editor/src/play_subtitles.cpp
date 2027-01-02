#include "play_subtitles.h"

#include "game_texts.h"
#include "play_settings.h"
#include "ui_text.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>
#include <utility>

namespace schizo::editor {

namespace {

std::filesystem::path path_of(const std::string& utf8) { return std::filesystem::path(std::u8string(utf8.begin(), utf8.end())); }

/// `voice/hello` + `.de` + `.srt`, when that file is there; "" when not.
std::string beside(const std::string& file, const std::string& language, const std::string& ending) {
    const std::size_t dot = file.find_last_of("./\\");
    const std::string stem = dot != std::string::npos && file[dot] == '.' ? file.substr(0, dot) : file;
    std::string other = stem + (language.empty() ? "" : "." + language) + ending;
    std::error_code ec;
    return std::filesystem::is_regular_file(path_of(other), ec) ? other : std::string();
}

std::vector<ui::SubtitleLine> lines_of(const std::string& file) {
    std::string from = beside(file, game_texts().language(), ".srt");
    if (from.empty()) from = beside(file, {}, ".srt");
    if (from.empty()) return {};
    std::ifstream f(path_of(from), std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    std::vector<std::string> wrong;
    auto lines = ui::parse_subtitles(ss.str(), &wrong);
    for (const auto& w : wrong) spdlog::warn("[subtitles] {}, {}", from, w);
    return lines;
}

}  // namespace

PlaySubtitles& play_subtitles() { static PlaySubtitles s; return s; }

std::string sound_for_language(const std::string& file) {
    const std::string language = game_texts().language();
    if (language.empty() || file.empty()) return file;
    static std::map<std::pair<std::string, std::string>, std::string> known;      // (asked for each time a sound begins)
    const auto [it, fresh] = known.try_emplace({language, file});
    if (fresh) {
        const std::size_t dot = file.find_last_of("./\\");
        it->second = dot != std::string::npos && file[dot] == '.' ? beside(file, language, file.substr(dot)) : std::string();
    }
    return it->second.empty() ? file : it->second;
}

void PlaySubtitles::began(std::uint64_t key, const std::string& file, const glm::vec3* at, float radius, float pitch, bool again) {
    running_.erase(key);
    Running r;
    r.lines = lines_of(file);
    if (r.lines.empty()) return;
    if (at) { r.at = *at; r.placed = true; r.radius = radius; }
    r.pitch = pitch > 0.0f ? pitch : 1.0f;
    r.again = again;
    running_.emplace(key, std::move(r));
}

void PlaySubtitles::update(float dt, const glm::vec3& ears) {
    for (auto it = running_.begin(); it != running_.end();) {
        auto& r = it->second;
        r.time += dt * r.pitch;
        r.heard = !r.placed || glm::distance(r.at, ears) <= r.radius;
        if (!r.again && r.time > r.lines.back().to + 60.0f) it = running_.erase(it);      // (lines may overlap: the last one need not end last)
        else ++it;
    }
}

void PlaySubtitles::draw(ImDrawList* out, const ImVec2& from, const ImVec2& to) const {
    if (running_.empty() || !play_settings().subtitles) return;
    // In the order the sounds began, so that a line does not jump when another ends.
    std::map<std::uint64_t, std::string> now;
    for (const auto& [key, r] : running_)
        if (r.heard) if (std::string t = ui::subtitle_at(r.lines, r.time); !t.empty()) now.emplace(key, game_texts().shown(std::move(t)));
    const float k = std::clamp((to.y - from.y) / 1080.0f, 0.6f, 2.5f), size = 28.0f * k * play_settings().text_size;
    float y = to.y - 150.0f * k;
    for (auto it = now.rbegin(); it != now.rend(); ++it) {
        const UiText text(it->second, size, false, (to.x - from.x) * 0.62f);
        const ImVec2 at(std::floor((from.x + to.x - text.extent.x) * 0.5f), std::floor(y - text.extent.y));
        out->AddRectFilled(ImVec2(at.x - 14.0f * k, at.y - 6.0f * k), ImVec2(at.x + text.extent.x + 14.0f * k, at.y + text.extent.y + 8.0f * k), IM_COL32(0, 0, 0, 165), 6.0f * k);
        text.draw(out, at, IM_COL32(255, 255, 255, 255), ui::UiAlign::Center);
        y = at.y - 16.0f * k;
    }
}

}  // namespace schizo::editor
