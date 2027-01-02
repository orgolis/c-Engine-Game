#pragma once

// A list that scrolls, and with columns a table: a shop, a journal, a table of scores. Only the
// lines that can be seen are drawn, so its length costs nothing on the screen. The mouse wheel, the
// bar at its right and a gamepad move it; a click picks a line and reports it.

#include "ui/ui_slot.h"
#include "ui/widget.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace schizo::ui {

class ListView : public Widget {
public:
    struct Column {
        std::string what;             // name, count, detail, info, stats -- or 1, 2, ...: a script's column
        std::string title, title_as_written;
        float       width = 0.0f;     // reference pixels; 0: a share of what is left
        UiAlign     align = UiAlign::Left;
    };
    std::vector<UiSlot> rows;
    std::vector<Column> columns;
    float row_h = 44.0f, font_size = 20.0f;      // reference pixels
    float scale_hint = 1.0f;
    float text_scale = 1.0f;                     // the player's text size: the lines grow with it
    int   selected = -1;
    bool  always_one = false;                    // `first=1`: a line is picked from the start
    bool  hover_preview = false;                 // as the grid's: the line under the pointer reads as selected
    std::function<void(int)> on_click;
    UiColor back{0.05f, 0.07f, 0.1f, 0.6f}, stripe{1, 1, 1, 0.035f}, hover{0.2f, 0.24f, 0.32f, 0.95f}, picked{0.32f, 0.42f, 0.62f, 0.98f};
    UiColor text{1, 1, 1, 1}, head{0.75f, 0.8f, 0.88f, 0.9f}, bar{1, 1, 1, 0.3f};
    UiBoxStyle box;
    std::vector<UiColor> tiers;

    ListView() { interactive = true; }

    /// "name=Item; count=Qty:80:right; detail=Kind:200": what, its title, width and side.
    static std::vector<Column> read_columns(std::string_view s) {
        std::vector<Column> out;
        while (!s.empty()) {
            const std::size_t end = std::min(s.find(';'), s.size());
            std::string_view part = s.substr(0, end);
            s.remove_prefix(std::min(end + 1, s.size()));
            Column c;
            const std::size_t eq = std::min(part.find('='), part.size());
            c.what = trimmed(part.substr(0, eq));
            if (c.what.empty()) continue;
            part.remove_prefix(std::min(eq + 1, part.size()));
            for (int field = 0; !part.empty(); ++field) {
                const std::size_t to = std::min(part.find(':'), part.size());
                const std::string v = trimmed(part.substr(0, to));
                part.remove_prefix(std::min(to + 1, part.size()));
                if (field == 0)      c.title = c.title_as_written = v;
                else if (field == 1) c.width = std::max(0.0f, static_cast<float>(std::atof(v.c_str())));
                else if (field == 2) c.align = v == "right" ? UiAlign::Right : v == "center" ? UiAlign::Center : UiAlign::Left;
            }
            out.push_back(std::move(c));
        }
        return out;
    }
    /// A line of text as a row: "Potion | 3 | 25 gold".
    static UiSlot read_row(std::string_view s) {
        UiSlot out;
        for (bool more = true; more;) {
            const std::size_t to = s.find('|');
            more = to != std::string_view::npos;
            out.cells.push_back(trimmed(s.substr(0, to)));
            if (more) s.remove_prefix(to + 1);
        }
        out.name = out.cells.front();
        return out;
    }
    static std::vector<UiSlot> read_rows(const std::string& text) {
        std::vector<UiSlot> out;
        std::istringstream in(text);
        for (std::string line; std::getline(in, line);)
            if (!trimmed(line).empty()) out.push_back(read_row(line));
        return out;
    }
    static std::string cell(const UiSlot& s, const std::string& what) {
        if (what == "name")   return s.name;
        if (what == "count")  return std::to_string(s.count);
        if (what == "detail") return s.detail;
        if (what == "info")   return s.info;
        if (what == "stats")  return s.stats;
        const int n = std::atoi(what.c_str());
        return n >= 1 && n <= static_cast<int>(s.cells.size()) ? s.cells[static_cast<std::size_t>(n - 1)] : std::string();
    }

    /// The first line that is seen (a part of it, while it moves), and how many fit.
    float first() const { return scroll_; }
    int   fitting() const { return std::max(1, static_cast<int>(body().h / line() + 0.01f)); }
    void  scroll_to(float first_line, bool at_once = false) {
        goal_ = std::clamp(first_line, 0.0f, most());
        if (at_once) scroll_ = goal_;
    }
    /// Bring a line into view.
    void show(int row) {
        if (static_cast<float>(row) < goal_) scroll_to(static_cast<float>(row));
        else if (row >= static_cast<int>(goal_) + fitting()) scroll_to(static_cast<float>(row - fitting() + 1));
    }
    /// Once a frame after the layout: it glides to where the wheel sent it.
    void tick(float dt) {
        if (selected >= static_cast<int>(rows.size())) selected = -1;
        goal_ = std::clamp(goal_, 0.0f, most());
        scroll_ += (goal_ - scroll_) * (1.0f - std::exp(-std::max(0.0f, dt) * 20.0f));
        if (std::abs(goal_ - scroll_) < 0.01f) scroll_ = goal_;
        scroll_ = std::clamp(scroll_, 0.0f, most());
    }
    int pointed() const { return hover_ < static_cast<int>(rows.size()) ? hover_ : -1; }      // the line under the pointer
    int shown() const { return hover_preview && hover_ >= 0 && hover_ < static_cast<int>(rows.size()) ? hover_ : selected; }
    int row_at(float px, float py) const {
        const UiRect b = body();
        if (!b.contains(px, py)) return -1;
        const int r = static_cast<int>(std::floor((py - b.y) / line() + scroll_));
        return r >= 0 && r < static_cast<int>(rows.size()) ? r : -1;
    }

    void stops(std::vector<UiRect>& out) const override {
        const UiRect b = body();
        const int from = static_cast<int>(std::ceil(scroll_ - 0.01f)), to = std::min(static_cast<int>(rows.size()), from + fitting());
        for (int r = from; r < to; ++r) out.push_back({b.x, b.y + (static_cast<float>(r) - scroll_) * line(), b.w, line()});
    }
    bool on_step(glm::vec2 step) override {
        if (hover_ < 0 || std::abs(step.y) < 0.5f) return false;
        const int from = static_cast<int>(goal_ + 0.5f);
        const bool down = step.y > 0.0f;
        if (down ? hover_ < from + fitting() - 1 || hover_ + 1 >= static_cast<int>(rows.size()) : hover_ > from || from == 0) return false;
        scroll_to(static_cast<float>(from + (down ? 1 : -1)), true);
        return true;
    }
    bool on_wheel(float notches) override {
        scroll_to(goal_ - notches * 3.0f);
        return true;
    }
    void on_pointer(float x, float y) override {
        pointer_ = {x, y};
        if (grabbed_ >= 0.0f) {
            const UiRect t = track();
            const float room = t.h - thumb().h;
            if (room > 0.0f) scroll_to((y - t.y - grabbed_) / room * most(), true);
            hover_ = -1;
        } else hover_ = row_at(x, y);
    }
    void on_hover(bool h) override { if (!h && grabbed_ < 0.0f) hover_ = -1; }
    void on_press(bool down) override {
        if (!down) { let_go_ = grabbed_ >= 0.0f; grabbed_ = -1.0f; return; }
        let_go_ = false;
        const UiRect t = track();
        if (most() <= 0.0f || pointer_.x < t.x) return;
        const UiRect th = thumb();
        grabbed_ = pointer_.y >= th.y && pointer_.y <= th.y + th.h ? pointer_.y - th.y : th.h * 0.5f;   // beside it: it jumps there
        on_pointer(pointer_.x, pointer_.y);
    }
    void on_activate() override {
        if (std::exchange(let_go_, false) || hover_ < 0) return;
        selected = hover_;
        if (on_click) on_click(selected);
    }

    void paint_self(UiDrawList& dl) const override {
        const float s = std::max(0.01f, scale_hint), pad = 10.0f * s;
        UiDrawCmd bg{UiCmdType::Rect, rect, back, {}, 0.0f, UiAlign::Left, 0};
        box.apply(bg);
        bg.drop = false;
        dl.push_back(bg);
        const UiRect b = body();
        const auto lines = laid_out(b.w - pad);
        const auto put = [&](const UiRect& r, const std::string& t, UiColor c, UiAlign a, float size, bool bold) {
            if (t.empty()) return;
            UiDrawCmd tx{UiCmdType::Text, r, c, t, size, a, 0};
            tx.bold = bold;
            tx.cut  = true;
            dl.push_back(tx);
        };
        if (header()) {
            const float h = b.y - rect.y;
            for (std::size_t i = 0; i < columns.size(); ++i)
                put({b.x + pad + lines[i].first, rect.y, lines[i].second - pad, h}, columns[i].title, head, columns[i].align, font_size * 0.85f, true);
            dl.push_back({UiCmdType::Rect, UiRect{rect.x, b.y - std::max(1.0f, s), rect.w, std::max(1.0f, s)}, UiColor{head.r, head.g, head.b, 0.35f}, {}, 0.0f, UiAlign::Left, 0});
        }
        dl.push_back({UiCmdType::Clip, b, {}, {}, 0.0f, UiAlign::Left, 0});
        const int from = static_cast<int>(scroll_), to = std::min(static_cast<int>(rows.size()), from + fitting() + 2);
        for (int i = from; i < to; ++i) {
            const UiSlot& row = rows[static_cast<std::size_t>(i)];
            const UiRect r{b.x, b.y + (static_cast<float>(i) - scroll_) * line(), b.w, line()};
            const UiColor c = i == selected ? picked : i == hover_ ? hover : i % 2 ? stripe : UiColor{0, 0, 0, 0};
            if (c.a > 0.0f) {
                UiDrawCmd rc{UiCmdType::Rect, r, c, {}, 0.0f, UiAlign::Left, 0};
                rc.rounding = 0.0f;
                dl.push_back(rc);
            }
            if (row.tier >= 0 && !tiers.empty())
                dl.push_back({UiCmdType::Rect, UiRect{r.x, r.y, 4.0f * s, r.h}, tiers[static_cast<std::size_t>(std::min<int>(row.tier, static_cast<int>(tiers.size()) - 1))], {}, 0.0f, UiAlign::Left, 0});
            float x = r.x + pad;
            if (!row.icon.empty()) {
                const float side = r.h * 0.8f;
                dl.push_back({UiCmdType::Image, UiRect{x, r.y + r.h * 0.1f, side, side}, UiColor{1, 1, 1, 0.92f}, row.icon, 0.0f, UiAlign::Left, 0});
                x += side + pad * 0.5f;
            }
            if (columns.empty()) {
                std::string tail = row.count > 1 ? "x" + std::to_string(row.count) : std::string();
                if (!row.detail.empty()) tail += (tail.empty() ? "" : "  ") + row.detail;
                put({x, r.y, r.x + r.w - pad - x, r.h}, row.name, text, UiAlign::Left, font_size, row.marked);
                put({x, r.y, r.x + r.w - pad - x, r.h}, tail, UiColor{1, 0.9f, 0.6f, 0.95f}, UiAlign::Right, font_size * 0.85f, false);
            } else {
                const float moved = x - (r.x + pad);         // an icon stands in the first column
                for (std::size_t k = 0; k < columns.size(); ++k) {
                    const float left = k == 0 ? moved : 0.0f;
                    put({r.x + pad + lines[k].first + left, r.y, lines[k].second - pad - left, r.h}, cell(row, columns[k].what), text, columns[k].align, font_size, row.marked);
                }
            }
        }
        dl.push_back({UiCmdType::Unclip, {}, {}, {}, 0.0f, UiAlign::Left, 0});
        if (most() > 0.0f) {
            UiDrawCmd t{UiCmdType::Rect, thumb(), bar, {}, 0.0f, UiAlign::Left, 0};
            if (grabbed_ >= 0.0f) t.color.a = std::min(1.0f, t.color.a * 2.0f);
            t.rounding = 4.0f;
            dl.push_back(t);
        }
    }

private:
    static std::string trimmed(std::string_view s) {
        const std::size_t a = s.find_first_not_of(" \t\r");
        return a == std::string_view::npos ? std::string() : std::string(s.substr(a, s.find_last_not_of(" \t\r") - a + 1));
    }
    bool  header() const { return std::any_of(columns.begin(), columns.end(), [](const Column& c) { return !c.title.empty(); }); }
    float line() const { return std::max(1.0f, row_h * scale_hint * text_scale); }
    float most() const { return std::max(0.0f, static_cast<float>(rows.size()) - body_lines()); }
    float body_lines() const { return static_cast<float>(std::max(1, static_cast<int>((rect.h - head_h()) / line() + 0.01f))); }
    float head_h() const { return header() ? line() : 0.0f; }
    float bar_w() const { return 14.0f * scale_hint; }
    UiRect body() const {
        const float right = most() > 0.0f ? bar_w() : 0.0f;
        return {rect.x, rect.y + head_h(), rect.w - right, rect.h - head_h()};
    }
    UiRect track() const { return {rect.x + rect.w - bar_w(), rect.y + head_h(), bar_w(), rect.h - head_h()}; }
    UiRect thumb() const {
        const UiRect t = track();
        const float h = std::clamp(t.h * body_lines() / std::max(1.0f, static_cast<float>(rows.size())), std::min(t.h, 28.0f * scale_hint), t.h);
        return {t.x + t.w * 0.2f, t.y + (most() > 0.0f ? scroll_ / most() : 0.0f) * (t.h - h), t.w * 0.6f, h};
    }
    /// Where each column begins, and how wide it is.
    std::vector<std::pair<float, float>> laid_out(float w) const {
        float fixed = 0.0f;
        int   open  = 0;
        for (const auto& c : columns) { fixed += c.width * scale_hint; open += c.width <= 0.0f ? 1 : 0; }
        std::vector<std::pair<float, float>> out;
        float x = 0.0f;
        for (const auto& c : columns) {
            const float cw = c.width > 0.0f ? c.width * scale_hint : std::max(0.0f, w - fixed) / static_cast<float>(open);
            out.push_back({x, cw});
            x += cw;
        }
        return out;
    }

    float     scroll_ = 0.0f, goal_ = 0.0f;   // in lines
    glm::vec2 pointer_{0.0f};
    float     grabbed_ = -1.0f;               // the bar is held, this far below its top
    bool      let_go_ = false;                // ... and that was no click on a line
    int       hover_ = -1;
};

}  // namespace schizo::ui
