#pragma once

// `map` in a .ui document: the scene's map, or a round piece of it that turns with the player.
//
//     map id=big anchor=center w=1400 h=800 range=whole       # all of it; the wheel goes nearer, a click marks a place
//     map id=small anchor=top_right x=-24 y=24 w=230 h=230 round=1 turn=1 range=60
//
// Without `range` it shows what the scene's World Map says. What is on it the host draws (UiCmdType::Map).

#include "ui/widget.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <functional>

namespace schizo::ui {

class MapView : public Widget {
public:
    /// Metres from its middle to its nearer edge. Below 0: as the World Map says; 0: the whole map.
    float range = -1.0f;
    bool  round = false;
    bool  turn  = false;                 // what the player looks at is up; else north
    bool  names = false;                 // markers have their names under them
    float icon  = 22.0f;                 // a marker's picture, reference pixels
    UiColor back{0.07f, 0.09f, 0.12f, 0.92f};
    UiBoxStyle box;

    /// How far the wheel went in (1: not at all), and what it looks at then: from the middle of
    /// the whole map, in parts of its nearer half.
    float     zoom = 1.0f;
    glm::vec2 shift{0.0f};
    /// A click: where, from its middle, 1 at the nearer edge.
    std::function<void(glm::vec2)> on_click;

    void paint_self(UiDrawList& dl) const override {
        UiDrawCmd c{UiCmdType::Map, rect, back, {}, icon, UiAlign::Left, 0};
        box.apply(c);
        c.map = {range, zoom, shift, round, turn, names};
        dl.push_back(std::move(c));
    }
    void on_pointer(float x, float y) override {
        const glm::vec2 at = part(x, y);
        if (held_ && zoom > 1.0f) {                         // pulled along
            const glm::vec2 by = at - pointer_;
            moved_ += glm::length(by);
            if (moved_ > 0.02f) { shift -= by / zoom; keep_inside(); }
        }
        pointer_ = at;
    }
    void on_press(bool down) override { held_ = down; if (down) moved_ = 0.0f; }
    void on_activate() override { if (on_click && moved_ <= 0.02f) on_click(pointer_); }
    bool on_wheel(float notches) override {
        if (range != 0.0f) return false;
        const float was = zoom;
        zoom = std::clamp(zoom * (notches > 0.0f ? 1.25f : 0.8f), 1.0f, 16.0f);
        shift += pointer_ * (1.0f / was - 1.0f / zoom);     // what is under the pointer stays there
        keep_inside();
        return true;
    }

private:
    glm::vec2 part(float x, float y) const { return glm::vec2(x - rect.cx(), y - rect.cy()) / std::max(1.0f, 0.5f * std::min(rect.w, rect.h)); }
    void keep_inside() {
        const float most = 1.0f - 1.0f / zoom;
        const glm::vec2 wide = glm::vec2(rect.w, rect.h) / std::max(1.0f, std::min(rect.w, rect.h));
        shift = glm::clamp(shift, -wide * most, wide * most);
    }
    glm::vec2 pointer_{0.0f};
    float     moved_ = 0.0f;
    bool      held_ = false;
};

}  // namespace schizo::ui
