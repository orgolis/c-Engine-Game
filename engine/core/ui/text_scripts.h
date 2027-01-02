#pragma once

// Which kinds of letters a text has, so that a font for them is loaded when one is needed
// (editor/src/game_fonts.cpp) and not before: those for Chinese alone take 20 MB.

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace schizo::ui {

enum Script : std::uint32_t {
    kScriptHan    = 1u << 0,     // Chinese, and what Japanese and Korean took from it
    kScriptKana   = 1u << 1,     // Japanese
    kScriptHangul = 1u << 2,     // Korean
    kScriptThai   = 1u << 3,
    kScriptIndian = 1u << 4,     // Devanagari and its relatives
};

/// A bit for each of them. Letters the usual font has (Latin, Greek, Cyrillic, Hebrew, Arabic) have none.
inline std::uint32_t scripts_in(std::string_view s) {
    std::uint32_t out = 0;
    for (std::size_t i = 0; i + 2 < s.size();) {
        const auto a = static_cast<unsigned char>(s[i]);
        if (a < 0xE0) { ++i; continue; }                                  // one or two bytes: all below U+0800
        if (a >= 0xF0) {                                                  // four: the rare Chinese ones from U+20000 on
            if (a == 0xF0 && static_cast<unsigned char>(s[i + 1]) >= 0xA0) out |= kScriptHan;
            i += 4;
            continue;
        }
        const unsigned c = (a & 0x0Fu) << 12 | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6 | (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
        i += 3;
        if (c >= 0x0900 && c < 0x0E00) out |= kScriptIndian;
        else if (c >= 0x0E00 && c < 0x0E80) out |= kScriptThai;
        else if ((c >= 0x3040 && c < 0x3100) || (c >= 0x31F0 && c < 0x3200) || (c >= 0xFF66 && c < 0xFFA0)) out |= kScriptKana;
        else if ((c >= 0x1100 && c < 0x1200) || (c >= 0x3130 && c < 0x3190) || (c >= 0xAC00 && c < 0xD7B0)) out |= kScriptHangul;
        else if ((c >= 0x2E80 && c < 0x3040) || (c >= 0x3100 && c < 0xA000) || (c >= 0xF900 && c < 0xFB00) || (c >= 0xFF00 && c < 0xFFEF)) out |= kScriptHan;
    }
    return out;
}

}  // namespace schizo::ui
