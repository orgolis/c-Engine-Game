#pragma once

// Draws a text of the game with its marks (ui/rich_text.h): the UI documents, the message across the
// view, the prompts. A text without marks goes to ImGui as it is.

#include "game_fonts.h"
#include "ui/color_help.h"
#include "ui/rich_text.h"

#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace schizo::editor {

/// Whether the window encodes to sRGB as it is written (an sRGB swapchain).
/// Then colours meant as they look -- a UI document's, the game HUD's -- are
/// handed over linear, or they would be encoded twice and come out pale.
inline bool& ui_output_srgb() { static bool v = false; return v; }

/// A colour as it should look (0..255 per channel) for the game's overlays.
inline ImU32 hud32(int r, int g, int b, int a = 255) {
    if (schizo::ui::color_help() != schizo::ui::ColorHelp::Off) {
        float c[3] = {static_cast<float>(r) / 255.0f, static_cast<float>(g) / 255.0f, static_cast<float>(b) / 255.0f};
        schizo::ui::help_color(schizo::ui::color_help(), c[0], c[1], c[2]);
        r = static_cast<int>(c[0] * 255.0f + 0.5f), g = static_cast<int>(c[1] * 255.0f + 0.5f), b = static_cast<int>(c[2] * 255.0f + 0.5f);
    }
    if (!ui_output_srgb()) return IM_COL32(r, g, b, a);
    auto lin = [](int v) {
        const float c = std::clamp(v, 0, 255) / 255.0f;
        const float l = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        return static_cast<int>(l * 255.0f + 0.5f);
    };
    return IM_COL32(lin(r), lin(g), lin(b), a);
}

/// The host turns an image path into a drawable texture (null: not drawn).
inline std::function<void*(const std::string&)>& ui_image_source() { static std::function<void*(const std::string&)> f; return f; }

/// The project's own face (game_fonts.h), or the bold one loaded beside the regular one (imgui_vulkan.cpp
/// names it "UiBold"); else the regular.
inline ImFont* ui_font(bool bold) {
    if (ImFont* own = ui_own_font(bold) ? ui_own_font(bold) : ui_own_font(false)) return own;
    static ImFont* face = [] {
        for (ImFont* f : ImGui::GetIO().Fonts->Fonts)
            if (f && std::string(f->GetDebugName()).rfind("UiBold", 0) == 0) return f;
        return static_cast<ImFont*>(nullptr);
    }();
    return bold && face ? face : ImGui::GetFont();
}

/// A text made ready: how large it is, then drawn.
class UiText {
public:
    /// `width` > 0: the line goes on below where it gets wider.
    UiText(const std::string& text, float size, bool bold = false, float width = 0.0f) : text_(text), size_(size), bold_(bold) {
        ui_note_letters(text);
        const bool leftwards = schizo::ui::has_right_to_left(text);
        from_right = leftwards && schizo::ui::begins_right(text);
        if (width <= 0.0f && !schizo::ui::is_rich(text) && !leftwards) {
            extent = ui_font(bold)->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
            return;
        }
        lines_ = schizo::ui::lay_out(text, size, bold, width, [](const std::string& s, float px, bool b) {
            return ui_font(b)->CalcTextSizeA(px, FLT_MAX, 0.0f, s.c_str()).x;
        });
        for (const auto& l : lines_) { extent.x = std::max(extent.x, l.w); extent.y += l.h; }
    }
    /// `at`: its top left; `align` places shorter lines within it. `clip` (x0, y0, x1, y1) cuts it off. `shadow`: all of it in `color`.
    void draw(ImDrawList* out, ImVec2 at, ImU32 color, schizo::ui::UiAlign align = schizo::ui::UiAlign::Left, const ImVec4* clip = nullptr,
              bool shadow = false) const {
        if (lines_.empty()) {
            out->AddText(ui_font(bold_), size_, at, color, text_.c_str(), nullptr, 0.0f, clip);
            return;
        }
        if (from_right && align == schizo::ui::UiAlign::Left) align = schizo::ui::UiAlign::Right;
        const int alpha = static_cast<int>(color >> IM_COL32_A_SHIFT & 0xFF);
        for (const auto& l : lines_) {
            const float x = at.x + (align == schizo::ui::UiAlign::Left ? 0.0f : (extent.x - l.w) * (align == schizo::ui::UiAlign::Center ? 0.5f : 1.0f));
            for (const auto& p : l.pieces) {
                const ImVec2 a(x + p.x, at.y + (l.h - p.size) * (p.icon ? 0.5f : 0.8f));   // letters of all sizes on one line
                if (p.icon) {
                    void* image = shadow || !ui_image_source() ? nullptr : ui_image_source()(p.text);
                    if (image && (!clip || a.x + p.w <= clip->z)) out->AddImage((ImTextureID)(intptr_t)image, a, ImVec2(a.x + p.w, a.y + p.size), ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, alpha));
                    continue;
                }
                const auto b = [](float v) { return static_cast<int>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
                const ImU32 c = p.own_color && !shadow ? hud32(b(p.color.r), b(p.color.g), b(p.color.b), static_cast<int>(p.color.a * static_cast<float>(alpha))) : color;
                out->AddText(ui_font(p.bold), p.size, a, c, p.text.c_str(), nullptr, 0.0f, clip);
            }
            at.y += l.h;
        }
    }
    ImVec2 extent{0.0f, 0.0f};
    bool   from_right = false;        // Arabic, Hebrew: where a text begins on the left, this one belongs on the right

    /// Letters `larger` times as big, as far as they stay within `w` x `h`; never smaller than `size`.
    static UiText fitted(const std::string& text, float size, float larger, bool bold, bool wrap, float w, float h) {
        UiText t(text, std::max(size, size * larger), bold, wrap ? w : 0.0f);
        for (int i = 0; i < 8 && t.size_ > size && (t.extent.x > w + 0.5f || t.extent.y > h + 0.5f); ++i) {
            const float by = wrap ? 0.92f : std::min({0.98f, w / std::max(1.0f, t.extent.x), h / std::max(1.0f, t.extent.y)});
            t = UiText(text, i == 7 ? size : std::max(size, t.size_ * by), bold, wrap ? w : 0.0f);
        }
        return t;
    }
    float size() const { return size_; }

private:
    std::string text_;
    float       size_;
    bool        bold_;
    std::vector<schizo::ui::TextLine> lines_;
};

}  // namespace schizo::editor
