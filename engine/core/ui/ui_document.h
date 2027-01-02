#pragma once

// ============================================================================
// UI documents (.ui) -- a game's screens as files in its project.
// ============================================================================
//
// A menu, a HUD, a death screen: written as text in the project, shown and
// hidden by its scripts (Show UI / Hide UI / Set UI Text / On UI Button), not
// built into the engine. Each line is one widget; values are key=value.
//
//   # Pause menu
//   ui modal pause layer=10       # modal: the mouse is free over the game and
//                                 # game input is off while shown; pause: the
//                                 # game stands still while shown
//   panel  id=dim    anchor=fill color=0,0,0,0.55
//   label  id=title  anchor=center x=0 y=-150 w=600 h=70 text="Paused" size=54 align=center
//   button id=resume anchor=center x=0 y=-40 w=360 h=64 text="Resume" size=26
//   input  id=name   anchor=center x=0 y=40 w=360 h=48 hint="Your name" max=24     # On UI Button when Enter is pressed
//   bar    id=hp     anchor=top_left x=24 y=24 w=320 h=22 color=0.85,0.2,0.2,1 bind=player.Health
//   label  id=ammo   anchor=bottom_right x=-24 y=-24 w=240 h=30 text="{player.ammo} / {player.reserve}" align=right
//
// Positions are in a 1920x1080 reference screen, scaled to the real one.
// `anchor` is the point of the screen the widget hangs from and also the
// point of the widget that sits there (top_left, top, top_right, left,
// center, right, bottom_left, bottom, bottom_right); `fill` covers the screen
// (x, y, w, h are then insets). Text in {braces} and a bar's `bind` read live
// values from the game (see PlayUi for the names: player.<Attribute>,
// player.ammo, flag.<key>, ...).
//
// Pure: parsing and binding refresh need no renderer. Checked by
// tools/uidoc_check.

#include "ui/canvas.h"
#include "ui/list_view.h"
#include "ui/map_view.h"
#include "ui/text_input.h"
#include "ui/text_table.h"
#include "ui/ui_slot.h"
#include "ui/widget.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <sstream>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace schizo::ui {

/// One node of a drawn skill tree (`skilltree`).
struct UiTreeNode {
    std::string id, name, about;
    int   cost = 1;
    int   state = 0;              // 0 locked, 1 can be learned now, 2 learned
    float col = -1.0f, row = -1.0f;   // its place (< 0: by what it needs)
    std::vector<int> needs;       // indices of the nodes it needs
};

/// A grid of slots (an inventory, a stash): cells drawn in rows, the
/// contents from the game, a click picks a cell (`selected`) and reports it.
class SlotGrid : public Widget {
public:
    int   cols = 6, rows = 4;
    float gap = 8.0f;                 // reference pixels between cells
    float font_size = 18.0f;
    std::vector<UiSlot> slots;
    int   selected = -1;
    int   page=0, pages=1;
    void change_page(int step){
        int next=std::clamp(page+step,0,pages-1);
        if(next!=page){page=next;selected=-1;hover_=-1;}
    }
    std::function<void(int)> on_click;
    UiColor cell{0.12f, 0.14f, 0.19f, 0.92f}, cell_hover{0.2f, 0.24f, 0.32f, 0.95f}, cell_selected{0.32f, 0.42f, 0.62f, 0.98f};
    UiColor frame{1.0f, 0.78f, 0.3f, 0.95f};   // around a marked cell
    UiBoxStyle box;                             // each cell's corners and outline
    std::vector<UiColor> tiers;                 // `tiers=`: a colour per rarity, for cells that have one
    bool hover_preview = false;                 // `hover_preview=1`: the hovered cell reads as selected
    /// The cell a script reads as selected: the hovered one with hover_preview, else the clicked one.
    int pointed() const { return hover_; }      // the cell under the pointer, empty ones too
    int shown() const { return hover_preview && hover_ >= 0 && hover_ < static_cast<int>(slots.size()) && !slots[static_cast<size_t>(hover_)].name.empty() ? hover_ : selected; }

    SlotGrid() { interactive = true; }
    int cell_at(float px, float py) const {
        if (!rect.contains(px, py)) return -1;
        const float cw = rect.w / static_cast<float>(cols), ch = rect.h / static_cast<float>(rows);
        const int c = std::min(cols - 1, static_cast<int>((px - rect.x) / cw));
        const int r = std::min(rows - 1, static_cast<int>((py - rect.y) / ch));
        return page*cols*rows + r*cols+c;
    }
    void stops(std::vector<UiRect>& out) const override {
        const float cw = rect.w / static_cast<float>(cols), ch = rect.h / static_cast<float>(rows);
        for (int i = 0; i < cols * rows; ++i) out.push_back({rect.x + static_cast<float>(i % cols) * cw, rect.y + static_cast<float>(i / cols) * ch, cw, ch});
    }
    void on_pointer(float x, float y) override { hover_ = cell_at(x, y); }
    void on_hover(bool h) override { if (!h) hover_ = -1; }
    void on_activate() override {
        if (hover_ < 0) return;
        selected = hover_;
        if (on_click) on_click(selected);
    }
    void paint_self(UiDrawList& dl) const override {
        const float cw = rect.w / static_cast<float>(cols), ch = rect.h / static_cast<float>(rows);
        const float g = std::min(cw, ch) * 0.06f;
        for (int local = 0; local < cols * rows; ++local) {
            const int i=page*cols*rows+local;
            const UiRect r{rect.x + (local % cols) * cw + g * 0.5f, rect.y + (local / cols) * ch + g * 0.5f, cw - g, ch - g};
            const UiColor c = i == selected ? cell_selected : i == hover_ ? cell_hover : cell;
            if (i < static_cast<int>(slots.size()) && slots[static_cast<size_t>(i)].marked) {
                const float b = std::max(1.5f, g * 0.4f);
                UiDrawCmd fr{UiCmdType::Rect, UiRect{r.x - b, r.y - b, r.w + 2 * b, r.h + 2 * b}, frame, {}, 0.0f, UiAlign::Left, 0};
                if (box.rounding >= 0.0f) fr.rounding = box.rounding + b / std::max(0.01f, scale_hint);
                dl.push_back(fr);
            }
            UiColor fillc = c;
            const UiColor* tierc = nullptr;
            if (i < static_cast<int>(slots.size()) && !slots[static_cast<size_t>(i)].name.empty()) {
                const int t = slots[static_cast<size_t>(i)].tier;
                if (t >= 0 && !tiers.empty()) tierc = &tiers[static_cast<size_t>(std::min<int>(t, static_cast<int>(tiers.size()) - 1))];
            }
            if (tierc) {   // a light tint of the rarity colour
                fillc.r += (tierc->r - fillc.r) * 0.16f; fillc.g += (tierc->g - fillc.g) * 0.16f; fillc.b += (tierc->b - fillc.b) * 0.16f;
            }
            UiDrawCmd cellc{UiCmdType::Rect, r, fillc, {}, 0.0f, UiAlign::Left, 0};
            box.apply(cellc);
            cellc.drop = false;
            dl.push_back(cellc);
            if (tierc) dl.push_back({UiCmdType::Rect, UiRect{r.x, r.y + r.h * 0.92f, r.w, r.h * 0.08f}, *tierc, {}, 0.0f, UiAlign::Left, 0});
            if (i >= static_cast<int>(slots.size())) continue;
            const UiSlot& s = slots[static_cast<size_t>(i)];
            if (!s.corner.empty()) {   // the key, even on an empty slot
                const UiRect k{r.x + r.w * 0.06f, r.y + r.h * 0.02f, r.w * 0.5f, r.h * 0.3f};
                dl.push_back({UiCmdType::Text, k, UiColor{0.85f, 0.88f, 0.95f, 0.85f}, s.corner, font_size * 0.8f, UiAlign::Left, 0});
            }
            if (s.name.empty()) continue;
            if (s.shade > 0.0f) {      // a cooldown: the cell dark over what is left of it
                UiDrawCmd sh{UiCmdType::Rect, UiRect{r.x, r.y, r.w, r.h * std::min(1.0f, s.shade)}, UiColor{0, 0, 0, 0.62f}, {}, 0.0f, UiAlign::Left, 0};
                sh.rounding = box.rounding;
                dl.push_back(sh);
            }
            UiRect name = r;
            if (!s.icon.empty()) {   // a square icon at the left; the text moves over
                const float pad = r.h * 0.1f, side = r.h - 2.0f * pad - r.h * 0.08f;
                UiDrawCmd im{UiCmdType::Image, UiRect{r.x + pad, r.y + pad, side, side}, UiColor{1, 1, 1, 0.92f}, s.icon, 0.0f, UiAlign::Left, 0};
                dl.push_back(im);
                name.x += side + pad; name.w -= side + pad;
            }
            name.h = r.h * 0.6f;
            dl.push_back({UiCmdType::Text, name, UiColor{1, 1, 1, 1}, s.name, font_size, UiAlign::Center, 0});
            UiRect low = name;
            low.y = r.y + r.h * 0.6f;
            low.h = r.h * 0.36f;
            std::string tail = s.count > 1 ? "x" + std::to_string(s.count) : std::string();
            if (!s.detail.empty()) tail = tail.empty() ? s.detail : tail + "  " + s.detail;
            if (!tail.empty())
                dl.push_back({UiCmdType::Text, low, UiColor{1, 0.9f, 0.6f, 0.95f}, tail, font_size * 0.8f, UiAlign::Center, 0});
            if (!s.overlay.empty()) {
                UiDrawCmd ov{UiCmdType::Text, r, UiColor{1, 1, 1, 0.95f}, s.overlay, font_size * 1.5f, UiAlign::Center, 0};
                ov.bold = true;
                ov.shadow = true;
                dl.push_back(ov);
            }
        }
    }
    float scale_hint = 1.0f;

private:
    int hover_ = -1;
};

/// A skill tree drawn as a tree: each skill a box, a line to each skill it
/// needs; learned ones gold, ones that can be learned now bright, the rest
/// dim. Placed by each skill's `pos` (columns and rows), else by what it needs
/// (a row a step). A click on a box reports it (`on_click`, its index).
class SkillTreeView : public Widget {
public:
    std::vector<UiTreeNode> nodes;
    float font_size = 18.0f;
    float node_w = 170.0f, node_h = 62.0f;   // reference pixels
    float scale_hint = 1.0f;
    bool  root_at_bottom = true;             // row 0 at the bottom: it grows up like a tree
    UiColor learned{0.95f, 0.72f, 0.25f, 1.0f}, open{0.55f, 0.85f, 1.0f, 1.0f}, locked{0.4f, 0.43f, 0.5f, 1.0f};
    UiColor fill{0.09f, 0.12f, 0.17f, 0.96f};
    int hovered = -1, selected = -1;
    std::function<void(int)> on_click;

    SkillTreeView() { interactive = true; }
    /// Where each node is (its box's centre), as laid out now.
    std::vector<glm::vec2> centres() const {
        std::vector<glm::vec2> c(nodes.size(), glm::vec2(0.0f));
        if (nodes.empty()) return c;
        // Rows: given, else one past the deepest thing it needs.
        std::vector<float> row(nodes.size(), -1.0f), col(nodes.size(), -1.0f);
        for (size_t i = 0; i < nodes.size(); ++i) { row[i] = nodes[i].row; col[i] = nodes[i].col; }
        for (int pass = 0; pass < 32; ++pass)
            for (size_t i = 0; i < nodes.size(); ++i) {
                if (nodes[i].row >= 0.0f) continue;
                float r = 0.0f;
                for (int n : nodes[i].needs)
                    if (n >= 0 && n < static_cast<int>(nodes.size())) r = std::max(r, (row[static_cast<size_t>(n)] < 0 ? 0.0f : row[static_cast<size_t>(n)]) + 1.0f);
                row[i] = r;
            }
        // Columns not given: spread evenly in their row.
        std::unordered_map<int, int> in_row, at;
        for (size_t i = 0; i < nodes.size(); ++i) if (col[i] < 0.0f) ++in_row[static_cast<int>(row[i])];
        float maxc = 0.0f;
        for (size_t i = 0; i < nodes.size(); ++i) if (col[i] >= 0.0f) maxc = std::max(maxc, col[i]);
        for (const auto& [r, n] : in_row) maxc = std::max(maxc, static_cast<float>(n - 1));
        for (size_t i = 0; i < nodes.size(); ++i)
            if (col[i] < 0.0f) {
                const int r = static_cast<int>(row[i]);
                const int n = in_row[r], k = at[r]++;
                col[i] = n <= 1 ? maxc * 0.5f : maxc * static_cast<float>(k) / static_cast<float>(n - 1);
            }
        float c0 = 1e9f, c1 = -1e9f, r0 = 1e9f, r1 = -1e9f;
        for (size_t i = 0; i < nodes.size(); ++i) { c0 = std::min(c0, col[i]); c1 = std::max(c1, col[i]); r0 = std::min(r0, row[i]); r1 = std::max(r1, row[i]); }
        const float nw = node_w * scale_hint, nh = node_h * scale_hint;
        const float x0 = rect.x + nw * 0.5f, x1 = rect.x + rect.w - nw * 0.5f;
        const float y0 = rect.y + nh * 0.5f, y1 = rect.y + rect.h - nh * 0.5f;
        for (size_t i = 0; i < nodes.size(); ++i) {
            const float fx = c1 > c0 ? (col[i] - c0) / (c1 - c0) : 0.5f;
            float fy = r1 > r0 ? (row[i] - r0) / (r1 - r0) : 0.5f;
            if (root_at_bottom) fy = 1.0f - fy;
            c[i] = glm::vec2(x0 + (x1 - x0) * fx, y0 + (y1 - y0) * fy);
        }
        return c;
    }
    int node_at(float px, float py) const {
        const auto c = centres();
        const float hw = node_w * scale_hint * 0.5f, hh = node_h * scale_hint * 0.5f;
        for (size_t i = 0; i < c.size(); ++i)
            if (std::fabs(px - c[i].x) <= hw && std::fabs(py - c[i].y) <= hh) return static_cast<int>(i);
        return -1;
    }
    void stops(std::vector<UiRect>& out) const override {
        const float w = node_w * scale_hint, h = node_h * scale_hint;
        for (const glm::vec2& c : centres()) out.push_back({c.x - w * 0.5f, c.y - h * 0.5f, w, h});
    }
    void on_pointer(float x, float y) override { hovered = node_at(x, y); }
    void on_hover(bool h) override { if (!h) hovered = -1; }
    void on_activate() override {
        if (hovered < 0) return;
        selected = hovered;
        if (on_click) on_click(hovered);
    }
    void paint_self(UiDrawList& dl) const override {
        const auto c = centres();
        const float s = std::max(0.01f, scale_hint);
        // The lines first, under the boxes.
        for (size_t i = 0; i < nodes.size(); ++i)
            for (int n : nodes[i].needs) {
                if (n < 0 || n >= static_cast<int>(nodes.size())) continue;
                const bool lit = nodes[static_cast<size_t>(n)].state == 2;
                const UiColor lc = lit && nodes[i].state == 2 ? learned : lit ? open : UiColor{locked.r, locked.g, locked.b, 0.55f};
                const glm::vec2 a = c[static_cast<size_t>(n)], b = c[i];
                UiDrawCmd ln{UiCmdType::Line, UiRect{a.x, a.y, b.x - a.x, b.y - a.y}, lc, {}, (lit ? 4.0f : 2.5f), UiAlign::Left, 0};
                dl.push_back(ln);
            }
        const float hw = node_w * s * 0.5f, hh = node_h * s * 0.5f;
        for (size_t i = 0; i < nodes.size(); ++i) {
            const UiTreeNode& nd = nodes[i];
            const UiColor edge = nd.state == 2 ? learned : nd.state == 1 ? open : locked;
            UiDrawCmd box{UiCmdType::Rect, UiRect{c[i].x - hw, c[i].y - hh, hw * 2.0f, hh * 2.0f}, fill, {}, 0.0f, UiAlign::Left, 0};
            if (nd.state == 2) box.color = UiColor{0.22f, 0.17f, 0.07f, 0.97f};
            box.rounding = 10.0f;
            box.border = edge;
            box.border_width = static_cast<int>(i) == hovered || static_cast<int>(i) == selected ? 3.5f : 2.0f;
            box.drop = true;
            dl.push_back(box);
            UiRect name{c[i].x - hw + 4.0f * s, c[i].y - hh, hw * 2.0f - 8.0f * s, hh * 1.3f};
            UiDrawCmd t{UiCmdType::Text, name, nd.state == 0 ? UiColor{0.75f, 0.77f, 0.82f, 0.9f} : UiColor{1, 1, 1, 1}, nd.name,
                        font_size, UiAlign::Center, 0};
            t.bold = true;
            dl.push_back(t);
            const std::string tail = nd.state == 2 ? "learned" : std::to_string(nd.cost) + (nd.cost == 1 ? " point" : " points");
            UiRect low{c[i].x - hw, c[i].y + hh * 0.15f, hw * 2.0f, hh * 0.8f};
            dl.push_back({UiCmdType::Text, low, UiColor{edge.r, edge.g, edge.b, 0.95f}, tail, font_size * 0.78f, UiAlign::Center, 0});
        }
    }
};

struct UiDocument {
    std::string path;
    bool modal = false;     // frees the mouse over the game, turns game input off
    bool pause = false;     // the game stands still while it is shown
    bool cover = false;     // a full screen: documents on lower layers are not drawn while it is shown
    int  layer = 0;         // drawing order: higher on top
    Canvas canvas;
    std::unordered_map<std::string, Widget*> ids;
    std::vector<std::pair<std::string, Button*>> buttons;   // id, widget

    struct PageButton { std::string button,grid;int step; };
    std::vector<PageButton> page_buttons;
    struct TextBinding { Label* label; Button* button; std::string templ; };   // one of label / button
    struct BarBinding  { ProgressBar* bar; std::string source; float max = 0; };   // max > 0: of that, not the value's maximum
    struct EnableBinding { Button* button; std::string source; };   // enabled while the source is above 0
    struct SlotsBinding { SlotGrid* grid; std::string id, source; };
    struct TreeBinding { SkillTreeView* view; std::string id, source, prefix; };   // prefix + skill id: its click
    struct ListBinding {
        ListView* list; std::string id, source;
        std::vector<UiSlot> given;           // without a source: its lines as written, in the file or by a script
        int words = -1;                      // the state of the texts they were last filled with
    };
    std::vector<ListBinding> lists;
    std::vector<MapView*> maps;
    struct InputBinding { TextInput* input; std::string id, source; };       // source: what it shows until somebody types
    std::vector<InputBinding> inputs;
    std::vector<std::pair<TextInput*, std::string>> hints;                  // as written, with the names of texts
    std::string name;                          // what a voice calls this menu (`ui name=`); "": its largest title
    std::map<std::string, std::string> names;  // `name=`: what a voice calls a part whose text does not say it ("x")
    std::map<std::string, std::string> does;   // what a button does by itself: "buy goods" -- buy what is picked in that list
    std::vector<TextBinding> texts;
    std::vector<BarBinding>  bars;
    std::vector<EnableBinding> enables;
    std::vector<SlotsBinding>  grids;
    std::vector<TreeBinding>   trees;
    std::vector<std::string> errors;   // "line 4: unknown anchor 'middle'"
    struct Placed { Widget* widget; int line; };
    std::vector<Placed> placed;        // all of them in drawing order, and the line of the file (from 0) each one is
};

/// A live value for a binding: the number (and its maximum, for bars), or text.
struct UiValue {
    bool        found = false;
    double      value = 0.0, max = 0.0;
    std::string text;       // when not empty, what {source} shows
};
using UiLookup = std::function<UiValue(const std::string& source)>;
/// The contents of a slots grid (`bind=player.inventory`).
using UiSlotLookup = std::function<std::vector<UiSlot>(const std::string& source)>;
/// The skills of a drawn tree (`skilltree bind=<tree>`), with the player's state.
using UiTreeLookup = std::function<std::vector<UiTreeNode>(const std::string& source)>;

namespace ui_doc_detail {

// Split a line into words; key="quoted text" keeps its spaces.
inline std::vector<std::string> tokens(const std::string& line) {
    std::vector<std::string> out;
    std::string cur;
    bool quoted = false;
    for (char c : line) {
        if (c == '"') { quoted = !quoted; cur += c; continue; }
        if (!quoted && c == '#') break;
        if (!quoted && std::isspace(static_cast<unsigned char>(c))) {
            if (!cur.empty()) { out.push_back(cur); cur.clear(); }
            continue;
        }
        cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

inline std::string unquote(std::string s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    return s;
}

inline bool parse_color(const std::string& s, UiColor& c) {
    float v[4] = {1, 1, 1, 1};
    int n = 0;
    std::stringstream ss(s);
    std::string part;
    while (std::getline(ss, part, ',') && n < 4) v[n++] = static_cast<float>(std::atof(part.c_str()));
    if (n < 3) return false;
    c = UiColor{v[0], v[1], v[2], n >= 4 ? v[3] : 1.0f};
    return true;
}

inline bool anchor_point(const std::string& a, glm::vec2& p) {
    static const struct { const char* name; float x, y; } k[] = {
        {"top_left", 0, 0},      {"top", 0.5f, 0},      {"top_right", 1, 0},
        {"left", 0, 0.5f},       {"center", 0.5f, 0.5f}, {"right", 1, 0.5f},
        {"bottom_left", 0, 1},   {"bottom", 0.5f, 1},   {"bottom_right", 1, 1},
    };
    for (const auto& e : k)
        if (a == e.name) { p = {e.x, e.y}; return true; }
    return false;
}

}  // namespace ui_doc_detail

/// The looks a box can have: `radius=`, `border=r,g,b,a`, `border_width=`, `shadow=1`.
inline void parse_box_style(std::unordered_map<std::string, std::string>& kv, UiBoxStyle& s, bool shadow_is_drop) {
    if (kv.count("radius")) s.rounding = static_cast<float>(std::atof(kv["radius"].c_str()));
    if (kv.count("border") && ui_doc_detail::parse_color(kv["border"], s.border) && s.border_width <= 0.0f) s.border_width = 2.0f;
    if (kv.count("border_width")) s.border_width = static_cast<float>(std::atof(kv["border_width"].c_str()));
    if (shadow_is_drop && kv.count("shadow")) s.drop = kv["shadow"] != "0" && kv["shadow"] != "false";
}
inline bool flag_on(std::unordered_map<std::string, std::string>& kv, const char* k) {
    return kv.count(k) && kv[k] != "0" && kv[k] != "false";
}

/// Build a document from .ui text. Lines it cannot read are reported in
/// `errors` and left out; the rest still builds.
inline std::unique_ptr<UiDocument> parse_ui_document(const std::string& text, const std::string& path = {}) {
    using namespace ui_doc_detail;
    auto doc = std::make_unique<UiDocument>();
    doc->path = path;
    doc->canvas.set_reference_resolution({1920.0f, 1080.0f});
    doc->canvas.set_scale_mode(Canvas::ScaleMode::Expand);
    std::istringstream in(text);
    std::string line;
    int ln = 0;
    auto err = [&](const std::string& m) { doc->errors.push_back("line " + std::to_string(ln) + ": " + m); };
    while (std::getline(in, line)) {
        ++ln;
        const auto tk = tokens(line);
        if (tk.empty()) continue;
        const std::string& kind = tk[0];
        std::unordered_map<std::string, std::string> kv;
        std::vector<std::string> flags;
        for (size_t i = 1; i < tk.size(); ++i) {
            const size_t eq = tk[i].find('=');
            if (eq == std::string::npos) flags.push_back(tk[i]);
            else kv[tk[i].substr(0, eq)] = unquote(tk[i].substr(eq + 1));
        }
        if (kind == "ui") {
            for (const auto& f : flags) {
                if (f == "modal") doc->modal = true;
                else if (f == "pause") doc->pause = true;
                else if (f == "cover") doc->cover = true;
                else err("unknown option '" + f + "'");
            }
            if (kv.count("layer")) doc->layer = std::atoi(kv["layer"].c_str());
            doc->name = kv["name"];
            continue;
        }
        if (kind == "row") {
            const auto to = std::find_if(doc->lists.begin(), doc->lists.end(), [&](const auto& l) { return l.id == kv["list"]; });
            if (to == doc->lists.end()) err("row: no list '" + kv["list"] + "' above it");
            else to->given.push_back(ListView::read_row(kv["text"]));
            continue;
        }
        auto num = [&](const char* k, float d) { return kv.count(k) ? static_cast<float>(std::atof(kv[k].c_str())) : d; };
        auto tiers = [&](std::vector<UiColor>& to) {
            if (kv.count("tiers")) {   // tiers=r,g,b,a;r,g,b,a;...  (rarity 0, 1, ...)
                std::string list = kv["tiers"]; size_t at = 0;
                while (at <= list.size()) {
                    size_t end = list.find(';', at); if (end == std::string::npos) end = list.size();
                    UiColor c; if (parse_color(list.substr(at, end - at), c)) to.push_back(c); else err("bad tier colour in tiers=");
                    at = end + 1;
                }
            }
        };
        Widget* w = nullptr;
        if (kind == "panel") {
            UiColor c{0, 0, 0, 0.5f};
            if (kv.count("color") && !parse_color(kv["color"], c)) err("bad color '" + kv["color"] + "'");
            auto* pn = doc->canvas.root().add<Panel>(c);
            parse_box_style(kv, pn->box, true);
            w = pn;
        } else if (kind == "label") {
            UiColor c{1, 1, 1, 1};
            if (kv.count("color") && !parse_color(kv["color"], c)) err("bad color '" + kv["color"] + "'");
            const std::string al = kv.count("align") ? kv["align"] : "left";
            const UiAlign a = al == "center" ? UiAlign::Center : al == "right" ? UiAlign::Right : UiAlign::Left;
            auto* l = doc->canvas.root().add<Label>(kv["text"], num("size", 22.0f), c, a);
            l->bold = flag_on(kv, "bold");
            l->shadow = flag_on(kv, "shadow");
            l->wrap = flag_on(kv, "wrap");
            if (l->text.find('{') != std::string::npos) doc->texts.push_back({l, nullptr, l->text});
            w = l;
        } else if (kind == "button") {
            auto* b = doc->canvas.root().add<Button>(kv["text"]);
            b->font_size = num("size", 24.0f);
            if (b->text.find('{') != std::string::npos) doc->texts.push_back({nullptr, b, b->text});
            if (kv.count("color")) parse_color(kv["color"], b->color_normal);
            if (kv.count("hover")) parse_color(kv["hover"], b->color_hover);
            if (kv.count("text_color")) parse_color(kv["text_color"], b->text_color);
            parse_box_style(kv, b->box, false);
            if (kv.count("border_hover")) parse_color(kv["border_hover"], b->border_hover);
            b->bold = flag_on(kv, "bold");
            b->shadow = flag_on(kv, "shadow");
            w = b;
            for(const auto* direction:{"previous_page","next_page"})if(kv.count(direction) && kv.count("id"))
                doc->page_buttons.push_back({kv["id"],kv[direction],std::string(direction)=="next_page"?1:-1});
            if (kv.count("enabled")) doc->enables.push_back({b, kv["enabled"]});
            if (kv.count("does")) doc->does[kv["id"]] = kv["does"];
            if (kv.count("id")) doc->buttons.push_back({kv["id"], b});
            else err("a button needs an id (it is what On UI Button names)");
        } else if (kind == "bar") {
            UiColor fill{0.85f, 0.2f, 0.2f, 1.0f}, bg{0, 0, 0, 0.6f};
            if (kv.count("color") && !parse_color(kv["color"], fill)) err("bad color '" + kv["color"] + "'");
            if (kv.count("bg") && !parse_color(kv["bg"], bg)) err("bad color '" + kv["bg"] + "'");
            auto* b = doc->canvas.root().add<ProgressBar>(fill, bg);
            parse_box_style(kv, b->box, false);
            b->fraction = num("value", 1.0f);
            if (kv.count("bind")) doc->bars.push_back({b, kv["bind"], num("max", 0.0f)});
            w = b;
        } else if (kind == "slots") {
            auto* g = doc->canvas.root().add<SlotGrid>();
            g->cols = std::max(1, static_cast<int>(num("cols", 6)));
            g->rows = std::max(1, static_cast<int>(num("rows", 4)));
            g->font_size = num("size", 18.0f);
            g->pages=std::clamp(static_cast<int>(num("pages",1)),1,1000);
            if(kv.count("hover"))parse_color(kv["hover"],g->cell_hover);
            if(kv.count("selected"))parse_color(kv["selected"],g->cell_selected);
            if (kv.count("color")) parse_color(kv["color"], g->cell);
            if (kv.count("frame")) parse_color(kv["frame"], g->frame);
            tiers(g->tiers);
            g->hover_preview = num("hover_preview", 0.0f) > 0.0f;
            parse_box_style(kv, g->box, false);
            if (!kv.count("id")) err("slots need an id (it is what On UI Button names, with the cell as Index)");
            else doc->grids.push_back({g, kv["id"], kv.count("bind") ? kv["bind"] : std::string()});
            w = g;
        } else if (kind == "list") {
            auto* l = doc->canvas.root().add<ListView>();
            l->row_h = std::max(8.0f, num("row", 44.0f));
            l->font_size = num("size", 20.0f);
            l->columns = ListView::read_columns(kv["columns"]);
            l->hover_preview = flag_on(kv, "hover_preview");
            l->always_one = flag_on(kv, "first");
            for (const auto& [key, color] : {std::pair{"color", &l->back}, {"stripe", &l->stripe}, {"hover", &l->hover}, {"selected", &l->picked},
                                             {"text_color", &l->text}, {"head_color", &l->head}, {"bar_color", &l->bar}})
                if (kv.count(key) && !parse_color(kv[key], *color)) err("bad color '" + kv[key] + "'");
            tiers(l->tiers);
            parse_box_style(kv, l->box, false);
            if (!kv.count("id")) err("a list needs an id (it is what On UI Button names, with the line as Index)");
            else doc->lists.push_back({l, kv["id"], kv["bind"], {}, -1});
            if (kv.count("does")) doc->does[kv["id"]] = kv["does"] + " " + kv["id"];     // a click on a line does it
            w = l;
        } else if (kind == "input") {
            auto* t = doc->canvas.root().add<TextInput>();
            t->text = kv["text"];
            t->hint = kv["hint"];
            doc->hints.push_back({t, t->hint});
            t->max = static_cast<std::size_t>(std::clamp(num("max", 120.0f), 1.0f, 1000.0f));
            t->font_size = num("size", 22.0f);
            t->keep = flag_on(kv, "keep");
            t->closes = flag_on(kv, "closes");
            t->numbers = flag_on(kv, "numbers");
            t->focused = flag_on(kv, "focus");
            for (const auto& [key, color] : {std::pair{"color", &t->back}, {"text_color", &t->text_color}, {"hint_color", &t->hint_color}})
                if (kv.count(key) && !parse_color(kv[key], *color)) err("bad color '" + kv[key] + "'");
            parse_box_style(kv, t->box, false);
            if (kv.count("does")) doc->does[kv["id"]] = kv["does"];
            if (!kv.count("id")) err("an input needs an id (it is what On UI Button names, when Enter is pressed)");
            else doc->inputs.push_back({t, kv["id"], kv["bind"]});
            w = t;
        } else if (kind == "map") {
            auto* m = doc->canvas.root().add<MapView>();
            m->range = !kv.count("range") ? -1.0f : kv["range"] == "whole" ? 0.0f : std::max(1.0f, num("range", 60.0f));
            m->round = flag_on(kv, "round");
            m->turn  = flag_on(kv, "turn");
            m->names = flag_on(kv, "names");
            m->icon  = num("icon", 22.0f);
            m->interactive = m->range == 0.0f;
            if (kv.count("color") && !parse_color(kv["color"], m->back)) err("bad color '" + kv["color"] + "'");
            parse_box_style(kv, m->box, false);
            doc->maps.push_back(m);
            w = m;
        } else if (kind == "skilltree") {
            auto* v = doc->canvas.root().add<SkillTreeView>();
            v->font_size = num("size", 18.0f);
            v->node_w = num("node_w", 170.0f);
            v->node_h = num("node_h", 62.0f);
            if (kv.count("root") && kv["root"] == "top") v->root_at_bottom = false;
            if (kv.count("learned")) parse_color(kv["learned"], v->learned);
            if (kv.count("open")) parse_color(kv["open"], v->open);
            if (kv.count("locked")) parse_color(kv["locked"], v->locked);
            if (kv.count("color")) parse_color(kv["color"], v->fill);
            if (!kv.count("id")) err("a skilltree needs an id");
            else doc->trees.push_back({v, kv["id"], kv.count("bind") ? kv["bind"] : std::string(),
                                       kv.count("click") ? kv["click"] : std::string("learn_")});
            w = v;
        } else {
            err("unknown widget '" + kind + "' (panel, label, button, bar, slots, list, input, map, skilltree)");
            continue;
        }
        // Placement.
        const std::string anchor = kv.count("anchor") ? kv["anchor"] : "top_left";
        const float x = num("x", 0), y = num("y", 0), ww = num("w", 200), hh = num("h", 40);
        if (anchor == "fill") {
            w->set_stretch(x, y, kv.count("w") ? ww : 0.0f, kv.count("h") ? hh : 0.0f);
        } else {
            glm::vec2 a(0.0f);
            if (!anchor_point(anchor, a)) { err("unknown anchor '" + anchor + "'"); a = glm::vec2(0.0f); }
            // The widget's own matching point sits at the anchor, moved by (x, y).
            w->anchor_min = w->anchor_max = a;
            w->offset_min = {x - ww * a.x, y - hh * a.y};
            w->offset_max = {w->offset_min.x + ww, w->offset_min.y + hh};
        }
        if (kv.count("hidden")) w->visible = kv["hidden"] != "0" && kv["hidden"] != "false";
        if (kv.count("id")) doc->ids[kv["id"]] = w;
        if (kv.count("name") && kv.count("id")) doc->names[kv["id"]] = kv["name"];
        doc->placed.push_back({w, ln - 1});
    }
    return doc;
}

/// Fill {source} placeholders and bars from the game. Unknown sources show
/// as "?" (and leave a bar as it is). `words`: the game's texts, for every {text.<id>} -- in
/// the document and in what the game hands over (an item's name).
inline void refresh_ui_bindings(UiDocument& doc, const UiLookup& game_lookup, const UiSlotLookup& slot_lookup = {},
                                const UiTreeLookup& tree_lookup = {}, const TextTable& words = {}) {
    for (auto& g : doc.grids) {
        g.grid->scale_hint = doc.canvas.scale();
        if (slot_lookup && !g.source.empty()) {
            g.grid->slots = slot_lookup(g.source);
            for (auto& s : g.grid->slots)
                for (auto* t : {&s.name, &s.detail, &s.info, &s.stats}) words.fill(*t);
        }
        if (g.grid->selected >= g.grid->cols * g.grid->rows * g.grid->pages) g.grid->selected = -1;
    }
    for (auto& l : doc.lists) {
        l.list->scale_hint = doc.canvas.scale();
        const bool game = slot_lookup && !l.source.empty(), again = l.words != words.state();
        if (game) l.list->rows = slot_lookup(l.source);
        else if (again) l.list->rows = l.given;
        if (game || again)
            for (auto& s : l.list->rows) {
                for (auto* t : {&s.name, &s.detail, &s.info, &s.stats}) words.fill(*t);
                for (auto& t : s.cells) words.fill(t);
            }
        if (again)
            for (auto& c : l.list->columns) c.title = words.filled(c.title_as_written);
        l.words = words.state();
        if (l.list->selected >= static_cast<int>(l.list->rows.size())) l.list->selected = l.list->always_one ? static_cast<int>(l.list->rows.size()) - 1 : -1;
        if (l.list->always_one && l.list->selected < 0 && !l.list->rows.empty()) l.list->selected = 0;
    }
    for (auto& t : doc.trees) {
        t.view->scale_hint = doc.canvas.scale();
        if (tree_lookup && !t.source.empty()) {
            t.view->nodes = tree_lookup(t.source);
            for (auto& n : t.view->nodes) { words.fill(n.name); words.fill(n.about); }
        }
        const int n = static_cast<int>(t.view->nodes.size());
        if (t.view->selected >= n) t.view->selected = -1;
        if (t.view->hovered >= n) t.view->hovered = -1;
    }
    // {<slots id>.name / .count / .detail / .info / .index / .filled}: the selected cell.
    const auto of_slot = [](const UiSlot* s, const std::string& what) {
        UiValue v;
        v.found = true;
        if (what == "count") v.value = s ? s->count : 0;
        else if (what == "name") v.text = s && !s->name.empty() ? s->name : std::string(" ");
        else if (what == "detail") v.text = s && !s->detail.empty() ? s->detail : std::string(" ");
        else if (what == "info") v.text = s && !s->info.empty() ? s->info : std::string(" ");
        else if (what == "stats") v.text = s && !s->stats.empty() ? s->stats : std::string(" ");
        else if (what == "filled") v.value = s && !s->name.empty() ? 1 : 0;
        else if (what == "can") v.value = s && s->can ? 1 : 0;
        else if (what.rfind("can_", 0) == 0) v.value = s && std::find(s->allows.begin(), s->allows.end(), what.substr(4)) != s->allows.end() ? 1 : 0;
        else if (const int n = std::atoi(what.c_str()); n > 0) v.text = s && !ListView::cell(*s, what).empty() ? ListView::cell(*s, what) : std::string(" ");
        else v.found = false;
        return v;
    };
    const UiLookup lookup = [&](const std::string& src) {
        // {<skilltree id>.name / .about / .cost / .state / .info}: the skill under
        // the pointer, else the one picked last.
        for (const auto& t : doc.trees) {
            if (src.rfind(t.id + ".", 0) != 0) continue;
            const std::string what = src.substr(t.id.size() + 1);
            const int i = t.view->hovered >= 0 ? t.view->hovered : t.view->selected;
            const UiTreeNode* nd = i >= 0 && i < static_cast<int>(t.view->nodes.size()) ? &t.view->nodes[static_cast<size_t>(i)] : nullptr;
            UiValue v;
            v.found = true;
            if (what == "name") v.text = nd ? nd->name : std::string(" ");
            else if (what == "about") v.text = nd && !nd->about.empty() ? nd->about : std::string(" ");
            else if (what == "cost") v.value = nd ? nd->cost : 0;
            else if (what == "state") v.text = !nd ? std::string(" ") : nd->state == 2 ? engine_says("engine.skill.learned")
                                             : nd->state == 1 ? engine_says("engine.skill.click") : engine_says("engine.skill.locked");
            else if (what == "info") {
                if (!nd) v.text = engine_says("engine.skill.point_at");
                else {
                    std::string needs;
                    for (int k : nd->needs)
                        if (k >= 0 && k < static_cast<int>(t.view->nodes.size()))
                            needs += (needs.empty() ? "" : ", ") + t.view->nodes[static_cast<size_t>(k)].name;
                    v.text = nd->about + "   (" + (nd->state == 2 ? engine_says("engine.skill.is_learned")
                                                   : nd->cost == 1 ? engine_says("engine.skill.point") : engine_says("engine.skill.points", {std::to_string(nd->cost)})) +
                             (nd->state != 0 || needs.empty() ? std::string(")") : "; " + engine_says("engine.skill.needs", {needs}) + ")");
                }
            } else v.found = false;
            return v;
        }
        for (const auto& g : doc.grids) {
            if (src.rfind(g.id + ".", 0) != 0) continue;
            const std::string what = src.substr(g.id.size() + 1);
            UiValue v;
            v.found = true;
            const int i = g.grid->selected;
            const UiSlot* s = (i >= 0 && i < static_cast<int>(g.grid->slots.size())) ? &g.grid->slots[static_cast<size_t>(i)] : nullptr;
            if(what=="page")v.value=g.grid->page+1;
            else if(what=="pages")v.value=g.grid->pages;
            else if(what=="has_prev")v.value=g.grid->page>0;
            else if(what=="has_next")v.value=g.grid->page+1<g.grid->pages;
            else if (what == "index") v.value = i;
            else return of_slot(s, what);
            return v;
        }
        for (const auto& l : doc.lists) {
            if (src.rfind(l.id + ".", 0) != 0) continue;
            const std::string what = src.substr(l.id.size() + 1);
            const int i = l.list->shown();
            UiValue v;
            v.found = true;
            if (what == "index") v.value = i;
            else if (what == "rows") v.value = static_cast<double>(l.list->rows.size());
            else return of_slot(i >= 0 && i < static_cast<int>(l.list->rows.size()) ? &l.list->rows[static_cast<size_t>(i)] : nullptr, what);
            return v;
        }
        return game_lookup(src);
    };
    for (auto& [input, written] : doc.hints) input->hint = words.filled(written);
    for (auto& i : doc.inputs) {
        i.input->scale_hint = doc.canvas.scale();
        if (i.source.empty() || i.input->focused) continue;
        if (const UiValue v = lookup(i.source); v.found) i.input->set(v.text == " " ? std::string() : v.text);
    }
    for (auto& e : doc.enables) {
        const UiValue v = lookup(e.source);
        const bool want = v.found && v.value > 0.0;
        if (e.button->interactive != want) e.button->set_enabled(want);   // only on a change: keeps hover / press
    }
    for (auto& t : doc.texts) {
        std::string out;
        const std::string s = words.filled(t.templ);   // first: a text may have live values in it
        for (size_t i = 0; i < s.size();) {
            if (s[i] == '{') {
                const size_t j = s.find('}', i);
                if (j != std::string::npos) {
                    UiValue v = lookup(s.substr(i + 1, j - i - 1));
                    words.fill(v.text);
                    if (!v.found) out += "?";
                    else if (!v.text.empty()) out += v.text;
                    else {
                        char buf[32];
                        const double r = std::floor(v.value + 0.5);
                        if (std::fabs(v.value - r) < 1e-6) std::snprintf(buf, sizeof buf, "%.0f", r);
                        else std::snprintf(buf, sizeof buf, "%.1f", v.value);
                        out += buf;
                    }
                    i = j + 1;
                    continue;
                }
            }
            out += s[i++];
        }
        if (t.label) t.label->text = out;
        if (t.button) t.button->text = out;
    }
    for (auto& b : doc.bars) {
        const UiValue v = lookup(b.source);
        const double top = b.max > 0 ? double(b.max) : v.max;
        if (v.found && top > 0.0) b.bar->fraction = static_cast<float>(std::clamp(v.value / top, 0.0, 1.0));
    }
}

/// Set a widget's text (a label's or a button's). A label set this way stops
/// following its {placeholders}. False when there is no such widget.
/// A label's or button's text, set by a script: kept as it is -- or, with
/// {placeholders} in it, followed like text written in the file
/// ("{ability.firebolt.name}", "{player.Health} HP").
/// The placeholders are filled in by the next refresh_ui_bindings: until then the
/// widget keeps what it shows (never the raw "{...}"), and setting the text it
/// already follows changes nothing -- a script may set it every frame.
/// Recolour an element: a label's text, a button's text, a panel's fill.
inline bool set_ui_color(UiDocument& doc, const std::string& id, UiColor c) {
    auto it = doc.ids.find(id);
    if (it == doc.ids.end()) return false;
    if (auto* l = dynamic_cast<Label*>(it->second)) { l->color = c; return true; }
    if (auto* b = dynamic_cast<Button*>(it->second)) { b->text_color = c; return true; }
    if (auto* p = dynamic_cast<Panel*>(it->second)) { p->color = c; return true; }
    return false;
}
inline bool set_ui_text(UiDocument& doc, const std::string& id, const std::string& text) {
    auto it = doc.ids.find(id);
    if (it == doc.ids.end()) return false;
    for (auto& l : doc.lists)                                    // a list: a line each, "Potion | 3 | 25 gold"
        if (l.list == it->second) {
            if (!l.source.empty()) return false;                 // the game fills it
            l.given = ListView::read_rows(text);
            l.words = -1;
            return true;
        }
    for (auto& i : doc.inputs)
        if (i.input == it->second) { i.input->set(text); return true; }
    const size_t open = text.find('{');
    const bool live = open != std::string::npos && text.find('}', open) != std::string::npos;
    auto* l = dynamic_cast<Label*>(it->second);
    auto* b = l ? nullptr : dynamic_cast<Button*>(it->second);
    if (!l && !b) return false;
    for (size_t i = 0; i < doc.texts.size(); ++i)
        if ((l && doc.texts[i].label == l) || (b && doc.texts[i].button == b)) {
            if (live && doc.texts[i].templ == text) return true;   // followed already
            doc.texts.erase(doc.texts.begin() + static_cast<long>(i));
            break;
        }
    if (live) {
        doc.texts.push_back({l, b, text});
        return true;
    }
    (l ? l->text : b->text) = text;
    return true;
}

}  // namespace schizo::ui
