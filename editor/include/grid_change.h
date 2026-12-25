#pragma once

// ============================================================================
// What has changed in a square grid: the heights of a terrain, its holes, the paint on
// it. A grid can have hundreds of megabytes, and a brush touches a small part of it. So
// an undo step keeps parts of 64 x 64 cells, and of each the rectangle that has changed.
//
// GridBefore is for a stroke: told where the brush goes next, it keeps how it is there.
// No copy of the whole grid is made at any time, neither when the button goes down nor
// while it is held.
// ============================================================================

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <unordered_map>
#include <utility>
#include <vector>

namespace schizo::editor {

inline constexpr int kGridPart = 64;

template <class T>
class GridChange {
public:
    struct Part {
        int            x = 0, z = 0, w = 0, h = 0;     // the rectangle
        std::vector<T> before, after;
    };

    GridChange() = default;
    GridChange(int side, int each) : side_(side), each_(each) {}

    bool empty() const { return parts_.empty(); }
    const std::vector<Part>& parts() const { return parts_; }
    std::size_t bytes() const {
        std::size_t n = 0;
        for (const Part& p : parts_) n += sizeof(Part) + (p.before.capacity() + p.after.capacity()) * sizeof(T);
        return n;
    }

    /// Nothing when the two are not grids of this size (`side` cells a side, `each` values a cell).
    static GridChange between(const std::vector<T>& was, const std::vector<T>& is, int side, int each = 1) {
        GridChange out(side, each);
        if (was.size() != is.size() || !out.fits(is)) return out;
        for (int z = 0; z < side; z += kGridPart)
            for (int x = 0; x < side; x += kGridPart) {
                const int w = std::min(kGridPart, side - x), h = std::min(kGridPart, side - z);
                out.add(x, z, w, h, was.data() + out.at(x, z), out.row(), is);
            }
        return out;
    }

    /// Every rectangle as it was, or as it is after the change; `touched` is told of each. False
    /// when there is none, or when the grid has another size by now: then it stays as it is.
    template <class Touched>
    bool put(std::vector<T>& grid, bool changed, Touched&& touched) const {
        if (empty() || !fits(grid)) return false;
        for (const Part& p : parts_) {
            const std::vector<T>& from = changed ? p.after : p.before;
            const std::ptrdiff_t  row  = static_cast<std::ptrdiff_t>(p.w) * each_;
            for (int r = 0; r < p.h; ++r) std::copy_n(from.begin() + row * r, row, grid.begin() + static_cast<std::ptrdiff_t>(at(p.x, p.z + r)));
            touched(p);
        }
        return true;
    }
    bool put(std::vector<T>& grid, bool changed) const { return put(grid, changed, [](const Part&) {}); }

private:
    template <class> friend class GridBefore;

    std::size_t row() const { return static_cast<std::size_t>(side_) * static_cast<std::size_t>(each_); }
    std::size_t at(int x, int z) const { return static_cast<std::size_t>(z) * row() + static_cast<std::size_t>(x) * static_cast<std::size_t>(each_); }
    bool fits(const std::vector<T>& grid) const { return side_ > 0 && grid.size() == row() * static_cast<std::size_t>(side_); }

    // The part at x, z, `was` being its first value of before and `step` what lies from one row of
    // that to the next. Only when something in it differs, and of it only as much as does.
    void add(int x, int z, int w, int h, const T* was, std::size_t step, const std::vector<T>& is) {
        const std::ptrdiff_t values = static_cast<std::ptrdiff_t>(w) * each_;
        int x0 = w, x1 = -1, z0 = h, z1 = -1;
        for (int r = 0; r < h; ++r) {
            const T *a = was + step * static_cast<std::size_t>(r), *b = is.data() + at(x, z + r);
            const std::ptrdiff_t first = std::mismatch(a, a + values, b).first - a;
            if (first == values) continue;
            std::ptrdiff_t last = values - 1;
            while (a[last] == b[last]) --last;
            x0 = std::min(x0, static_cast<int>(first / each_));
            x1 = std::max(x1, static_cast<int>(last / each_));
            z0 = std::min(z0, r);
            z1 = r;
        }
        if (x1 < 0) return;
        Part p{x + x0, z + z0, x1 - x0 + 1, z1 - z0 + 1, {}, {}};
        const std::size_t row = static_cast<std::size_t>(p.w) * static_cast<std::size_t>(each_);
        p.before.reserve(row * static_cast<std::size_t>(p.h));
        p.after.reserve(row * static_cast<std::size_t>(p.h));
        for (int r = 0; r < p.h; ++r) {
            const T* a = was + step * static_cast<std::size_t>(z0 + r) + static_cast<std::size_t>(x0) * static_cast<std::size_t>(each_);
            const T* b = is.data() + at(p.x, p.z + r);
            p.before.insert(p.before.end(), a, a + row);
            p.after.insert(p.after.end(), b, b + row);
        }
        parts_.push_back(std::move(p));
    }

    int               side_ = 0, each_ = 1;
    std::vector<Part> parts_;
};

template <class T>
class GridBefore {
public:
    GridBefore() = default;
    GridBefore(int side, int each = 1) : now_(side, each) {}

    /// The cells x0 .. x1, z0 .. z1 are about to change. What is kept already stays as it is.
    void keep(const std::vector<T>& grid, int x0, int z0, int x1, int z1) {
        if (!now_.fits(grid)) return;
        const int side = now_.side_, across = (side + kGridPart - 1) / kGridPart;
        x0 = std::max(x0, 0); z0 = std::max(z0, 0);
        x1 = std::min(x1, side - 1); z1 = std::min(z1, side - 1);
        if (x0 > x1 || z0 > z1) return;
        for (int z = z0 / kGridPart; z <= z1 / kGridPart; ++z)
            for (int x = x0 / kGridPart; x <= x1 / kGridPart; ++x) {
                auto [it, fresh] = kept_.try_emplace(z * across + x);
                if (!fresh) continue;
                const int px = x * kGridPart, pz = z * kGridPart, w = std::min(kGridPart, side - px), h = std::min(kGridPart, side - pz);
                const std::ptrdiff_t row = static_cast<std::ptrdiff_t>(w) * now_.each_;
                it->second.reserve(static_cast<std::size_t>(row) * static_cast<std::size_t>(h));
                for (int r = 0; r < h; ++r) {
                    const auto from = grid.begin() + static_cast<std::ptrdiff_t>(now_.at(px, pz + r));
                    it->second.insert(it->second.end(), from, from + row);
                }
            }
    }

    /// What of the kept parts has changed since. Nothing when the grid has another size by now.
    GridChange<T> change(const std::vector<T>& is) const {
        GridChange<T> out(now_.side_, now_.each_);
        if (!out.fits(is)) return out;
        const int side = now_.side_, across = (side + kGridPart - 1) / kGridPart;
        std::vector<int> order;
        order.reserve(kept_.size());
        for (const auto& [at, was] : kept_) order.push_back(at);
        std::sort(order.begin(), order.end());
        for (const int at : order) {
            const int x = at % across * kGridPart, z = at / across * kGridPart, w = std::min(kGridPart, side - x), h = std::min(kGridPart, side - z);
            out.add(x, z, w, h, kept_.at(at).data(), static_cast<std::size_t>(w) * static_cast<std::size_t>(now_.each_), is);
        }
        return out;
    }

private:
    GridChange<T>                           now_;     // only its size
    std::unordered_map<int, std::vector<T>> kept_;    // by the part's place, row by row
};

}  // namespace schizo::editor
