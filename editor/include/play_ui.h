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
//
// With a gamepad the pointer goes from one button (or cell) to the next: `pad`,
// filled each frame by play_controls.cpp.
//
// The format is ui/ui_document.h (checked by tools/uidoc_check).

#include "ui/ui_document.h"

#include <imgui.h>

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
#include <utility>
#include <vector>

namespace schizo::editor {

/// Whether the window encodes to sRGB as it is written (an sRGB swapchain).
/// Then colours meant as they look -- a UI document's, the game HUD's -- are
/// handed over linear, or they would be encoded twice and come out pale.
inline bool& ui_output_srgb() { static bool v = false; return v; }

/// A colour as it should look (0..255 per channel) for the game's overlays.
inline ImU32 hud32(int r, int g, int b, int a = 255) {
    if (!ui_output_srgb()) return IM_COL32(r, g, b, a);
    auto lin = [](int v) {
        const float c = std::clamp(v, 0, 255) / 255.0f;
        const float l = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        return static_cast<int>(l * 255.0f + 0.5f);
    };
    return IM_COL32(lin(r), lin(g), lin(b), a);
}

class PlayUi {
public:
    /// Show a document (read fresh from its file). False, with a reason, when
    /// it cannot be read; lines it could not read are reported but the rest shows.
    bool show(const std::string& path, std::string* error = nullptr) {
        const std::string key = norm(path);
        if (find(key)) return true;
        std::ifstream f(path, std::ios::binary);
        if (!f) {
            if (error) *error = "cannot open UI document '" + path + "'";
            return false;
        }
        std::stringstream ss;
        ss << f.rdbuf();
        auto doc = schizo::ui::parse_ui_document(ss.str(), key);
        if (error && !doc->errors.empty()) {
            *error = path + ": " + doc->errors.front() + (doc->errors.size() > 1 ? " (and more)" : "");
        }
        for (auto& [id, b] : doc->buttons) {
            const std::string bid = id;
            b->on_click = [this, bid] { clicks_.push_back({bid, -1}); };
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
        for (auto& d : docs_) schizo::ui::refresh_ui_bindings(*d, lookup, slots, trees);
    }
    /// Does a shown document show this live value (a grid bound to it, or
    /// {it} in a text)? The game's own HUD steps back for what a document
    /// shows itself (the ability bar, the rounds left).
    bool binds(const std::string& source) const {
        for (const auto& d : docs_) {
            for (const auto& g : d->grids) if (g.source == source) return true;
            for (const auto& t : d->texts) if (t.templ.find("{" + source) != std::string::npos) return true;
        }
        return false;
    }
    /// The selected cell of a slots grid in a shown document (-1: none).
    int selected(const std::string& path, const std::string& id) const {
        const auto* d = find(norm(path));
        if (!d) return -1;
        for (const auto& g : d->grids) if (g.id == id) return g.grid->shown();
        return -1;
    }
    /// Pick a cell of a shown slots grid, as a click on it would (tests).
    bool pick(const std::string& id, int cell) {
        for (auto& d : docs_)
            for (auto& g : d->grids)
                if (g.id == id) { g.grid->selected = cell; return true; }
        return false;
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
        const ImGuiIO& io = ImGui::GetIO();
        last_vmin_ = vmin;
        out->PushClipRect(vmin, vmax, true);
        for (auto& d : docs_) {
            d->canvas.layout(w, h);
            if (pad.on && d.get() == top_modal) {
                d->canvas.pointer_step(pad.step, pad_at_ != d->path);
                pad_at_ = d->path;
                if (pad.press) d->canvas.pointer_button(true);
                if (pad.release) d->canvas.pointer_button(false);
            } else if (pointer && d.get() == top_modal) {
                d->canvas.pointer_move(io.MousePos.x - vmin.x, io.MousePos.y - vmin.y);
                if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) d->canvas.pointer_button(true);
                if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) d->canvas.pointer_button(false);
            }
            if (d->layer >= covered_below) draw(d->canvas.paint(), d->canvas.scale(), out, vmin);
        }
        if (!pad.on || !top_modal) pad_at_.clear();
        pad.press = pad.release = false;
        pad.step = glm::vec2(0.0f);
        out->PopClipRect();
    }

    /// The gamepad in a menu, this frame.
    struct PadStep {
        bool      on = false;                 // it works the menu, not the mouse
        glm::vec2 step{0.0f};                 // one place further (right and down positive)
        bool      press = false, release = false;
    } pad;

    /// Buttons and grid cells clicked since the last call: (id, cell or -1).
    std::vector<std::pair<std::string, int>> take_clicks() { return std::exchange(clicks_, {}); }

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
    static ImU32 col(const schizo::ui::UiColor& c) {
        auto b = [](float v) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
        return hud32(b(c.r), b(c.g), b(c.b), b(c.a));
    }
    /// The bold face loaded beside the regular one (imgui_vulkan.cpp names it "UiBold"); else the regular.
    static ImFont* bold_font() {
        static ImFont* bold = [] {
            ImFontAtlas* atlas = ImGui::GetIO().Fonts;
            for (ImFont* f : atlas->Fonts)
                if (f && std::string(f->GetDebugName()).rfind("UiBold", 0) == 0) return f;
            return static_cast<ImFont*>(nullptr);
        }();
        return bold ? bold : ImGui::GetFont();
    }
public:
    /// The host turns an image path into a drawable texture (null: not drawn).
    static std::function<void*(const std::string&)>& image_source() { static std::function<void*(const std::string&)> f; return f; }
private:
    static void draw(const schizo::ui::UiDrawList& dl, float scale, ImDrawList* out, ImVec2 o) {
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
                void* tex = c.texture ? reinterpret_cast<void*>(c.texture) : (image_source() && !c.text.empty() ? image_source()(c.text) : nullptr);
                if (tex) out->AddImage((ImTextureID)(intptr_t)tex, mn, mx, ImVec2(0, 0), ImVec2(1, 1), col(c.color));
            } else if (c.type == schizo::ui::UiCmdType::Line) {
                out->AddLine(mn, mx, col(c.color), std::max(1.0f, c.font_size * scale));
            } else if (c.type == schizo::ui::UiCmdType::Text && !c.text.empty()) {
                ImFont* font = c.bold ? bold_font() : ImGui::GetFont();
                const float size = std::max(6.0f, c.font_size * scale);
                const ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, c.text.c_str());
                float x = mn.x;
                if (c.align == schizo::ui::UiAlign::Center) x = mn.x + (c.rect.w - ts.x) * 0.5f;
                else if (c.align == schizo::ui::UiAlign::Right) x = mx.x - ts.x;
                const float y = mn.y + (c.rect.h - ts.y) * 0.5f;
                if (c.shadow) {
                    const float d = std::max(1.0f, size * 0.06f);
                    out->AddText(font, size, ImVec2(x + d, y + d), IM_COL32(0, 0, 0, static_cast<int>(170.0f * c.color.a)), c.text.c_str());
                }
                out->AddText(font, size, ImVec2(x, y), col(c.color), c.text.c_str());
            }
        }
    }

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
};

/// The one in Play (scripts reach it through the script API).
inline PlayUi& play_ui() { static PlayUi u; return u; }

}  // namespace schizo::editor
