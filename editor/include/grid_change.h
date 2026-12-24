#pragma once

// ============================================================================
// What has changed in a square grid: the heights of a terrain, its holes, the paint on
// it. An undo step keeps the smallest rectangle that has every change in it, as it was
// and as it is. A grid can have many megabytes, and a brush touches a small part of it.
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace schizo::editor {

template <class T>
struct GridChange {
    int            side = 0, each = 1;             // cells per side of the grid, values per cell
    int            x = 0, z = 0, w = 0, h = 0;     // the rectangle
    std::vector<T> before, after;

    bool empty() const { return w == 0; }

    /// Nothing when the two are not grids of this size.
    static GridChange between(const std::vector<T>& was, const std::vector<T>& is, int side, int each = 1) {
        GridChange out;
        out.side = side;
        out.each = each;
        const std::size_t row = static_cast<std::size_t>(side) * static_cast<std::size_t>(each);
        if (was.size() != is.size() || is.size() != row * static_cast<std::size_t>(side)) return out;
        int x0 = side, x1 = -1, z0 = side, z1 = -1;
        for (int z = 0; z < side; ++z) {
            const auto a = was.begin() + static_cast<std::ptrdiff_t>(row) * z, b = is.begin() + static_cast<std::ptrdiff_t>(row) * z;
            const auto first = std::mismatch(a, a + static_cast<std::ptrdiff_t>(row), b).first;
            if (first == a + static_cast<std::ptrdiff_t>(row)) continue;
            auto last = static_cast<std::ptrdiff_t>(row) - 1;
            while (a[last] == b[last]) --last;
            x0 = std::min(x0, static_cast<int>((first - a) / each));
            x1 = std::max(x1, static_cast<int>(last / each));
            z0 = std::min(z0, z);
            z1 = z;
        }
        if (x1 < 0) return out;
        out.x = x0;
        out.z = z0;
        out.w = x1 - x0 + 1;
        out.h = z1 - z0 + 1;
        for (auto [from, to] : {std::pair{&was, &out.before}, std::pair{&is, &out.after}}) {
            to->reserve(static_cast<std::size_t>(out.w) * static_cast<std::size_t>(out.h) * static_cast<std::size_t>(each));
            for (int r = 0; r < out.h; ++r) {
                const auto begin = from->begin() + static_cast<std::ptrdiff_t>(out.at(r));
                to->insert(to->end(), begin, begin + static_cast<std::ptrdiff_t>(out.w) * each);
            }
        }
        return out;
    }

    /// The rectangle as it was, or as it is after the change. False when there is none, or
    /// when the grid has another size by now: then it stays as it is.
    bool put(std::vector<T>& grid, bool changed) const {
        if (empty() || grid.size() != static_cast<std::size_t>(side) * static_cast<std::size_t>(side) * static_cast<std::size_t>(each)) return false;
        const std::vector<T>& from = changed ? after : before;
        const std::ptrdiff_t  row  = static_cast<std::ptrdiff_t>(w) * each;
        for (int r = 0; r < h; ++r)
            std::copy_n(from.begin() + row * r, row, grid.begin() + static_cast<std::ptrdiff_t>(at(r)));
        return true;
    }

private:
    // Where the rectangle's row begins in the grid.
    std::size_t at(int r) const { return (static_cast<std::size_t>(z + r) * static_cast<std::size_t>(side) + static_cast<std::size_t>(x)) * static_cast<std::size_t>(each); }
};

}  // namespace schizo::editor
