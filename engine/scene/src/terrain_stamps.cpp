#include "terrain_stamps.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>
#include <vector>

#include "terrain_fit.h"

namespace schizo::scene {

namespace {

// A map is worked on in squares of this many values a side, each by itself.
constexpr int kPart = 64;

// The points of the heights or the dots of the paint, and where they are on the terrain.
struct Grid {
    int   side;            // how many
    float step, half;      // metres from one to the next, and from the middle of the terrain to its edge
    bool  dots;            // a dot is in the middle of its square, a point on the corner

    static Grid heights(int points, float size) { return {points, size / static_cast<float>(points - 1), size * 0.5f, false}; }
    static Grid paint(int dots, float size) { return {dots, size / static_cast<float>(dots), size * 0.5f, true}; }

    float at(int i) const { return dots ? (static_cast<float>(i) + 0.5f) * step - half : static_cast<float>(i) * step - half; }

    // Those between two places, and a little more. A shape may be anywhere, also where an int does not reach.
    CellRect between(float x0, float z0, float x1, float z1) const {
        const auto whole = [&](float v) {
            const float most = static_cast<float>(side) + 2.0f;
            return !(v > -2.0f) ? -2 : v < most ? static_cast<int>(v) : side + 2;
        };
        const auto low  = [&](float v) { v = (v + half) / step; return std::clamp(dots ? whole(v) - 1 : whole(std::floor(v)), 0, side - 1); };
        const auto high = [&](float v) { v = (v + half) / step; return std::clamp(dots ? whole(v) + 1 : whole(std::ceil(v)), 0, side - 1); };
        return {low(x0), low(z0), high(x1), high(z1)};
    }
};

CellRect both(const CellRect& a, const CellRect& b) {
    return {std::max(a.x0, b.x0), std::max(a.z0, b.z0), std::min(a.x1, b.x1), std::min(a.z1, b.z1)};
}

CellRect where(const TerrainStamp& s, const Grid& g) {
    const float r = stamp_reach(s);
    return g.between(s.x - r, s.z - r, s.x + r, s.z + r);
}
CellRect where(const TerrainSpline& s, const Grid& g) {
    float x0, z0, x1, z1;
    spline_bounds(s, x0, z0, x1, z1);
    return g.between(x0, z0, x1, z1);
}

// How far from its middle a path does something at most.
float reach(const TerrainSpline& s) {
    float w = 0.05f;
    for (const auto& p : s.points) w = std::max(w, p.w);
    return w + std::max(0.01f, s.shoulder);
}

double distance(double x, double z, const glm::vec4& a, const glm::vec4& b) {
    const double abx = double(b.x) - a.x, abz = double(b.y) - a.y, len2 = abx * abx + abz * abz;
    const double t = len2 > 0.0 ? std::clamp(((x - a.x) * abx + (z - a.y) * abz) / len2, 0.0, 1.0) : 0.0;
    return std::hypot(x - (a.x + abx * t), z - (a.y + abz * t));
}
// By how much the distance that is worked out for a point of the terrain may be wrong: numbers far
// from zero have few digits left behind the point.
double unsure(const glm::vec4& a, const glm::vec4& b, const Grid& g) {
    return 2e-6 * (std::abs(double(a.x)) + std::abs(double(a.y)) + std::abs(double(b.x)) + std::abs(double(b.y)) + 4.0 * g.half);
}

// The middle of some values, and how far it is from there to the furthest of them. With one step more.
struct Round {
    double x, z, radius;
    Round(const CellRect& r, const Grid& g) {
        const double x0 = g.at(r.x0), z0 = g.at(r.z0), x1 = g.at(r.x1), z1 = g.at(r.z1);
        x = (x0 + x1) * 0.5;
        z = (z0 + z1) * 0.5;
        radius = std::hypot(x1 - x0, z1 - z0) * 0.5 + g.step;
    }
};

// ---- What the shapes do to a part ----

// Goes through the part of a stamp: `f(value in the part, delta, weight)`.
template <class F>
void each_point(const TerrainStamp& s, const Grid& g, const CellRect& part, F&& f) {
    const CellRect r = both(where(s, g), part);
    if (r.x0 > r.x1 || r.z0 > r.z1) return;
    const stamp_detail::Turn turn(s);
    for (int z = r.z0; z <= r.z1; ++z)
        for (int x = r.x0; x <= r.x1; ++x) {
            float d, w;
            stamp_at(s, turn, g.at(x), g.at(z), d, w);
            if (w > 0.0f) f(static_cast<std::size_t>(z - part.z0) * kPart + static_cast<std::size_t>(x - part.x0), d, w);
        }
}

// The same for a path: `f(value in the part, distance, y, half width)`. A road may have hundreds of
// segments. Only those are looked at that are the nearest one for some place in the part.
template <class F>
void each_point(const TerrainSpline& s, const Grid& g, const CellRect& part, F&& f) {
    const CellRect r = both(where(s, g), part);
    if (r.x0 > r.x1 || r.z0 > r.z1) return;
    const auto& P = s.points;
    struct Near { std::size_t i; double least; };
    std::vector<Near> near_ones;
    if (P.size() > 1) {
        const Round here(r, g);
        double most = std::numeric_limits<double>::infinity(), least = most;
        near_ones.reserve(P.size() - 1);
        for (std::size_t i = 0; i + 1 < P.size(); ++i) {
            const double d = distance(here.x, here.z, P[i], P[i + 1]), off = unsure(P[i], P[i + 1], g) + here.radius;
            most  = std::min(most, d + off);
            least = std::min(least, d - off);
            near_ones.push_back({i, d - off});
        }
        if (least >= reach(s)) return;
        std::erase_if(near_ones, [&](const Near& n) { return !(n.least <= most); });
    }
    for (int z = r.z0; z <= r.z1; ++z)
        for (int x = r.x0; x <= r.x1; ++x) {
            const float lx = g.at(x), lz = g.at(z);
            float d = 1e30f, y = 0.0f, w = 0.0f;
            if (P.size() == 1) spline_nearest(s, lx, lz, d, y, w);
            for (const Near& n : near_ones) stamp_detail::nearer(P[n.i], P[n.i + 1], glm::vec2(lx, lz), d, y, w);
            f(static_cast<std::size_t>(z - part.z0) * kPart + static_cast<std::size_t>(x - part.x0), d, y, w);
        }
}

// The shapes on the heights, which are stored divided by the height scale.
struct OnHeights {
    using Value = float;
    static constexpr int kValues = 1;

    const TerrainShapes& shapes;
    Grid  grid;
    float scale;

    void apply(const CellRect& part, float* heights) const {
        const float hs = std::max(1e-6f, scale);
        for (const TerrainStamp& s : shapes.stamps)
            each_point(s, grid, part, [&](std::size_t i, float d, float w) {
                const float m = heights[i] * hs;   // metres
                float r;
                if (s.shape == TerrainStamp::Flatten)  r = m + (d - m) * w;
                else if (s.blend == TerrainStamp::Max) r = std::max(m, d);
                else if (s.blend == TerrainStamp::Min) r = d < 0.0f ? std::min(m, d) : m;
                else                                   r = m + d * w;
                heights[i] = r / hs;
            });
        for (const TerrainSpline& s : shapes.splines)
            each_point(s, grid, part, [&](std::size_t i, float d, float y, float half_width) {
                const float w = stamp_detail::path_weight(d, half_width, s.shoulder);
                if (w <= 0.0f) return;
                const float m = heights[i] * hs;
                heights[i] = (s.kind == TerrainSpline::Road ? m + (y - m) * w : m + y * w) / hs;
            });
    }
    // What was done by hand: the ground beneath takes it along.
    static void keep(float& base, const float& now, const float& last) { base += now - last; }
};

// The shapes on the paint. Only what for_paint() leaves of them.
struct OnPaint {
    using Value = std::uint8_t;
    static constexpr int kValues = kSplatChannels;

    const TerrainShapes& shapes;
    Grid grid;

    static void paint(std::uint8_t* dot, int layer, float w) {
        int sum = 0;
        for (int c = 0; c < kSplatChannels; ++c) {
            const float v = dot[c] * (1.0f - w) + (c == layer ? 255.0f * w : 0.0f);
            dot[c] = static_cast<std::uint8_t>(std::clamp(v + 0.5f, 0.0f, 255.0f));
            sum += dot[c];
        }
        if (sum != 255) dot[layer] = static_cast<std::uint8_t>(std::clamp(dot[layer] + 255 - sum, 0, 255));
    }
    void apply(const CellRect& part, std::uint8_t* dots) const {
        for (const TerrainStamp& s : shapes.stamps)
            each_point(s, grid, part, [&](std::size_t i, float, float w) { paint(dots + i * kValues, s.paint_layer, w); });
        for (const TerrainSpline& s : shapes.splines)
            each_point(s, grid, part, [&](std::size_t i, float d, float, float half_width) {
                if (const float w = stamp_detail::path_paint(d, half_width, s.shoulder); w > 0.0f) paint(dots + i * kValues, s.paint_layer, w);
            });
    }
    static void keep(std::uint8_t& base, const std::uint8_t& now, const std::uint8_t& last) {
        int sum = 0;
        for (int c = 0; c < kSplatChannels; ++c) {
            std::uint8_t& b = (&base)[c];
            b = static_cast<std::uint8_t>(std::clamp(int(b) + int((&now)[c]) - int((&last)[c]), 0, 255));
            sum += b;
        }
        if (sum == 0) base = 255;
    }
};

// Of the shapes what changes the heights: another layer to paint is no other ground.
TerrainShapes for_heights(TerrainShapes shapes) {
    for (auto& s : shapes.stamps)  s.paint_layer = -1;
    for (auto& s : shapes.splines) s.paint_layer = -1;
    return shapes;
}
// And what changes the paint: which layer, and the outline with its soft edge.
TerrainShapes for_paint(TerrainShapes shapes) {
    const auto paints_none = [](const auto& s) { return s.paint_layer < 0 || s.paint_layer >= kTerrainLayers; };
    std::erase_if(shapes.stamps, paints_none);
    std::erase_if(shapes.splines, paints_none);
    for (auto& s : shapes.stamps) {
        s.shape  = TerrainStamp::Flatten;
        s.blend  = TerrainStamp::Add;
        s.height = s.roughness = 0.0f;
        s.seed   = 0;
    }
    for (auto& s : shapes.splines) {
        s.kind = TerrainSpline::Road;
        for (auto& p : s.points) p.z = 0.0f;
    }
    return shapes;
}

// ---- Where something may come out differently ----

class Parts {
public:
    explicit Parts(const Grid& g) : grid_(g), side_((g.side + kPart - 1) / kPart), on_(static_cast<std::size_t>(side_) * side_, 0) {}

    CellRect rect(int x, int z) const {
        return {x * kPart, z * kPart, std::min((x + 1) * kPart, grid_.side) - 1, std::min((z + 1) * kPart, grid_.side) - 1};
    }
    void add(const CellRect& r) {
        if (r.none()) return;
        for (int z = r.z0 / kPart; z <= r.z1 / kPart; ++z)
            for (int x = r.x0 / kPart; x <= r.x1 / kPart; ++x) on_[static_cast<std::size_t>(z) * side_ + x] = 1;
    }
    void add_all() { std::fill(on_.begin(), on_.end(), std::uint8_t{1}); }
    void add(const TerrainStamp& s) { add(where(s, grid_)); }
    void add(const TerrainSpline& s) {
        const float r = reach(s);
        for (std::size_t i = 0; i + 1 < s.points.size(); ++i) add(s.points[i], s.points[i + 1], r);
        if (s.points.size() == 1) add(s.points[0], s.points[0], r);
    }
    // All that is less than `r` from this segment.
    void add(const glm::vec4& a, const glm::vec4& b, float r) {
        const float off = r + static_cast<float>(unsure(a, b, grid_));
        const CellRect box = grid_.between(std::min(a.x, b.x) - off, std::min(a.y, b.y) - off, std::max(a.x, b.x) + off, std::max(a.y, b.y) + off);
        for (int z = box.z0 / kPart; z <= box.z1 / kPart; ++z)
            for (int x = box.x0 / kPart; x <= box.x1 / kPart; ++x) {
                const Round here(rect(x, z), grid_);
                if (distance(here.x, here.z, a, b) <= here.radius + off) on_[static_cast<std::size_t>(z) * side_ + x] = 1;
            }
    }

    // Where one list of shapes does something else than the other.
    void add_changes(const TerrainShapes& was, const TerrainShapes& now) {
        add_changes(was.stamps, now.stamps);
        add_changes(was.splines, now.splines);
    }

    std::vector<CellRect> list() const {
        std::vector<CellRect> out;
        for (int z = 0; z < side_; ++z) for (int x = 0; x < side_; ++x) if (on_[static_cast<std::size_t>(z) * side_ + x]) out.push_back(rect(x, z));
        return out;
    }

private:
    // They are worked in one after the other. So where only those are that both lists have, in the same
    // order, the result is the same.
    template <class T>
    void add_changes(const std::vector<T>& was, const std::vector<T>& now) {
        if (was.size() == now.size()) {
            for (std::size_t i = 0; i < was.size(); ++i) if (!(was[i] == now[i])) add_change(was[i], now[i]);
            return;
        }
        const auto [a, b] = same_ends(was, now);
        for (std::size_t i = a; i < was.size() - b; ++i) add(was[i]);
        for (std::size_t i = a; i < now.size() - b; ++i) add(now[i]);
    }
    void add_change(const TerrainStamp& was, const TerrainStamp& now) { add(was); add(now); }
    // Of a road that differs in some points only the segments at those. Everywhere else the nearest
    // segment is one that both have, or too far away to do anything.
    void add_change(const TerrainSpline& was, const TerrainSpline& now) {
        const auto& p = was.points;
        const auto& q = now.points;
        // A path without a width ends at the box around its points, which any of them can move.
        const auto thin = [](const TerrainSpline& s) {
            return s.shoulder < 0.01f || std::any_of(s.points.begin(), s.points.end(), [](const glm::vec4& v) { return !(v.w >= 0.05f); });
        };
        if (was.kind != now.kind || was.shoulder != now.shoulder || was.paint_layer != now.paint_layer || p.size() < 2 || q.size() < 2 || thin(was) || thin(now)) {
            add(was);
            add(now);
            return;
        }
        const float r = std::max(reach(was), reach(now));
        if (p.size() == q.size()) {
            for (std::size_t i = 0; i + 1 < p.size(); ++i)
                if (p[i] != q[i] || p[i + 1] != q[i + 1]) { add(p[i], p[i + 1], r); add(q[i], q[i + 1], r); }
            return;
        }
        const auto [a, b] = same_ends(p, q);
        const auto add_middle = [&, a = a, b = b](const std::vector<glm::vec4>& s) {
            for (std::size_t i = a > 0 ? a - 1 : 0; i + 1 < s.size() && i < s.size() - b; ++i) add(s[i], s[i + 1], r);
        };
        add_middle(p);
        add_middle(q);
    }
    // How many are the same at the front of two lists, and how many at the back of what is left.
    template <class T>
    static std::pair<std::size_t, std::size_t> same_ends(const std::vector<T>& a, const std::vector<T>& b) {
        const std::size_t most = std::min(a.size(), b.size());
        std::size_t front = 0, back = 0;
        while (front < most && a[front] == b[front]) ++front;
        while (back < most - front && a[a.size() - 1 - back] == b[b.size() - 1 - back]) ++back;
        return {front, back};
    }

    Grid grid_;
    int  side_;
    std::vector<std::uint8_t> on_;
};

// Works the shapes into one map of the terrain, in these parts of it. In those that `by_hand` touches the
// ground beneath first takes over what was done there. Returns which values are others now.
template <class On>
CellRect work_in(const std::vector<CellRect>& parts, const CellRect& by_hand, const On& was, const On& now, typename On::Value* map, typename On::Value* base, const Each& each) {
    using Value = typename On::Value;
    constexpr std::size_t kRow = static_cast<std::size_t>(kPart) * On::kValues;
    const std::size_t row = static_cast<std::size_t>(now.grid.side) * On::kValues;
    std::vector<CellRect> changed(parts.size());
    run_each(each, parts.size(), [&](std::size_t i) {
        const CellRect    part  = parts[i];
        const std::size_t first = static_cast<std::size_t>(part.z0) * row + static_cast<std::size_t>(part.x0) * On::kValues;
        const std::size_t wide  = static_cast<std::size_t>(part.x1 - part.x0 + 1) * On::kValues, deep = static_cast<std::size_t>(part.z1 - part.z0 + 1);
        std::array<Value, kRow * kPart> out;
        for (std::size_t z = 0; z < deep; ++z) std::copy_n(base + first + z * row, wide, out.data() + z * kRow);
        if (part.meets(by_hand)) {
            std::array<Value, kRow * kPart> last = out;
            was.apply(part, last.data());
            for (std::size_t z = 0; z < deep; ++z) {
                for (std::size_t x = 0; x < wide; x += On::kValues) On::keep(out[z * kRow + x], map[first + z * row + x], last[z * kRow + x]);
                std::copy_n(out.data() + z * kRow, wide, base + first + z * row);
            }
        }
        now.apply(part, out.data());
        for (std::size_t z = 0; z < deep; ++z) {
            Value*       to   = map + first + z * row;
            const Value* from = out.data() + z * kRow;
            for (std::size_t x = 0; x < wide; ++x)
                if (to[x] != from[x]) {
                    const int at_x = part.x0 + static_cast<int>(x / On::kValues), at_z = part.z0 + static_cast<int>(z);
                    changed[i].add(at_x, at_z, at_x, at_z);
                }
            std::copy_n(from, wide, to);
        }
    });
    CellRect all;
    for (const CellRect& c : changed) if (!c.none()) all.add(c);
    return all;
}

}  // namespace

bool rebuild_terrain_stack(TerrainComponent& tc, const Each& each) {
    TerrainComponent::Built& built = tc.built_;
    TerrainShapes now = tc.shapes_.living();
    const TerrainShapes now_paint = for_paint(now);
    const bool stands = !now.none(), paints = !now_paint.none();
    const bool had_ground = built.ground.size() == tc.heights_.size(), had_paint = built.paint.size() == tc.splat_.size();
    if (!stands && !had_ground && !had_paint) return false;
    const bool same_place = built.size == tc.size_ && built.height_scale == tc.height_scale_;
    if (same_place && had_ground == stands && had_paint == paints && now == built.shapes) return false;
    tc.MarkChanged();
    const TerrainShapes none;

    // The heights. The first time, and after Resize(), no shape is in them yet.
    if (stands || had_ground) {
        const TerrainShapes was_shapes = had_ground ? for_heights(built.shapes) : none, now_shapes = for_heights(now);
        const OnHeights was_on{was_shapes, Grid::heights(tc.VertsPerSide(), built.size), built.height_scale};
        const OnHeights now_on{now_shapes, Grid::heights(tc.VertsPerSide(), tc.size_), tc.height_scale_};
        const CellRect  by_hand = had_ground ? built.by_hand : CellRect{};
        if (!had_ground) built.ground = tc.heights_;
        Parts parts(now_on.grid);
        if (had_ground && !same_place) parts.add_all();
        parts.add(by_hand);
        parts.add_changes(was_shapes, now_shapes);
        const CellRect changed = work_in(parts.list(), by_hand, was_on, now_on, tc.heights_.data(), built.ground.data(), each);
        if (!changed.none()) tc.MarkDirtyRect(changed.x0, changed.z0, changed.x1, changed.z1);
        if (!stands) built.ground = {};
    }

    // The paint, while a shape paints or did.
    if (paints || had_paint) {
        const TerrainShapes was_shapes = had_paint ? for_paint(built.shapes) : none;
        const OnPaint  was_on{was_shapes, Grid::paint(tc.splat_res_, built.size)};
        const OnPaint  now_on{now_paint, Grid::paint(tc.splat_res_, tc.size_)};
        const CellRect by_brush = had_paint ? built.by_brush : CellRect{};
        if (!had_paint) built.paint = tc.splat_;
        Parts parts(now_on.grid);
        if (had_paint && built.size != tc.size_) parts.add_all();
        parts.add(by_brush);
        parts.add_changes(was_shapes, now_paint);
        const CellRect changed = work_in(parts.list(), by_brush, was_on, now_on, tc.splat_.data(), built.paint.data(), each);
        if (!changed.none()) tc.MarkSplatRect(changed.x0, changed.z0, changed.x1, changed.z1);
        if (!paints) built.paint = {};
    }

    built.shapes       = std::move(now);
    built.size         = tc.size_;
    built.height_scale = tc.height_scale_;
    built.by_hand = built.by_brush = {};
    return true;
}

void refit_terrain(TerrainComponent& tc, int cells, float size, const Each& each) {
    const bool stands = tc.HasStack();
    TerrainShapes shapes;
    if (stands) {
        shapes = {std::exchange(tc.MutableStamps(), {}), std::exchange(tc.MutableSplines(), {})};
        rebuild_terrain_stack(tc, each);
    }
    const int  had = tc.GetResolution(), points = tc.VertsPerSide();
    const auto heights = std::move(tc.MutableHeights());
    const auto holes   = std::move(tc.MutableHoles());
    tc.Resize(cells, size);            // it says that all of it has changed
    tc.MutableHeights() = fit_points(heights, points, tc.VertsPerSide());
    tc.MutableHoles()   = fit_holes(holes, had, tc.GetResolution());
    if (!stands) return;
    tc.MutableStamps()  = std::move(shapes.stamps);
    tc.MutableSplines() = std::move(shapes.splines);
    rebuild_terrain_stack(tc, each);
}

bool read_stack_file(TerrainComponent& tc, std::istream& in) {
    const auto read = [&](void* to, std::size_t bytes) { return static_cast<bool>(in.read(static_cast<char*>(to), static_cast<std::streamsize>(bytes))); };
    constexpr char kHead[] = "GWSSTACK1\n";
    char head[sizeof kHead - 1];
    std::uint32_t count = 0;
    if (!read(head, sizeof head) || std::memcmp(head, kHead, sizeof head) != 0 || !read(&count, sizeof count)) return false;
    if (count != tc.Heights().size()) return false;        // resized since: the heights alone are the ground
    std::vector<float> ground(count);
    if (!read(ground.data(), ground.size() * sizeof(float)) || !read(&count, sizeof count)) return false;
    std::vector<std::uint8_t> paint(count == tc.Splat().size() ? count : 0);
    if (!paint.empty() && !read(paint.data(), paint.size())) return false;
    tc.SetStackBase(std::move(ground), std::move(paint), tc.GetHeightScale());
    return true;
}

void guess_stack_base(TerrainComponent& tc) {
    // With the shapes in it once more, the ground is as much too high as it would be too low without them.
    const std::vector<float>& heights = std::as_const(tc).Heights();
    const TerrainShapes shapes = for_heights(tc.Shapes().living());
    if (shapes.none()) return;
    std::vector<float>  base = heights;
    const OnHeights     on{shapes, Grid::heights(tc.VertsPerSide(), tc.GetSize()), tc.GetHeightScale()};
    Parts parts(on.grid);
    parts.add_changes({}, shapes);
    std::vector<float> twice = heights;
    work_in(parts.list(), {}, on, on, twice.data(), base.data(), {});
    for (std::size_t i = 0; i < base.size(); ++i) base[i] += heights[i] - twice[i];
    tc.SetStackBase(std::move(base), {}, tc.GetHeightScale());
}

}  // namespace schizo::scene
