#pragma once

// ============================================================================
// A square map with another number of values a side: the ground of a terrain
// that gets more cells or fewer, and a data file made for another number.
// ============================================================================

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace schizo::scene {

/// The side of the square that `count` values make, 0 when they make none.
inline int square_side(std::size_t count) {
    const auto side = static_cast<std::size_t>(std::llround(std::sqrt(static_cast<double>(count))));
    return side * side == count ? static_cast<int>(side) : 0;
}

/// Heights, `from` a side, as `to` a side. The corners stay the corners. Where a new point lies
/// on an old one it has exactly its height, between them it lies on the slope from one to the next.
inline std::vector<float> fit_points(const std::vector<float>& v, int from, int to) {
    if (from == to || from < 1 || to < 1) return v;
    struct At { int low, high; float share; };        // of the higher one
    std::vector<At> at(static_cast<std::size_t>(to));
    for (int i = 0; i < to; ++i) {
        // In whole numbers, so that every eighth of eight times as many is not nearly the old one.
        const std::int64_t steps = std::max(1, to - 1), p = static_cast<std::int64_t>(i) * (from - 1);
        const int low = static_cast<int>(p / steps);
        at[static_cast<std::size_t>(i)] = {low, std::min(low + 1, from - 1), static_cast<float>(static_cast<double>(p % steps) / static_cast<double>(steps))};
    }
    std::vector<float> out(static_cast<std::size_t>(to) * to);
    float* put = out.data();
    for (const At& z : at) {
        const float* a = v.data() + static_cast<std::size_t>(z.low) * from;
        const float* b = v.data() + static_cast<std::size_t>(z.high) * from;
        for (const At& x : at) {
            const float near_row = a[x.low] + (a[x.high] - a[x.low]) * x.share;
            const float far_row  = b[x.low] + (b[x.high] - b[x.low]) * x.share;
            *put++ = near_row + (far_row - near_row) * z.share;
        }
    }
    return out;
}

/// Cells of `channels` bytes, `from` a side, as `to` a side: a cell gets what was at its middle.
inline std::vector<std::uint8_t> fit_cells(const std::vector<std::uint8_t>& v, int from, int to, int channels = 1) {
    if (from == to || from < 1 || to < 1) return v;
    std::vector<std::size_t> at(static_cast<std::size_t>(to));
    for (int i = 0; i < to; ++i) at[static_cast<std::size_t>(i)] = static_cast<std::size_t>((2 * static_cast<std::int64_t>(i) + 1) * from / (2 * static_cast<std::int64_t>(to)));
    std::vector<std::uint8_t> out(static_cast<std::size_t>(to) * to * channels);
    std::uint8_t* put = out.data();
    for (const std::size_t z : at)
        for (const std::size_t x : at) {
            const std::uint8_t* cell = v.data() + (z * from + x) * channels;
            put = std::copy(cell, cell + channels, put);
        }
    return out;
}

/// Holes, a byte for each cell, `from` a side, as `to` a side. With more cells they are as large
/// as they were. With fewer a cell is open where any part of it was: no cave must lose its way in.
inline std::vector<std::uint8_t> fit_holes(const std::vector<std::uint8_t>& v, int from, int to) {
    if (from < 1 || to >= from) return fit_cells(v, from, to);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(to) * to, 0);
    const auto at = [&](int i) { return static_cast<std::size_t>((2 * static_cast<std::int64_t>(i) + 1) * to / (2 * static_cast<std::int64_t>(from))); };
    const std::uint8_t* open = v.data();
    for (int z = 0; z < from; ++z)
        for (int x = 0; x < from; ++x)
            if (*open++) out[at(z) * to + at(x)] = 1;
    return out;
}

}  // namespace schizo::scene
