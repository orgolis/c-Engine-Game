#include "game_fonts.h"

#include <imgui.h>
#include <spdlog/spdlog.h>

#include <cstdint>
#include <initializer_list>
#include <string>
#include <system_error>

namespace schizo::editor {

namespace {

/// The font beside the usual one that is bold (imgui_vulkan.cpp names it).
ImFont* bold_face() {
    for (ImFont* f : ImGui::GetIO().Fonts->Fonts)
        if (f && std::string(f->GetDebugName()).rfind("UiBold", 0) == 0) return f;
    return nullptr;
}

/// The first file of these that is there, added to `into`'s letters.
bool add_letters(ImFont* into, std::initializer_list<const char*> files) {
    if (!into) return false;
    for (const char* file : files) {
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file, ec)) continue;
        ImFontConfig c;
        c.MergeMode = true;
        c.DstFont = into;
        if (ImGui::GetIO().Fonts->AddFontFromFileTTF(file, into->LegacySize, &c)) {
            spdlog::info("[fonts] letters from {}", file);
            return true;
        }
    }
    return false;
}

/// One kind of letters for one face; false: this system has no font with them.
bool add_script(ImFont* face, bool bold, ui::Script script, const std::string& language) {
#ifdef _WIN32
    #define GWS_FONT(name) "C:\\Windows\\Fonts\\" name
    const bool taiwan = language.rfind("zh-Hant", 0) == 0 || language.rfind("zh-TW", 0) == 0 || language.rfind("zh-HK", 0) == 0;
    switch (script) {
    case ui::kScriptHan:
        if (taiwan) return bold ? add_letters(face, {GWS_FONT("msjhbd.ttc"), GWS_FONT("msjh.ttc")}) : add_letters(face, {GWS_FONT("msjh.ttc")});
        return bold ? add_letters(face, {GWS_FONT("msyhbd.ttc"), GWS_FONT("msyh.ttc"), GWS_FONT("simsun.ttc")}) : add_letters(face, {GWS_FONT("msyh.ttc"), GWS_FONT("simsun.ttc")});
    case ui::kScriptKana:
        return bold ? add_letters(face, {GWS_FONT("YuGothB.ttc"), GWS_FONT("msgothic.ttc")}) : add_letters(face, {GWS_FONT("YuGothM.ttc"), GWS_FONT("msgothic.ttc")});
    case ui::kScriptHangul:
        return bold ? add_letters(face, {GWS_FONT("malgunbd.ttf"), GWS_FONT("malgun.ttf")}) : add_letters(face, {GWS_FONT("malgun.ttf")});
    case ui::kScriptThai:
        return bold ? add_letters(face, {GWS_FONT("LeelaUIb.ttf"), GWS_FONT("LeelawUI.ttf"), GWS_FONT("tahomabd.ttf")}) : add_letters(face, {GWS_FONT("LeelawUI.ttf"), GWS_FONT("tahoma.ttf")});
    case ui::kScriptIndian:
        return add_letters(face, {GWS_FONT("Nirmala.ttc"), GWS_FONT("Nirmala.ttf")});
    }
    #undef GWS_FONT
#else
    (void)language;
    switch (script) {
    case ui::kScriptHan: case ui::kScriptKana: case ui::kScriptHangul:
        return bold ? add_letters(face, {"/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Bold.ttc", "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Bold.ttc"})
                      : add_letters(face, {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
                                           "/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc"});
    case ui::kScriptThai:
        return add_letters(face, {"/usr/share/fonts/truetype/noto/NotoSansThai-Regular.ttf", "/usr/share/fonts/noto/NotoSansThai-Regular.ttf"});
    case ui::kScriptIndian:
        return add_letters(face, {"/usr/share/fonts/truetype/noto/NotoSansDevanagari-Regular.ttf", "/usr/share/fonts/noto/NotoSansDevanagari-Regular.ttf"});
    }
#endif
    return false;
}

/// The kinds that were looked for already, for the editor's two faces and the project's own two.
std::uint32_t g_loaded[4] = {};

}  // namespace

void load_missing_letters(const std::string& language) {
    const std::uint32_t seen = ui_scripts_seen();
    if (!seen) return;
    ImFont* faces[4] = {ImGui::GetIO().FontDefault, nullptr, ui_own_font(false), ui_own_font(true)};
    for (int i = 0; i < 4; ++i) {
        std::uint32_t missing = seen & ~g_loaded[i];
        if (!missing) continue;
        if (i == 1) faces[1] = bold_face();
        if (!faces[i]) continue;
        g_loaded[i] |= missing;
        // The first font that has a letter gives it: what Japanese shares with Chinese looks Japanese in a
        // Japanese game, and Korean the same way.
        const auto take = [&](ui::Script s) {
            if (!(missing & s)) return;
            missing &= ~static_cast<std::uint32_t>(s);
            if (!add_script(faces[i], i % 2 == 1, s, language) && i == 0) spdlog::warn("[fonts] this system has no font for some of the letters in the game's texts");
        };
        if (language.rfind("ko", 0) == 0) take(ui::kScriptHangul);
        if (language.rfind("zh", 0) != 0) take(ui::kScriptKana);
        for (const auto s : {ui::kScriptHan, ui::kScriptKana, ui::kScriptHangul, ui::kScriptThai, ui::kScriptIndian}) take(s);
    }
}

void open_game_fonts(const std::filesystem::path& project_dir) {
    auto& fonts = *ImGui::GetIO().Fonts;
    for (const bool bold : {false, true}) {
        ImFont*& own = ui_own_font(bold);
        if (own) { fonts.RemoveFont(own); own = nullptr; }
        const auto file = project_dir / "assets" / "fonts" / (bold ? "ui_bold.ttf" : "ui.ttf");
        std::error_code ec;
        if (project_dir.empty() || !std::filesystem::is_regular_file(file, ec)) continue;
        const ImFont* usual = ImGui::GetIO().FontDefault;
        const float size = usual ? usual->LegacySize : 15.5f;
        const auto  path = file.u8string();                 // (ImGui opens UTF-8 paths on Windows)
        own = fonts.AddFontFromFileTTF(reinterpret_cast<const char*>(path.c_str()), size);
        if (!own) { spdlog::warn("[fonts] {} could not be read", file.string()); continue; }
        // What it does not have comes from the usual one.
        ImFont* other = bold ? bold_face() : ImGui::GetIO().FontDefault;
        if (other && !other->Sources.empty() && other->Sources[0]->FontData) {
            ImFontConfig c;
            c.MergeMode = true;
            c.DstFont = own;
            c.FontDataOwnedByAtlas = false;
            fonts.AddFontFromMemoryTTF(other->Sources[0]->FontData, other->Sources[0]->FontDataSize, size, &c);
        }
        spdlog::info("[fonts] the game's own: {}", file.string());
    }
    g_loaded[2] = g_loaded[3] = 0;       // a new face has none of the letters yet
}

}  // namespace schizo::editor
