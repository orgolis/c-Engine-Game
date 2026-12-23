#pragma once

// ============================================================================
// Numbers in text files that read back exactly.
//
// A stream writes six digits and a float needs up to nine: an object 12 km from
// the origin came back 22 mm off. After exact_numbers(out) every float goes into
// `out` with the fewest digits that give the same float again. So 0.1 is still
// "0.1", and a number that came out of a six-digit file goes back unchanged.
//
// Read a number with read_float() or with sscanf's %f. std::stof throws for one
// below 1e-38, and that stopped a whole scene from loading. std::stod rounds a
// second time on the way to a float.
// ============================================================================

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <locale>
#include <ostream>
#include <string>

namespace gws::assets {

namespace detail {

template <class Number>
char* fewest_digits(char* at, char* end, Number v) {
    // 100000 and not 1e+05: people read these files too.
    const double size = std::fabs(static_cast<double>(v));
    const bool plain = size == 0.0 || (size >= 1e-5 && size < 1e9);
    return std::to_chars(at, end, v, plain ? std::chars_format::fixed : std::chars_format::general).ptr;
}

class ExactNumbers : public std::num_put<char> {
protected:
    // operator<<(float) hands its number over as a double.
    iter_type do_put(iter_type out, std::ios_base& io, char fill, double v) const override {
        if ((io.flags() & std::ios_base::floatfield) != std::ios_base::fmtflags{} || io.precision() != 6 || io.width() != 0)
            return std::num_put<char>::do_put(out, io, fill, v);   // the writer asked for a form of its own
        char text[64];
        const float f = static_cast<float>(v);
        const char* end = static_cast<double>(f) == v ? fewest_digits(text, std::end(text), f)
                                                      : fewest_digits(text, std::end(text), v);
        return std::copy(static_cast<const char*>(text), end, out);
    }
};

}  // namespace detail

/// Floats written to `out` from here on read back exactly.
inline void exact_numbers(std::ostream& out) {
    static const std::locale exact(std::locale::classic(), new detail::ExactNumbers);   // the locale owns it
    out.imbue(exact);
}

/// `v` as text that reads back exactly.
inline std::string float_text(float v) {
    char text[64];
    return std::string(text, detail::fewest_digits(text, std::end(text), v));
}

/// Reads the number at the start of `text`. False, and `out` as it was, where there is none.
inline bool read_float(const char* text, float& out) {
    char* end = nullptr;
    const float v = std::strtof(text, &end);
    if (end == text) return false;
    out = v;
    return true;
}
inline bool read_float(const std::string& text, float& out) { return read_float(text.c_str(), out); }

}  // namespace gws::assets
