#pragma once

// A line of text the player types into, in a .ui document:
//
//   input id=line anchor=bottom y=-90 w=700 h=48 hint="Say something" max=200 focus=1 does=say
//
// `does` hands over what was typed when Enter is pressed, and the field is empty again
// (`keep=1`: it stays; `closes=1`: the document goes away). `bind=setting.player_name` shows
// a value until somebody types. `numbers=1`: only digits.

#include "ui/widget.h"

#include <algorithm>
#include <cstdint>
#include <string>

namespace schizo::ui {

class TextInput : public Widget {
public:
    TextInput() { interactive = true; }

    std::string text, hint;
    std::size_t max = 120;                       // bytes
    float font_size = 22.0f, scale_hint = 1.0f;
    bool  keep = false, closes = false, numbers = false;
    bool  focused = false, caret = true;
    bool  clicked = false;                       // wants the keyboard (whoever runs the document gives it)
    UiColor back{0.02f, 0.03f, 0.045f, 0.9f}, text_color{1, 1, 1, 1}, hint_color{0.6f, 0.65f, 0.72f, 0.8f}, edge{1.0f, 0.85f, 0.55f, 0.9f};
    UiBoxStyle box;

    /// One character typed; false when it does not belong here or there is no room.
    bool type(uint32_t c) {
        if (c < 32 || c == 127 || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) return false;
        if (numbers && (c < '0' || c > '9')) return false;
        char b[4];
        std::size_t n = 0;
        if (c < 0x80) b[n++] = static_cast<char>(c);
        else if (c < 0x800) { b[n++] = static_cast<char>(0xC0 | (c >> 6)); b[n++] = static_cast<char>(0x80 | (c & 63)); }
        else if (c < 0x10000) { b[n++] = static_cast<char>(0xE0 | (c >> 12)); b[n++] = static_cast<char>(0x80 | ((c >> 6) & 63)); b[n++] = static_cast<char>(0x80 | (c & 63)); }
        else { b[n++] = static_cast<char>(0xF0 | (c >> 18)); b[n++] = static_cast<char>(0x80 | ((c >> 12) & 63)); b[n++] = static_cast<char>(0x80 | ((c >> 6) & 63)); b[n++] = static_cast<char>(0x80 | (c & 63)); }
        if (text.size() + n > max) return false;
        text.append(b, n);
        return true;
    }
    /// Filled from outside: as much as fits, and no half letter at the end.
    void set(const std::string& to) {
        std::size_t n = std::min(to.size(), max);
        if (n < to.size()) while (n > 0 && (static_cast<unsigned char>(to[n]) & 0xC0) == 0x80) --n;
        text.assign(to, 0, n);
    }
    void erase() {
        while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();
        if (!text.empty()) text.pop_back();
    }

    void on_activate() override { clicked = true; }

    void paint_self(UiDrawList& dl) const override {
        UiDrawCmd bg{UiCmdType::Rect, rect, back, {}, 0.0f, UiAlign::Left, 0};
        box.apply(bg);
        if (focused) { bg.border = edge; bg.border_width = std::max(2.0f, bg.border_width); }
        dl.push_back(bg);
        const float pad = 12.0f * scale_hint;
        UiRect in{rect.x + pad, rect.y, std::max(0.0f, rect.w - 2.0f * pad), rect.h};
        const bool empty = text.empty() && !focused;
        std::string shown = empty ? hint : text;
        // Too long: the end is seen, where one types.
        const std::size_t fits = static_cast<std::size_t>(in.w / std::max(1.0f, 0.56f * font_size * scale_hint));
        if (focused && shown.size() > fits) {
            std::size_t from = shown.size() - fits;
            while (from < shown.size() && (static_cast<unsigned char>(shown[from]) & 0xC0) == 0x80) ++from;
            shown = shown.substr(from);
        }
        if (focused) shown += caret ? "|" : " ";
        UiDrawCmd t{UiCmdType::Text, in, empty ? hint_color : text_color, shown, font_size, UiAlign::Left, 0};
        t.cut = true;
        dl.push_back(t);
    }
};

}  // namespace schizo::ui
