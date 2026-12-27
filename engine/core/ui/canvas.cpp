// ============================================================================
// canvas.cpp — layout scaling + input/focus routing. See canvas.h.
// ============================================================================

#include "ui/canvas.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace schizo::ui {

void Canvas::layout(float sw, float sh) {
    w_ = sw; h_ = sh;
    switch (mode_) {
        case ScaleMode::None:       scale_ = 1.0f; break;
        case ScaleMode::MatchWidth: scale_ = sw / reference_.x; break;
        case ScaleMode::MatchHeight:scale_ = sh / reference_.y; break;
        case ScaleMode::Expand:     scale_ = std::min(sw / reference_.x, sh / reference_.y); break;
        case ScaleMode::Shrink:     scale_ = std::max(sw / reference_.x, sh / reference_.y); break;
    }
    // The root IS the screen rect (don't resolve it through its own anchors,
    // which are zero → a 0x0 rect that collapses every stretched child).
    root_.rect = {0, 0, sw, sh};
    for (auto& c : root_.children) c->resolve(root_.rect, scale_);

    focusables_.clear();
    collect_focusables(&root_);
    if (focus_ >= static_cast<int>(focusables_.size())) focus_ = -1;
}

void Canvas::collect_focusables(Widget* w) {
    if (!w->visible) return;
    if (w->interactive && w != &root_) focusables_.push_back(w);
    for (auto& c : w->children) collect_focusables(c.get());
}

UiDrawList Canvas::paint() const {
    UiDrawList dl;
    root_.paint(dl);
    return dl;
}

void Canvas::pointer_move(float x, float y) {
    pointer_ = {x, y};
    Widget* hit = root_.hit_test(x, y);
    if (hit != hovered_) {
        if (hovered_) hovered_->on_hover(false);
        hovered_ = hit;
        if (hovered_) hovered_->on_hover(true);
    }
    // What is held hears of the pointer wherever it goes: a scroll bar.
    if (Widget* w = pressed_ ? pressed_ : hovered_) w->on_pointer(x, y);
}

bool Canvas::pointer_wheel(float notches) { return hovered_ && notches != 0.0f && hovered_->on_wheel(notches); }

void Canvas::pointer_button(bool down) {
    if (down) {
        pressed_ = hovered_;
        if (pressed_) pressed_->on_press(true);
    } else {
        if (pressed_) {
            pressed_->on_press(false);
            if (pressed_ == hovered_) pressed_->on_activate();
        }
        pressed_ = nullptr;
    }
}

void Canvas::navigate(int dir) {
    if (focusables_.empty()) return;
    if (focus_ >= 0 && focus_ < static_cast<int>(focusables_.size()))
        focusables_[focus_]->on_focus(false);
    const int n = static_cast<int>(focusables_.size());
    if (focus_ < 0) focus_ = (dir >= 0) ? 0 : n - 1;
    else            focus_ = ((focus_ + dir) % n + n) % n;
    focusables_[focus_]->on_focus(true);
}

void Canvas::activate() {
    if (focus_ >= 0 && focus_ < static_cast<int>(focusables_.size()))
        focusables_[focus_]->on_activate();
}

bool Canvas::pointer_step(glm::vec2 step, bool fresh) {
    if (!fresh && hovered_ && glm::length(step) > 0.5f && hovered_->on_step(step)) {
        pointer_move(pointer_.x, pointer_.y);
        return true;
    }
    std::vector<UiRect> stops;
    for (const Widget* w : focusables_) {
        const size_t first = stops.size();
        w->stops(stops);
        // What something else covers can't be clicked, so it is not stopped at.
        for (size_t i = stops.size(); i-- > first;)
            if (root_.hit_test(stops[i].cx(), stops[i].cy()) != w) stops.erase(stops.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (stops.empty()) return false;
    auto middle = [](const UiRect& r) { return glm::vec2(r.cx(), r.cy()); };
    size_t at = 0;
    if (!fresh)
        for (size_t i = 1; i < stops.size(); ++i)
            if (glm::length(middle(stops[i]) - pointer_) < glm::length(middle(stops[at]) - pointer_)) at = i;
    if (glm::length(step) > 0.5f) {
        const bool across = std::abs(step.x) > std::abs(step.y);
        const float sign = (across ? step.x : step.y) > 0.0f ? 1.0f : -1.0f;
        const UiRect from = stops[at];
        // How far one is along the step, and how far beside it (0 when the two overlap there).
        auto along = [&](const UiRect& r) { return sign * (across ? r.cx() - from.cx() : r.cy() - from.cy()); };
        auto beside = [&](const UiRect& r) {
            const float gap = across ? std::max(r.y - (from.y + from.h), from.y - (r.y + r.h)) : std::max(r.x - (from.x + from.w), from.x - (r.x + r.w));
            return std::max(0.0f, gap) * 3.0f + 0.1f * std::abs(across ? r.cy() - from.cy() : r.cx() - from.cx());
        };
        float best = 0.0f, best_back = 0.0f;
        size_t next = at, back = at;
        for (size_t i = 0; i < stops.size(); ++i) {
            const float a = along(stops[i]), b = beside(stops[i]);
            if (a > 1.0f && (next == at || a + b < best)) { best = a + b; next = i; }
            if (a < -1.0f && (back == at || a + b * 4.0f < best_back)) { best_back = a + b * 4.0f; back = i; }
        }
        at = next != at ? next : back;
    }
    pointer_move(stops[at].cx(), stops[at].cy());
    return true;
}

Widget* Canvas::focused() const {
    return (focus_ >= 0 && focus_ < static_cast<int>(focusables_.size()))
               ? focusables_[focus_] : nullptr;
}

} // namespace schizo::ui
