#pragma once

// Marks inside a text of the game's UI:
//
//     <c=1,0.8,0.3>gold</>  <c=#ffcc4d>gold</>  <b>bold</>  <s=1.4>large</>  <icon=assets/icons/coin.png>
//
// `</>` ends the last one (so do </c>, </b> and </s>). Anything else between < and > is text as it is
// written. Laid out here, drawn by the editor (ui_text.h). Arabic and Hebrew come out in the order they
// are drawn in, from the right (ui/text_order.h).

#include "ui/text_order.h"
#include "ui/widget.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace schizo::ui {

struct TextPiece {
    std::string text;                  // or an icon's image
    bool        icon = false, bold = false, own_color = false;
    UiColor     color;
    float       size = 0.0f;           // pixels
    float       x = 0.0f, w = 0.0f;    // from the start of its line
};
struct TextLine {
    std::vector<TextPiece> pieces;
    float w = 0.0f, h = 0.0f;          // h: its largest letters
};

/// Whether a text has to be laid out at all.
inline bool is_rich(std::string_view s) { return s.find('<') != std::string_view::npos; }

/// How wide some letters are: (text, size, bold) -> pixels.
using MeasureText = std::function<float(const std::string&, float, bool)>;

namespace rich_detail {
struct Style { bool bold; bool own_color; UiColor color; float size; };

inline bool read_color(std::string_view v, UiColor& out) {
    float c[4] = {0, 0, 0, 1};
    if (!v.empty() && v.front() == '#') {
        v.remove_prefix(1);
        if ((v.size() != 6 && v.size() != 8) || v.find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos) return false;
        for (std::size_t i = 0; i * 2 < v.size(); ++i) c[i] = static_cast<float>(std::strtol(std::string(v.substr(i * 2, 2)).c_str(), nullptr, 16)) / 255.0f;
    } else {
        int n = 0;
        while (!v.empty() && n < 4) {
            const std::size_t to = std::min(v.find(','), v.size());
            const std::string part(v.substr(0, to));
            char* end = nullptr;
            c[n++] = std::strtof(part.c_str(), &end);
            if (end == part.c_str()) return false;
            v.remove_prefix(std::min(to + 1, v.size()));
        }
        if (n < 3) return false;
    }
    out = {c[0], c[1], c[2], c[3]};
    return true;
}
}  // namespace rich_detail

namespace rich_detail {
/// Where the next word ends: at a blank, or before a Chinese, Japanese or Korean sign, which may begin a line.
inline std::size_t word_end(std::string_view s) {
    std::size_t i = std::min(s.find_first_not_of(' '), s.size());
    for (bool first = true; i < s.size(); first = false) {
        const auto a = static_cast<unsigned char>(s[i]);
        if (a == ' ') break;
        const std::size_t n = std::min(a < 0x80 ? std::size_t{1} : a < 0xE0 ? std::size_t{2} : a < 0xF0 ? std::size_t{3} : std::size_t{4}, s.size() - i);
        if (!first && a >= 0xE0) if (const auto c = order_detail::letters_of(s.substr(i, n)); !c.empty() && breaks_before(c.front())) break;
        i += n;
    }
    return i;
}
}  // namespace rich_detail

/// The lines of a text: at each \n, and with `width` > 0 between words where it gets too wide.
inline std::vector<TextLine> lay_out(std::string_view s, float size, bool bold, float width, const MeasureText& measure) {
    using rich_detail::Style;
    const bool leftwards = has_right_to_left(s), from_right = leftwards && begins_right(s);
    std::vector<TextLine> lines(1);
    std::vector<Style> styles{{bold, false, {}, size}};

    const auto add = [&](std::string t, bool icon) {
        const Style& st = styles.back();
        auto& l = lines.back();
        TextPiece p{std::move(t), icon, st.bold, st.own_color, st.color, st.size, l.w, 0.0f};
        p.w = icon ? st.size : measure(p.text, st.size, st.bold);
        l.w += p.w;
        l.h = std::max(l.h, st.size);
        // Words that look the same are one piece: fewer to draw, and letters keep their distance.
        if (!icon && !l.pieces.empty()) {
            auto& b = l.pieces.back();
            if (!b.icon && b.bold == p.bold && b.size == p.size && b.own_color == p.own_color &&
                (!b.own_color || (b.color.r == p.color.r && b.color.g == p.color.g && b.color.b == p.color.b && b.color.a == p.color.a))) {
                b.text += p.text;
                b.w = l.w - b.x;
                return;
            }
        }
        l.pieces.push_back(std::move(p));
    };
    const auto new_line = [&] {
        // Blanks at the end of a line would shift one that is centred.
        if (auto& l = lines.back(); !l.pieces.empty() && !l.pieces.back().icon && l.pieces.back().text.ends_with(' ')) {
            auto& p = l.pieces.back();
            p.text.erase(p.text.find_last_not_of(' ') + 1);
            p.w = p.text.empty() ? 0.0f : measure(p.text, p.size, p.bold);
            l.w = p.x + p.w;
            if (p.text.empty()) l.pieces.pop_back();
        }
        if (lines.back().h <= 0.0f) lines.back().h = styles.back().size;
        lines.emplace_back();
    };
    const auto words = [&](std::string_view t) {
        while (!t.empty()) {
            const std::size_t nl = t.find('\n');
            std::string_view part = t.substr(0, nl);
            while (!part.empty()) {
                if (width <= 0.0f) { add(std::string(part), false); break; }
                const std::string word(part.substr(0, rich_detail::word_end(part)));     // its blanks before it
                const float w = measure(word, styles.back().size, styles.back().bold);
                if (lines.back().w > 0.0f && lines.back().w + w > width) {
                    new_line();
                    const std::size_t a = word.find_first_not_of(' ');
                    if (a != std::string::npos) add(word.substr(a), false);
                } else add(word, false);
                part.remove_prefix(std::min(word.size(), part.size()));
            }
            if (nl == std::string_view::npos) break;
            new_line();
            t.remove_prefix(nl + 1);
        }
    };

    while (!s.empty()) {
        const std::size_t open = s.find('<'), close = open == std::string_view::npos ? open : s.find('>', open);
        if (close == std::string_view::npos) { words(s); break; }
        const std::string_view tag = s.substr(open + 1, close - open - 1);
        Style next = styles.back();
        bool known = true, ends = false, icon = false;
        if (tag == "/" || tag == "/c" || tag == "/b" || tag == "/s") ends = true;
        else if (tag == "b") next.bold = true;
        else if (tag.substr(0, 2) == "c=") known = next.own_color = rich_detail::read_color(tag.substr(2), next.color);
        else if (tag.substr(0, 2) == "s=") {
            const float k = static_cast<float>(std::atof(std::string(tag.substr(2)).c_str()));
            known = k > 0.0f;
            next.size *= std::clamp(k, 0.25f, 4.0f);
        } else if (tag.substr(0, 5) == "icon=" && tag.size() > 5) icon = true;
        else known = false;
        if (!known) {                                        // "a < b": text
            words(s.substr(0, open + 1));
            s.remove_prefix(open + 1);
            continue;
        }
        words(s.substr(0, open));
        if (icon) {
            if (width > 0.0f && lines.back().w > 0.0f && lines.back().w + styles.back().size > width) new_line();
            add(std::string(tag.substr(5)), true);
        } else if (!ends) styles.push_back(next);
        else if (styles.size() > 1) styles.pop_back();
        s.remove_prefix(close + 1);
    }
    if (lines.back().h <= 0.0f) lines.back().h = styles.back().size;
    if (leftwards)
        for (auto& l : lines) {
            l.w = 0.0f;
            for (auto& p : l.pieces) {
                if (!p.icon) { p.text = drawn_order(p.text, from_right); p.w = measure(p.text, p.size, p.bold); }
                p.x = l.w;
                l.w += p.w;
            }
            if (from_right) for (auto& p : l.pieces) p.x = l.w - p.x - p.w;       // the first piece at the right
        }
    return lines;
}

}  // namespace schizo::ui
