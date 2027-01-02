#pragma once

// The sounds of the game in the player's language, and what is said in them written below the view.
// Beside `voice/hello.wav` may lie `voice/hello.de.wav` (the same spoken in German) and
// `voice/hello.srt`, `voice/hello.de.srt` (its lines, ui/subtitles.h).

#include "ui/subtitles.h"

#include <cstdint>
#include <glm/glm.hpp>
#include <string>
#include <unordered_map>
#include <vector>

struct ImDrawList;
struct ImVec2;

namespace schizo::editor {

/// `file` as it is there for the language that is chosen: `<name>.<language><ending>`, else itself.
std::string sound_for_language(const std::string& file);

class PlaySubtitles {
public:
    /// A sound began. `key`: whose it is; one that is in use already ends. `at` null: heard everywhere.
    void began(std::uint64_t key, const std::string& file, const glm::vec3* at = nullptr, float radius = 0.0f, float pitch = 1.0f, bool again = false);
    void ended(std::uint64_t key) { running_.erase(key); }
    void clear() { running_.clear(); }
    void update(float dt, const glm::vec3& ears);
    /// Below the view, in the middle.
    void draw(ImDrawList* out, const ImVec2& from, const ImVec2& to) const;
    /// A key for a sound that nobody asks for again.
    std::uint64_t next_key() { return (1ull << 40) + ++once_; }

private:
    struct Running { std::vector<ui::SubtitleLine> lines; glm::vec3 at{0.0f}; bool placed = false, again = false, heard = true; float radius = 0.0f, pitch = 1.0f, time = 0.0f; };
    std::unordered_map<std::uint64_t, Running> running_;
    std::uint64_t once_ = 0;
};

PlaySubtitles& play_subtitles();

}  // namespace schizo::editor
