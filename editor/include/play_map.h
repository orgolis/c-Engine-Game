#pragma once

// ============================================================================
// Over the game: the map and the minimap with its markers, the numbers over what
// is hit, and the notices on the side of the view.
// ============================================================================
//
// The rules are ecs/gameplay_map.h. The map's picture is drawn from the physics world: rays
// from above, a few rows a frame, over and over, so a wall that is gone is gone from the map.

#include "ecs/gameplay_map.h"
#include "play_building.h"      // PlayedGame
#include "ui/widget.h"

#include <imgui.h>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace schizo::editor {

class PlayUi;

/// A line a script puts among the notices (Show Notice); the next frame takes it.
struct AskedNotice { std::string text, icon; };
inline std::vector<AskedNotice>& asked_notices() { static std::vector<AskedNotice> all; return all; }

/// Who draws the maps of .ui documents (null: nobody).
inline std::function<void(ImDrawList*, ImVec2, ImVec2, const ui::UiDrawCmd&, float)>& ui_map_source() {
    static std::function<void(ImDrawList*, ImVec2, ImVec2, const ui::UiDrawCmd&, float)> f;
    return f;
}

class PlayMap {
public:
    struct Input { bool key = false; glm::vec3 look{0.0f, 0.0f, -1.0f}; double now = 0.0; };    // key: the map's was pressed

    /// A Play frame, after the physics.
    void frame(const PlayedGame& g, PlayUi& ui, const std::string& project, const Input& in);
    /// A map of a document (ui_map_source()).
    void draw_map(ImDrawList* out, ImVec2 mn, ImVec2 mx, const ui::UiDrawCmd& c, float scale);
    /// The numbers over what was hit, and the notices. `view_proj`: as the picture is drawn.
    void draw_over(ImDrawList* out, ImVec2 mn, ImVec2 mx, const glm::mat4& view_proj) const;
    void reset();

    /// A picture of w x h dots (red, green, blue, alpha) for ImGui; the one before it may go.
    std::function<void*(const std::vector<uint8_t>& dots, int w, int h)> make_picture;

private:
    struct Mark { glm::vec2 at{0.0f}; std::string name, icon; glm::vec3 color{1.0f}; bool at_edge = true; };
    struct Hit  { glm::vec3 at{0.0f}; float amount = 0.0f; double since = 0.0; uint32_t who = 0; };
    struct News { std::string id, text, icon; int count = 0; double since = 0.0; };

    void lay_out_area(const PlayedGame& g, const ecs::WorldMap& map, glm::vec3 middle);
    void draw_rows(const PlayedGame& g);
    glm::vec3 color_of(const PlayedGame& g, uint32_t body, float steep);
    void watch_health(const PlayedGame& g, ecs::Entity player, int whose, double now);
    void watch_bag(ecs::World& w, ecs::Entity player, double now);
    ecs::MapView view_of(const ui::UiDrawCmd& c, glm::vec2 size) const;

    // The map: its middle and half its size in the world, and the picture of it.
    bool        have_ = false, laid_out_ = false;
    std::string own_picture_;
    glm::vec3   object_{0.0f};                 // where the World Map stood when it was laid out
    glm::vec2   middle_{0.0f}, half_{50.0f};   // from there, and metres
    float       from_ = 5000.0f, range_ = 60.0f;
    int         w_ = 0, h_ = 0, row_ = 0, rows_ = 4, changed_ = 0;
    bool        whole_ = false;                // drawn once from end to end
    std::vector<uint8_t> dots_;
    std::vector<float>   height_;
    void*       picture_ = nullptr;
    std::unordered_map<uint32_t, glm::vec4> colors_;      // of bodies; w 1: ground, its slope counts

    std::vector<Mark> marks_;
    glm::vec2   player_{0.0f};
    float       heading_ = 0.0f;
    bool        marked_ = false;               // the player's own mark
    glm::vec2   own_mark_{0.0f};               // from the World Map's object
    ecs::MapView whole_view_;                  // of the big map, as it was last drawn

    std::unordered_map<uint32_t, float> health_;
    std::vector<Hit>  hits_;
    std::map<std::string, int> had_;
    int               level_ = 0;
    bool              knows_bag_ = false;
    std::vector<News> news_;
    double            now_ = 0.0;
};

}  // namespace schizo::editor
