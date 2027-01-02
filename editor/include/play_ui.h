#pragma once

// ============================================================================
// PlayUi -- the project's UI documents (.ui files) in Play.
// ============================================================================
//
// Scripts show and hide documents (Show UI / Hide UI), set their text (Set UI
// Text) and hear their buttons (On UI Button). This draws the shown ones over
// the game view in layer order, keeps their {placeholders} and bars live, and
// while a `modal` one is shown hands it the mouse: the cursor is free over
// the game and its buttons work. A `pause` document stands the game still.
//
// Live values a document can read (UiLookup, filled by main each frame):
//   player.<Attribute>   current value (bars: of its maximum)
//   player.ammo          rounds in the magazine
//   player.reserve       rounds in reserve
//   player.weapon        the weapon's name
//   flag.<key>           a world flag
//   time                 seconds of play
//   text.<id>            a line of the project's texts (game_texts.h)
//
// With a gamepad the pointer goes from one button (or cell) to the next: `pad`,
// filled each frame by play_controls.cpp.
//
// The format is ui/ui_document.h (checked by tools/uidoc_check).

#include "play_input.h"
#include "game_texts.h"
#include "ui/ui_document.h"
#include "play_map.h"
#include "ui_text.h"

#include <cstring>
#include <imgui.h>
#include <imgui_internal.h>      // ImTextCharFromUtf8

#include <algorithm>
#include <climits>
#include <cstdint>
#include <functional>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace schizo::editor {

class PlayUi {
public:
    /// Show a document (read fresh from its file). False, with a reason, when
    /// it cannot be read; lines it could not read are reported but the rest shows.
    bool show(const std::string& path, std::string* error = nullptr) {
        const std::string key = norm(path);
        if (find(key)) return true;
        std::ifstream f(path, std::ios::binary);
        std::stringstream ss;
        if (f) ss << f.rdbuf();
        else if (built_in) ss << built_in(key);
        if (ss.str().empty()) {
            if (error) *error = "cannot open UI document '" + path + "'";
            return false;
        }
        auto doc = schizo::ui::parse_ui_document(ss.str(), key);
        if (error && !doc->errors.empty()) {
            *error = path + ": " + doc->errors.front() + (doc->errors.size() > 1 ? " (and more)" : "");
        }
        for (auto& [id, b] : doc->buttons) {
            const std::string bid = id;
            const auto does = doc->does.find(id);
            b->on_click = [this, bid, d = doc.get(), what = does != doc->does.end() ? does->second : std::string()] {
                clicks_.push_back({bid, -1});
                if (what.empty()) return;
                std::istringstream in(what);
                std::string verb, list;
                in >> verb >> list;
                if (verb == "close") { deeds_.push_back({verb, d->path}); return; }
                if (list.empty()) { deeds_.push_back({verb, {}}); return; }
                for (const auto& i : d->inputs) if (i.id == list) { deeds_.push_back({verb, i.input->text}); return; }
                for (const auto& l : d->lists)
                    if (l.id == list && l.list->selected >= 0 && l.list->selected < static_cast<int>(l.list->rows.size()))
                        deeds_.push_back({verb, l.list->rows[static_cast<size_t>(l.list->selected)].id});
            };
        }
        for(const auto& pager:doc->page_buttons)
            for(const auto& grid:doc->grids)if(grid.id==pager.grid)
                for(auto& [id,button]:doc->buttons)if(id==pager.button)
                    button->on_click=[this,grid=grid.grid,step=pager.step,id=pager.button]{
                        grid->change_page(step);clicks_.push_back({id,-1});
                    };
        for (auto& g : doc->grids) {
            const std::string gid = g.id;
            g.grid->on_click = [this, gid](int cell) { clicks_.push_back({gid, cell}); };
        }
        for (auto& l : doc->lists) {
            const std::string lid = l.id;
            const auto does = doc->does.find(lid);
            l.list->on_click = [this, lid, view = l.list, verb = does != doc->does.end() ? does->second.substr(0, does->second.find(' ')) : std::string()](int row) {
                clicks_.push_back({lid, row});
                if (!verb.empty() && row >= 0 && row < static_cast<int>(view->rows.size()) && view->rows[static_cast<size_t>(row)].can)
                    deeds_.push_back({verb, view->rows[static_cast<size_t>(row)].id});
            };
        }
        for (auto* m : doc->maps) m->on_click = [this](glm::vec2 at) { map_clicks_.push_back(at); };
        // A skill tree's box: the click its game rules hear for that skill
        // (`learn_<skill>` -- what a Learn button of its own would send).
        for (auto& t : doc->trees) {
            auto* view = t.view;
            const std::string prefix = t.prefix;
            view->on_click = [this, view, prefix](int i) {
                if (i >= 0 && i < static_cast<int>(view->nodes.size())) clicks_.push_back({prefix + view->nodes[static_cast<size_t>(i)].id, -1});
            };
        }
        docs_.push_back(std::move(doc));
        std::stable_sort(docs_.begin(), docs_.end(), [](const auto& a, const auto& b) { return a->layer < b->layer; });
        return true;
    }
    void hide(const std::string& path) {
        const std::string key = norm(path);
        docs_.erase(std::remove_if(docs_.begin(), docs_.end(), [&](const auto& d) { return d->path == key; }), docs_.end());
    }
    bool shown(const std::string& path) const { return find(norm(path)) != nullptr; }
    /// Its file was changed while it is shown: it is read again.
    void reread(const std::string& file) {
        const auto utf8 = [](const std::string& p) { return std::filesystem::path(std::u8string(p.begin(), p.end())); };
        for (const auto& d : docs_) {
            std::error_code ec;
            if (!std::filesystem::equivalent(utf8(d->path), utf8(file), ec)) continue;
            const std::string path = d->path;
            hide(path);
            show(path);
            return;
        }
    }
    void set_visible(const std::string& path, const std::string& id, bool visible) {
        if (auto* d = find(norm(path)))
            if (auto it = d->ids.find(id); it != d->ids.end()) it->second->visible = visible;
    }
    bool set_color(const std::string& path, const std::string& id, const float rgba[4]) {
        auto* d = find(norm(path));
        return d && rgba && schizo::ui::set_ui_color(*d, id, {rgba[0], rgba[1], rgba[2], rgba[3]});
    }
    bool set_text(const std::string& path, const std::string& id, const std::string& text) {
        auto* d = find(norm(path));
        return d && schizo::ui::set_ui_text(*d, id, text);
    }
    /// Stop: nothing stays shown, nothing stays paused or asked for.
    void reset() {
        docs_.clear();
        clicks_.clear();
        deeds_.clear();
        map_clicks_.clear();
        script_pause = false;
        quit_requested = false;
    }

    bool modal() const {
        for (const auto& d : docs_) if (d->modal) return true;
        return false;
    }
    bool pauses() const {
        if (script_pause) return true;
        for (const auto& d : docs_) if (d->pause) return true;
        return false;
    }
    bool empty() const { return docs_.empty(); }

    /// Fill the live values (call once a frame, where the game is at hand).
    void refresh(const schizo::ui::UiLookup& lookup, const schizo::ui::UiSlotLookup& slots = {},
                 const schizo::ui::UiTreeLookup& trees = {}) {
        for (auto& d : docs_) schizo::ui::refresh_ui_bindings(*d, lookup, slots, trees, game_texts().table());
    }
    /// Does a shown document show this live value (a grid bound to it, or
    /// {it} in a text)? The game's own HUD steps back for what a document
    /// shows itself (the ability bar, the rounds left).
    bool binds(const std::string& source, const std::string& besides = {}) const {
        for (const auto& d : docs_) {
            if (!besides.empty() && d->path == norm(besides)) continue;
            for (const auto& g : d->grids) if (g.source == source) return true;
            for (const auto& l : d->lists) if (l.source == source) return true;
            for (const auto& t : d->texts) if (game_texts().shown(t.templ).find("{" + source) != std::string::npos) return true;
        }
        return false;
    }
    /// The selected cell of a slots grid, or line of a list, in a shown document (-1: none).
    int selected(const std::string& path, const std::string& id) const {
        const auto* d = find(norm(path));
        if (!d) return -1;
        for (const auto& g : d->grids) if (g.id == id) return g.grid->shown();
        for (const auto& l : d->lists) if (l.id == id) return l.list->shown();
        return -1;
    }
    /// A click on a line of a shown list, what it `does` included (tests).
    bool click_line(const std::string& id, int line) {
        if (!pick(id, line)) return false;
        for (auto& d : docs_)
            for (auto& l : d->lists)
                if (l.id == id && l.list->on_click) { l.list->on_click(line); return true; }
        return false;
    }
    /// Pick a cell of a shown slots grid, as a click on it would (tests).
    bool pick(const std::string& id, int cell) {
        for (auto& d : docs_)
            for (auto& l : d->lists)
                if (l.id == id) { l.list->selected = cell; l.list->show(cell); return true; }
        for (auto& d : docs_)
            for (auto& g : d->grids)
                if (g.id == id) { g.grid->selected = cell; return true; }
        return false;
    }

    /// Press a button as a click would (what it `does` included).
    bool press(const std::string& id) {
        for (auto& d : docs_)
            for (auto& [name, button] : d->buttons)
                if (name == id && button->on_click) { button->on_click(); return true; }
        return false;
    }

    /// Somebody types into a text field: the keys are letters now.
    bool typing() const { return typed_into() != nullptr; }
    /// What stands in a text field, a label or on a button of a shown document.
    std::string text_of(const std::string& path, const std::string& id) const {
        const auto* d = find(norm(path));
        const auto it = d ? d->ids.find(id) : decltype(d->ids.find(id)){};
        if (!d || it == d->ids.end()) return {};
        if (const auto* i = dynamic_cast<const schizo::ui::TextInput*>(it->second)) return i->text;
        if (const auto* l = dynamic_cast<const schizo::ui::Label*>(it->second)) return l->text;
        if (const auto* b = dynamic_cast<const schizo::ui::Button*>(it->second)) return b->text;
        return {};
    }

    /// The topmost menu, for a voice that reads: its file and what it is called.
    std::pair<std::string, std::string> menu_name() const {
        const schizo::ui::UiDocument* top = topmost();
        if (!top) return {};
        if (!top->name.empty()) return {top->path, game_texts().shown(top->name)};
        const schizo::ui::Label* title = nullptr;
        for (const auto& t : top->texts) if (t.label && t.label->visible && (!title || t.label->font_size > title->font_size)) title = t.label;
        return {top->path, title ? title->text : std::string()};
    }
    /// What the pointer or the gamepad is on in the topmost menu, in words. "": nothing.
    std::string spoken() const {
        using namespace schizo::ui;
        const UiDocument* top = topmost();
        const Widget* w = top ? top->canvas.hovered() : nullptr;
        if (!w) return {};
        std::string name;
        for (const auto& [id, widget] : top->ids) if (widget == w) if (const auto n = top->names.find(id); n != top->names.end()) name = game_texts().shown(n->second);
        const auto add = [&](const std::string& more) { if (!more.empty() && more != " ") name += (name.empty() ? "" : ", ") + more; };
        if (const auto* b = dynamic_cast<const Button*>(w)) { if (name.empty()) name = b->text; }
        else if (const auto* i = dynamic_cast<const TextInput*>(w)) { if (name.empty()) name = i->hint; add(i->text); }
        else if (const auto* l = dynamic_cast<const ListView*>(w)) {
            if (l->pointed() < 0) return {};
            const UiSlot& row = l->rows[static_cast<std::size_t>(l->pointed())];
            name.clear();
            if (l->columns.empty()) { add(row.name); if (row.count > 1) add(std::to_string(row.count)); add(row.detail); }
            else for (const auto& c : l->columns) if (const std::string v = ListView::cell(row, c.what); !v.empty() && v != "-") add(c.what == "name" || c.title.empty() ? v : c.title + " " + v);
            add(row.info);
        } else if (const auto* g = dynamic_cast<const SlotGrid*>(w)) {
            const int at = g->pointed();
            if (at < 0) return {};
            name.clear();
            if (at >= static_cast<int>(g->slots.size()) || g->slots[static_cast<std::size_t>(at)].name.empty()) return game_texts().shown(engine_says("engine.read.empty"));
            const UiSlot& s = g->slots[static_cast<std::size_t>(at)];
            add(s.name); if (s.count > 1) add(std::to_string(s.count)); add(s.detail); add(s.info);
        } else if (const auto* t = dynamic_cast<const SkillTreeView*>(w)) {
            if (t->hovered < 0 || t->hovered >= static_cast<int>(t->nodes.size())) return {};
            const UiTreeNode& n = t->nodes[static_cast<std::size_t>(t->hovered)];
            add(n.name);
            add(game_texts().shown(engine_says(n.state == 2 ? "engine.skill.learned" : n.state == 1 ? "engine.skill.click" : "engine.skill.locked")));
            add(n.about);
        }
        return name;
    }

    /// Lay out over the view [vmin, vmax], take the mouse when `pointer` (a
    /// modal document is shown and the cursor is over the view), and draw.
    void frame(ImDrawList* out, ImVec2 vmin, ImVec2 vmax, bool pointer) {
        const float w = vmax.x - vmin.x, h = vmax.y - vmin.y;
        if (w < 2.0f || h < 2.0f) return;
        // Only the top modal document hears the mouse (a HUD underneath does not).
        schizo::ui::UiDocument* top_modal = nullptr;
        for (auto& d : docs_) if (d->modal) top_modal = d.get();
        // A `cover` document hides the ones under it (they stay shown and keep their texts).
        int covered_below = INT_MIN;
        for (auto& d : docs_) if (d->cover) covered_below = std::max(covered_below, d->layer);
        const PlayInput::Menus& in = play_input().read_menus(vmin.x, vmin.y, w, h);
        pointer = play_input().is(playtest::TapeFrame::OverView, pointer);
        last_vmin_ = vmin;
        out->PushClipRect(vmin, vmax, true);
        for (auto& d : docs_) {
            d->canvas.layout(in.view_w, in.view_h);
            for (auto& l : d->lists) { l.list->text_scale = larger; l.list->tick(seconds); }
            if (pad.on && d.get() == top_modal) {
                d->canvas.pointer_step(pad.step, pad_at_ != d->path);
                pad_at_ = d->path;
                if (pad.press) d->canvas.pointer_button(true);
                if (pad.release) d->canvas.pointer_button(false);
            } else if (pointer && d.get() == top_modal) {
                d->canvas.pointer_move(in.x, in.y);
                d->canvas.pointer_wheel(in.wheel);
                if (in.keys & playtest::TapeFrame::Click) d->canvas.pointer_button(true);
                if (in.keys & playtest::TapeFrame::Release) d->canvas.pointer_button(false);
            }
            if (d->layer >= covered_below) draw(d->canvas.paint(), d->canvas.scale(), out, vmin, larger);
        }
        type(top_modal, in);
        if (!pad.on || !top_modal) pad_at_.clear();
        pad.press = pad.release = false;
        pad.step = glm::vec2(0.0f);
        out->PopClipRect();
    }

    float larger = 1.0f;                      // the player's text size
    float seconds = 0.0f;                     // how long this frame is, for what moves in a document

    /// The gamepad in a menu, this frame.
    struct PadStep {
        bool      on = false;                 // it works the menu, not the mouse
        glm::vec2 step{0.0f};                 // one place further (right and down positive)
        bool      press = false, release = false;
    } pad;

    /// Buttons and grid cells clicked since the last call: (id, cell or -1).
    /// What buttons with `does` ask for since the last call: "buy" and the id of what is picked; "close" and the document.
    struct Deed { std::string what, id; };
    /// Clicks on a whole map: from its middle, 1 at its nearer edge.
    std::vector<glm::vec2> take_map_clicks() { return std::exchange(map_clicks_, {}); }
    /// A shown document has a map in it, leaving these two aside.
    bool has_map(const std::string& besides, const std::string& and_this) const {
        for (const auto& d : docs_) if (!d->maps.empty() && d->path != norm(besides) && d->path != norm(and_this)) return true;
        return false;
    }
    std::vector<Deed> take_deeds() { return std::exchange(deeds_, {}); }
    /// The engine's own document where the project has no file ("": none).
    std::string (*built_in)(const std::string& path) = nullptr;
    std::vector<std::pair<std::string, int>> take_clicks() { return std::exchange(clicks_, {}); }

    /// What was entered into a text field last (On UI Button tells which).
    const std::string& entered() const { return entered_; }

    bool script_pause = false;     // Pause Game from a script
    bool quit_requested = false;   // Quit Game from a script

private:
    static std::string norm(const std::string& p) {
        return std::filesystem::path(p).lexically_normal().generic_string();
    }
    schizo::ui::UiDocument* find(const std::string& key) const {
        for (const auto& d : docs_) if (d->path == key) return d.get();
        return nullptr;
    }
    const schizo::ui::UiDocument* topmost() const {
        const schizo::ui::UiDocument* top = nullptr;
        for (const auto& d : docs_) if (d->modal) top = d.get();
        return top;
    }
    const schizo::ui::TextInput* typed_into() const {
        const schizo::ui::UiDocument* top = nullptr;
        for (const auto& d : docs_) if (d->modal) top = d.get();
        if (top) for (const auto& i : top->inputs) if (i.input->focused) return i.input;
        return nullptr;
    }
    /// The keyboard, for the text fields of the topmost modal document.
    void type(schizo::ui::UiDocument* top, const PlayInput::Menus& in) {
        using Key = playtest::TapeFrame;
        if (!top || top->inputs.empty()) { typing_in_.clear(); return; }
        auto& all = top->inputs;
        for (auto& i : all)
            if (std::exchange(i.input->clicked, false)) for (auto& o : all) o.input->focused = &o == &i;
        const auto it = std::find_if(all.begin(), all.end(), [](const auto& i) { return i.input->focused; });
        if (it == all.end()) { typing_in_.clear(); return; }
        if ((in.keys & Key::Click) && top->canvas.hovered() != it->input) { it->input->focused = false; return; }
        auto& field = *it->input;
        field.caret = std::fmod(ImGui::GetTime(), 1.0) < 0.6;
        // The key that opened it is not its first letter, nor the Enter that ends it.
        const std::string here = top->path + "#" + it->id;
        if (typing_in_ != here) {
            typing_in_ = here;
            typing_held_ = true;
            return;
        }
        const bool enter = (in.keys & Key::Enter) != 0;
        if (typing_held_ && enter) return;
        typing_held_ = false;
        if (in.keys & Key::Escape) {
            field.focused = false;
            if (field.closes) hide(top->path);
            return;
        }
        if (enter) {
            const std::string id = it->id, said = field.text, path = top->path;
            const auto does = top->does.find(id);
            clicks_.push_back({id, -1});
            if (does != top->does.end()) deeds_.push_back({does->second, said});
            entered_ = said;
            if (!field.keep) field.text.clear();
            typing_held_ = true;
            if (field.keep) field.focused = false;
            if (field.closes) hide(path);
            return;
        }
        if ((in.keys & Key::Tab) && all.size() > 1) {
            field.focused = false;
            all[static_cast<std::size_t>(it - all.begin() + 1) % all.size()].input->focused = true;
            return;
        }
        if (in.keys & Key::Erase) field.erase();
        for (const std::uint32_t u : in.typed) field.type(u);      // (pasted ones too)
    }
    std::string typing_in_;        // the document and field that has the keyboard
    bool        typing_held_ = false;
    static ImU32 col(const schizo::ui::UiColor& c) {
        auto b = [](float v) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        return hud32(b(c.r), b(c.g), b(c.b), b(c.a));
    }

public:
    /// Draws what a canvas painted, from `o` on (the designer shows a document without Play).
    static void draw(const schizo::ui::UiDrawList& dl, float scale, ImDrawList* out, ImVec2 o, float larger = 1.0f) {
        for (const auto& c : dl) {
            const ImVec2 mn(o.x + c.rect.x, o.y + c.rect.y), mx(mn.x + c.rect.w, mn.y + c.rect.h);
            if (c.type == schizo::ui::UiCmdType::Rect) {
                const float r = (c.rounding >= 0.0f ? c.rounding : 4.0f) * scale;
                if (c.drop) {   // a soft shadow: a few widening, fading layers below and to the right
                    for (int i = 3; i >= 1; --i) {
                        const float g = static_cast<float>(i) * 3.0f * scale;
                        out->AddRectFilled(ImVec2(mn.x - g * 0.5f, mn.y + g * 0.3f), ImVec2(mx.x + g * 0.5f, mx.y + g),
                                           IM_COL32(0, 0, 0, static_cast<int>(26.0f * c.color.a)), r + g);
                    }
                }
                if (c.color.a > 0.0f) out->AddRectFilled(mn, mx, col(c.color), r);
                if (c.border_width > 0.0f && c.border.a > 0.0f) {
                    const float bw = std::max(1.0f, c.border_width * scale);
                    out->AddRect(ImVec2(mn.x + bw * 0.5f, mn.y + bw * 0.5f), ImVec2(mx.x - bw * 0.5f, mx.y - bw * 0.5f), col(c.border),
                                 std::max(0.0f, r - bw * 0.5f), 0, bw);
                }
            } else if (c.type == schizo::ui::UiCmdType::Image) {
                // An image: a texture id, else a project path resolved (and cached) by the host.
                void* tex = c.texture ? reinterpret_cast<void*>(c.texture) : (ui_image_source() && !c.text.empty() ? ui_image_source()(c.text) : nullptr);
                if (tex) out->AddImage((ImTextureID)(intptr_t)tex, mn, mx, ImVec2(0, 0), ImVec2(1, 1), col(c.color));
            } else if (c.type == schizo::ui::UiCmdType::Map) {
                if (ui_map_source()) ui_map_source()(out, mn, mx, c, scale);
            } else if (c.type == schizo::ui::UiCmdType::Line) {
                out->AddLine(mn, mx, col(c.color), std::max(1.0f, c.font_size * scale));
            } else if (c.type == schizo::ui::UiCmdType::Clip) {
                out->PushClipRect(mn, mx, true);
            } else if (c.type == schizo::ui::UiCmdType::Unclip) {
                out->PopClipRect();
            } else if (c.type == schizo::ui::UiCmdType::Text && !c.text.empty()) {
                const UiText t = UiText::fitted(c.text, std::max(6.0f, c.font_size * scale), larger, c.bold, c.wrap, c.rect.w, c.rect.h);
                const float size = t.size();
                float x = mn.x;
                if (c.align == schizo::ui::UiAlign::Center) x = mn.x + (c.rect.w - t.extent.x) * 0.5f;
                else if (c.align == schizo::ui::UiAlign::Right || (t.from_right && (c.wrap || c.cut))) x = mx.x - t.extent.x;
                if (c.cut) x = std::max(x, mn.x);          // too long: its beginning is seen
                const float y = c.wrap ? mn.y : mn.y + (c.rect.h - t.extent.y) * 0.5f;
                const ImVec4 edge(mn.x, mn.y, mx.x, mx.y);
                const ImVec4* clip = c.cut ? &edge : nullptr;
                if (c.shadow) {
                    const float d = std::max(1.0f, size * 0.06f);
                    t.draw(out, ImVec2(x + d, y + d), IM_COL32(0, 0, 0, static_cast<int>(170.0f * c.color.a)), c.align, clip, true);
                }
                t.draw(out, ImVec2(x, y), col(c.color), c.align, clip);
            }
        }
    }

private:
    std::vector<std::unique_ptr<schizo::ui::UiDocument>> docs_;
    ImVec2 last_vmin_{0.0f, 0.0f};
    std::string pad_at_;   // the document the gamepad is in

public:
    /// Where an element of a shown document is on the screen (its middle), as last
    /// laid out -- the topmost document that has it (tests point the mouse there).
    bool element_center(const std::string& id, ImVec2& out) const {
        for (auto it = docs_.rbegin(); it != docs_.rend(); ++it) {
            auto f = (*it)->ids.find(id);
            if (f == (*it)->ids.end() || !f->second) continue;
            const auto& r = f->second->rect;
            out = ImVec2(last_vmin_.x + r.x + r.w * 0.5f, last_vmin_.y + r.y + r.h * 0.5f);
            return true;
        }
        return false;
    }
    std::vector<std::pair<std::string, int>> clicks_;
    std::vector<glm::vec2> map_clicks_;
    std::vector<Deed> deeds_;
    std::string entered_;
};

/// The one in Play (scripts reach it through the script API).
inline PlayUi& play_ui() { static PlayUi u; return u; }

}  // namespace schizo::editor
