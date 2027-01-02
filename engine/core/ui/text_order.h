#pragma once

// Texts that are read from right to left (Arabic, Persian, Urdu, Hebrew), made ready for a font that
// puts one letter after the other from left to right:
//
//   - letters that join are replaced by the form they have at that place (Arabic Presentation Forms)
//   - each stretch of letters is turned round; numbers and words in Latin letters inside it are not
//   - brackets look the other way
//
// A text without such letters comes back as it is, and asking for that costs next to nothing. The
// order is the one of Unicode's annex 9 for what game texts have; marks that override it are not read.
// Vowel signs (harakat, niqqud) are left out: a font would have to place each of them.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace schizo::ui {

namespace order_detail {

inline std::vector<char32_t> letters_of(std::string_view s) {
    std::vector<char32_t> out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const std::size_t n = c < 0x80 ? 1 : c >> 5 == 0x6 ? 2 : c >> 4 == 0xE ? 3 : c >> 3 == 0x1E ? 4 : 1;
        char32_t u = n == 1 ? c : c & (0xFFu >> (n + 1));
        if (i + n > s.size()) break;
        for (std::size_t k = 1; k < n; ++k) u = u << 6 | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
        out.push_back(u);
        i += n;
    }
    return out;
}

inline void put(std::string& out, char32_t c) {
    const auto byte = [&](char32_t b) { out += static_cast<char>(static_cast<unsigned char>(b)); };
    if (c < 0x80) byte(c);
    else if (c < 0x800) byte(0xC0 | c >> 6), byte(0x80 | (c & 0x3F));
    else if (c < 0x10000) byte(0xE0 | c >> 12), byte(0x80 | (c >> 6 & 0x3F)), byte(0x80 | (c & 0x3F));
    else byte(0xF0 | c >> 18), byte(0x80 | (c >> 12 & 0x3F)), byte(0x80 | (c >> 6 & 0x3F)), byte(0x80 | (c & 0x3F));
}

inline bool is_digit(char32_t c) { return (c >= '0' && c <= '9') || (c >= 0x660 && c <= 0x669) || (c >= 0x6F0 && c <= 0x6F9); }
inline bool is_mark(char32_t c) { return (c >= 0x591 && c <= 0x5C7 && c != 0x5BE && c != 0x5C0 && c != 0x5C3 && c != 0x5C6) || (c >= 0x64B && c <= 0x65F) || c == 0x670; }
inline bool goes_left(char32_t c) {
    return !is_digit(c) && ((c >= 0x590 && c <= 0x8FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFE));
}
/// A letter that is read from left to right, and not a blank or a sign, which go by what is around them.
inline bool goes_right(char32_t c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && !goes_left(c) && !is_digit(c) && !(c >= 0x2000 && c <= 0x2BFF) && !(c >= 0x3000 && c <= 0x3004));
}

/// The first of the forms of a letter (alone, last, first, middle), and how many it has.
struct Forms { char32_t letter, first; int count; };
inline const Forms* forms_of(char32_t c) {
    static constexpr Forms kForms[] = {
        {0x621, 0xFE80, 1}, {0x622, 0xFE81, 2}, {0x623, 0xFE83, 2}, {0x624, 0xFE85, 2}, {0x625, 0xFE87, 2}, {0x626, 0xFE89, 4},
        {0x627, 0xFE8D, 2}, {0x628, 0xFE8F, 4}, {0x629, 0xFE93, 2}, {0x62A, 0xFE95, 4}, {0x62B, 0xFE99, 4}, {0x62C, 0xFE9D, 4},
        {0x62D, 0xFEA1, 4}, {0x62E, 0xFEA5, 4}, {0x62F, 0xFEA9, 2}, {0x630, 0xFEAB, 2}, {0x631, 0xFEAD, 2}, {0x632, 0xFEAF, 2},
        {0x633, 0xFEB1, 4}, {0x634, 0xFEB5, 4}, {0x635, 0xFEB9, 4}, {0x636, 0xFEBD, 4}, {0x637, 0xFEC1, 4}, {0x638, 0xFEC5, 4},
        {0x639, 0xFEC9, 4}, {0x63A, 0xFECD, 4}, {0x641, 0xFED1, 4}, {0x642, 0xFED5, 4}, {0x643, 0xFED9, 4}, {0x644, 0xFEDD, 4},
        {0x645, 0xFEE1, 4}, {0x646, 0xFEE5, 4}, {0x647, 0xFEE9, 4}, {0x648, 0xFEED, 2}, {0x649, 0xFEEF, 2}, {0x64A, 0xFEF1, 4},
        {0x679, 0xFB66, 4}, {0x67E, 0xFB56, 4}, {0x686, 0xFB7A, 4}, {0x688, 0xFB88, 2}, {0x691, 0xFB8C, 2}, {0x698, 0xFB8A, 2},
        {0x6A9, 0xFB8E, 4}, {0x6AF, 0xFB92, 4}, {0x6BA, 0xFB9E, 2}, {0x6BE, 0xFBAA, 4}, {0x6C1, 0xFBA6, 4}, {0x6CC, 0xFBFC, 4},
        {0x6D2, 0xFBAE, 2},
    };
    const auto* at = std::lower_bound(std::begin(kForms), std::end(kForms), c, [](const Forms& f, char32_t x) { return f.letter < x; });
    return at != std::end(kForms) && at->letter == c ? at : nullptr;
}

inline void join(std::vector<char32_t>& s) {
    constexpr char32_t kStretch = 0x640;      // the line that lengthens a word joins on both sides
    s.erase(std::remove_if(s.begin(), s.end(), is_mark), s.end());
    const auto to_next = [](char32_t c) { const Forms* f = forms_of(c); return c == kStretch || (f && f->count == 4); };
    const auto to_last = [](char32_t c) { const Forms* f = forms_of(c); return c == kStretch || (f && f->count >= 2); };
    std::vector<char32_t> out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        const Forms* f = forms_of(s[i]);
        if (!f) { out.push_back(s[i]); continue; }
        const bool before = i > 0 && to_next(s[i - 1]) && f->count >= 2;
        if (s[i] == 0x644 && i + 1 < s.size()) {      // lam and alef are one letter
            const char32_t n = s[i + 1];
            const char32_t both = n == 0x622 ? 0xFEF5 : n == 0x623 ? 0xFEF7 : n == 0x625 ? 0xFEF9 : n == 0x627 ? 0xFEFB : 0;
            if (both) { out.push_back(both + (before ? 1 : 0)); ++i; continue; }
        }
        const bool after = f->count == 4 && i + 1 < s.size() && to_last(s[i + 1]);
        out.push_back(f->first + static_cast<char32_t>(before ? (after ? 3 : 1) : (after ? 2 : 0)));
    }
    s = std::move(out);
}

inline char32_t mirrored(char32_t c) {
    switch (c) {
        case '(': return ')';   case ')': return '(';
        case '[': return ']';   case ']': return '[';
        case '{': return '}';   case '}': return '{';
        case '<': return '>';   case '>': return '<';
        case 0xAB: return 0xBB; case 0xBB: return 0xAB;
        default: return c;
    }
}

}  // namespace order_detail

/// Whether a text has letters that are read from right to left.
inline bool has_right_to_left(std::string_view s) {
    for (std::size_t i = 0; i + 1 < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0xD6) continue;                                             // (all of them begin at 0xD6)
        if (c <= 0xDF) { if (c >= 0xD6) return true; continue; }
        if (c == 0xE0 && (static_cast<unsigned char>(s[i + 1]) & 0xE0) == 0xA0) return true;
        if (c == 0xEF && i + 2 < s.size()) {
            const char32_t u = 0xF000u | (static_cast<char32_t>(static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) | (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            if (order_detail::goes_left(u)) return true;
        }
    }
    return false;
}

/// Whether a text begins on the right: its first letter says so.
inline bool begins_right(std::string_view s) {
    if (!has_right_to_left(s)) return false;
    for (const char32_t c : order_detail::letters_of(s)) {
        if (order_detail::goes_left(c)) return true;
        if (order_detail::goes_right(c)) return false;
    }
    return false;
}

/// One line as it is drawn from left to right. `from_right`: what the whole text is, of which this is a part.
inline std::string drawn_order(std::string_view line, bool from_right) {
    using namespace order_detail;
    if (!has_right_to_left(line) && !from_right) return std::string(line);
    std::vector<char32_t> s = letters_of(line);
    join(s);
    const std::size_t n = s.size();
    enum : std::uint8_t { Neutral, Right, Left, Number };      // Right: read from left to right
    std::vector<std::uint8_t> is(n, Neutral), level(n, from_right ? 1 : 0);
    for (std::size_t i = 0; i < n; ++i) is[i] = goes_left(s[i]) ? Left : goes_right(s[i]) ? Right : is_digit(s[i]) ? Number : Neutral;
    // What belongs to a number: 1,000.5  12:30  -5  50%  $3
    for (std::size_t i = 0; i < n; ++i) {
        if (is[i] != Neutral) continue;
        const bool before = i > 0 && is[i - 1] == Number, after = i + 1 < n && is_digit(s[i + 1]);
        const char32_t c = s[i];
        if (before && after && (c == '.' || c == ',' || c == ':' || c == '/' || c == 0x66B || c == 0x66C)) is[i] = Number;
        else if ((before && (c == '%' || c == 0x66A || c == 0x20AC || c == '$')) || (after && !before && (c == '-' || c == '+' || c == '$' || c == 0x20AC || c == '#'))) is[i] = Number;
    }
    // A number after Latin letters is one of them.
    for (std::size_t i = 0, last = from_right ? Left : Right; i < n; ++i) {
        if (is[i] == Left || is[i] == Right) last = is[i];
        else if (is[i] == Number && last == Right) is[i] = Right;
    }
    for (std::size_t i = 0; i < n; ++i) {
        if (is[i] != Neutral) continue;
        std::size_t end = i;
        while (end < n && is[end] == Neutral) ++end;
        const int whole = from_right ? Left : Right;
        const auto side = [&](std::uint8_t k) -> int { return k == Right ? Right : Left; };
        const int a = i > 0 ? side(is[i - 1]) : whole, b = end < n ? side(is[end]) : whole;
        std::fill(is.begin() + static_cast<std::ptrdiff_t>(i), is.begin() + static_cast<std::ptrdiff_t>(end), static_cast<std::uint8_t>(a == b ? a : whole));
        i = end - 1;
    }
    for (std::size_t i = 0; i < n; ++i) level[i] = is[i] == Left ? 1 : is[i] == Number ? 2 : from_right ? 2 : 0;
    for (std::size_t i = 0; i < n; ++i) if (level[i] == 1) s[i] = mirrored(s[i]);
    for (int l = 2; l >= 1; --l)
        for (std::size_t i = 0; i < n; ++i) {
            if (level[i] < l) continue;
            std::size_t end = i;
            while (end < n && level[end] >= l) ++end;
            std::reverse(s.begin() + static_cast<std::ptrdiff_t>(i), s.begin() + static_cast<std::ptrdiff_t>(end));
            std::reverse(level.begin() + static_cast<std::ptrdiff_t>(i), level.begin() + static_cast<std::ptrdiff_t>(end));
            i = end;
        }
    std::string out;
    out.reserve(line.size());
    for (const char32_t c : s) put(out, c);
    return out;
}

/// Chinese, Japanese and Korean go on in the next line after any sign, but these do not begin one.
inline bool breaks_before(char32_t c) {
    const bool wide = (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF) || (c >= 0x20000 && c <= 0x3FFFF);
    if (!wide) return false;
    constexpr char32_t kNever[] = {0x3001, 0x3002, 0x3005, 0x3009, 0x300B, 0x300D, 0x300F, 0x3011, 0x3015, 0x3041, 0x3043, 0x3045, 0x3047, 0x3049, 0x3063, 0x3083, 0x3085, 0x3087,
                                   0x30A1, 0x30A3, 0x30A5, 0x30A7, 0x30A9, 0x30C3, 0x30E3, 0x30E5, 0x30E7, 0x30FB, 0x30FC, 0xFF01, 0xFF09, 0xFF0C, 0xFF0E, 0xFF1A, 0xFF1B, 0xFF1F, 0xFF5D};
    return !std::binary_search(std::begin(kNever), std::end(kNever), c);
}

}  // namespace schizo::ui
