#include "terrain_tree.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "terrain_component.h"

namespace schizo::scene {

namespace {

constexpr int kQuads = TerrainPiece::kQuads;
constexpr int kTop   = TerrainPiece::kLevels - 1;

// How far the ground is at most from the two triangles over the points (x, z) to (xe, ze). They are
// split as terrain_piece_mesh.h splits them.
float off_ground(const float* heights, std::size_t row, int x, int z, int xe, int ze) {
    const float* first = heights + static_cast<std::size_t>(z) * row + x;
    const int    w = xe - x, d = ze - z;
    const float  a = first[0], b = first[w], c = first[static_cast<std::size_t>(d) * row], e = first[static_cast<std::size_t>(d) * row + w];
    const bool   from_b_to_c = std::abs(b - c) < std::abs(a - e);
    const float  one_x = 1.0f / static_cast<float>(w), one_z = 1.0f / static_cast<float>(d);
    float most = 0.0f;
    for (int j = 0; j <= d; ++j) {
        const float  v = static_cast<float>(j) * one_z;
        const float* ground = first + static_cast<std::size_t>(j) * row;
        for (int i = 0; i <= w; ++i) {
            const float u = static_cast<float>(i) * one_x;
            float h;
            if (from_b_to_c) h = u + v <= 1.0f ? a + u * (b - a) + v * (c - a) : e + (1.0f - u) * (c - e) + (1.0f - v) * (b - e);
            else             h = u >= v ? a + u * (b - a) + v * (e - b) : a + v * (c - a) + u * (e - c);
            most = std::max(most, std::abs(h - ground[i]));
        }
    }
    return most;
}

void run(const TerrainTree::Each& each, std::size_t n, const std::function<void(std::size_t)>& one) {
    if (each && n > 1) { each(n, one); return; }
    for (std::size_t i = 0; i < n; ++i) one(i);
}

}  // namespace

TerrainTree::Block TerrainTree::look_at(const TerrainComponent& ground, int x, int z) {
    Block b;
    const int  res = ground.GetResolution();
    const auto row = static_cast<std::size_t>(res) + 1;
    const int  x0 = x * kQuads, z0 = z * kQuads, x1 = std::min(x0 + kQuads, res), z1 = std::min(z0 + kQuads, res);
    const float* heights = ground.Heights().data();
    const float  up = ground.GetHeightScale();
    b.low = 1e30f; b.high = -1e30f;
    for (int k = z0; k <= z1; ++k)
        for (const float *h = heights + static_cast<std::size_t>(k) * row + x0, *end = h + (x1 - x0) + 1; h != end; ++h) {
            b.low  = std::min(b.low, *h);
            b.high = std::max(b.high, *h);
        }
    b.low *= up;
    b.high *= up;
    if (b.low > b.high) std::swap(b.low, b.high);
    const std::uint8_t* gaps = ground.Holes().data();
    for (int k = z0; k < z1 && !b.holes; ++k) {
        const std::uint8_t* from = gaps + static_cast<std::size_t>(k) * res;
        b.holes = std::any_of(from + x0, from + x1, [](std::uint8_t h) { return h != 0; });
    }
    for (int level = 1; level <= kTop; ++level) {
        const int step = 1 << level;
        float off = 0.0f;
        for (int k = z0; k < z1; k += step)
            for (int i = x0; i < x1; i += step) off = std::max(off, off_ground(heights, row, i, k, std::min(i + step, x1), std::min(k + step, z1)));
        off *= std::abs(up);
        if (b.holes) off = std::max(off, static_cast<float>(step - 1) * ground.CellSize());
        b.off[static_cast<std::size_t>(level) - 1] = off;
    }
    return b;
}

// What is known of a piece, from the blocks it covers.
void TerrainTree::join(int level, int x, int z) {
    Level& l = levels_[static_cast<std::size_t>(level)];
    const int blocks = 1 << level, side = levels_[0].side;
    Shape s{1e30f, -1e30f, 0.0f};
    for (int k = z * blocks, k1 = std::min(k + blocks, side); k < k1; ++k)
        for (int i = x * blocks, i1 = std::min(i + blocks, side); i < i1; ++i) {
            const Block& b = blocks_[index(i, k)];
            s.low  = std::min(s.low, b.low);
            s.high = std::max(s.high, b.high);
            if (level > 0) s.off = std::max(s.off, b.off[static_cast<std::size_t>(level) - 1]);
        }
    l.shapes[static_cast<std::size_t>(z) * l.side + x] = s;
}

void TerrainTree::look(const TerrainComponent& ground, const Each& each) {
    if (resolution_ != ground.GetResolution()) {
        resolution_ = ground.GetResolution();
        int side = (resolution_ + kQuads - 1) / kQuads;
        blocks_.assign(static_cast<std::size_t>(side) * side, {});
        for (Level& l : levels_) {
            l.side = side;
            l.shapes.assign(static_cast<std::size_t>(side) * side, {});
            l.split.assign(l.shapes.size(), 0);
            side = (side + 1) / 2;
        }
        holes_ = 0;
    }
    look(ground, 0, 0, resolution_, resolution_, each);
}

void TerrainTree::look(const TerrainComponent& ground, int x0, int z0, int x1, int z1, const Each& each) {
    if (resolution_ != ground.GetResolution()) { look(ground, each); return; }
    size_ = ground.GetSize();
    cell_ = ground.CellSize();
    const int side = levels_[0].side;
    // A point on the line between two blocks belongs to both.
    const int bx0 = std::clamp((x0 - 1) / kQuads, 0, side - 1), bx1 = std::clamp((x1 + 1) / kQuads, 0, side - 1);
    const int bz0 = std::clamp((z0 - 1) / kQuads, 0, side - 1), bz1 = std::clamp((z1 + 1) / kQuads, 0, side - 1);
    const auto wide = static_cast<std::size_t>(bx1 - bx0 + 1);
    for (int z = bz0; z <= bz1; ++z) for (int x = bx0; x <= bx1; ++x) holes_ -= blocks_[index(x, z)].holes ? 1 : 0;
    run(each, wide * static_cast<std::size_t>(bz1 - bz0 + 1), [&](std::size_t i) {
        const int x = bx0 + static_cast<int>(i % wide), z = bz0 + static_cast<int>(i / wide);
        blocks_[index(x, z)] = look_at(ground, x, z);
    });
    for (int z = bz0; z <= bz1; ++z) for (int x = bx0; x <= bx1; ++x) holes_ += blocks_[index(x, z)].holes ? 1 : 0;
    for (int level = 0; level <= kTop; ++level)
        for (int z = bz0 >> level; z <= bz1 >> level; ++z)
            for (int x = bx0 >> level; x <= bx1 >> level; ++x) join(level, x, z);
}

float TerrainTree::distance(const TerrainPiece& p, const glm::vec3& eye) const {
    const Shape& s = shape(p);
    const float  half = size_ * 0.5f;
    const float  x0 = static_cast<float>(p.first_x()) * cell_ - half, x1 = static_cast<float>(std::min(p.first_x() + p.cells(), resolution_)) * cell_ - half;
    const float  z0 = static_cast<float>(p.first_z()) * cell_ - half, z1 = static_cast<float>(std::min(p.first_z() + p.cells(), resolution_)) * cell_ - half;
    const glm::vec3 d(std::max({x0 - eye.x, eye.x - x1, 0.0f}), std::max({s.low - eye.y, eye.y - s.high, 0.0f}), std::max({z0 - eye.z, eye.z - z1, 0.0f}));
    return std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
}

float TerrainTree::away(const TerrainPiece& p) const {
    const float quad = static_cast<float>(p.step()) * cell_;
    const float d = std::min(shape(p).off * kAwayForMetre, kAwayForQuad * quad);
    return p.step() > 8 ? std::max(d, kAwayForLight * quad) : d;
}

// `visit(piece, drawn)` for this piece and what is below it, as far down as needed. It says whether to go on.
template <class Visit>
bool TerrainTree::down(const TerrainPiece& p, const glm::vec3& eye, float reach, Visit& visit) const {
    const Level& l = levels_[static_cast<std::size_t>(p.level)];
    if (p.level > 0) {
        const float need = away(p) * reach * (l.split[static_cast<std::size_t>(p.z) * l.side + p.x] ? 1.1f : 1.0f);
        if (distance(p, eye) < need) {
            if (!visit(p, false)) return false;
            const int side = levels_[static_cast<std::size_t>(p.level) - 1].side;
            for (int z = p.z * 2; z < std::min(p.z * 2 + 2, side); ++z)
                for (int x = p.x * 2; x < std::min(p.x * 2 + 2, side); ++x)
                    if (!down({p.level - 1, x, z}, eye, reach, visit)) return false;
            return true;
        }
    }
    return visit(p, true);
}

void TerrainTree::cut(const glm::vec3& eye, float reach, std::vector<TerrainPiece>& out) {
    out.clear();
    auto take = [&](const TerrainPiece& p, bool drawn) {
        Level& l = levels_[static_cast<std::size_t>(p.level)];
        l.split[static_cast<std::size_t>(p.z) * l.side + p.x] = drawn ? 0 : 1;
        if (drawn) out.push_back(p);
        return true;
    };
    const int side = levels_[kTop].side;
    for (int z = 0; z < side; ++z) for (int x = 0; x < side; ++x) down({kTop, x, z}, eye, reach, take);
}

std::size_t TerrainTree::count(const glm::vec3& eye, float reach, std::size_t most) const {
    std::size_t n = 0;
    auto add = [&](const TerrainPiece&, bool drawn) { n += drawn ? 1 : 0; return n <= most; };
    const int side = levels_[kTop].side;
    for (int z = 0; z < side; ++z) for (int x = 0; x < side; ++x) if (!down({kTop, x, z}, eye, reach, add)) return n;
    return n;
}

// Both lists have the order of cut(), so of the two pieces that come next one contains the other.
void TerrainTree::take_over(const std::vector<TerrainPiece>& before, const std::vector<TerrainPiece>& wanted,
                            const std::function<bool(const TerrainPiece&)>& ready, std::vector<TerrainPiece>& out) {
    out.clear();
    auto b = before.begin();
    auto w = wanted.begin();
    while (b != before.end() && w != wanted.end()) {
        if (w->contains(*b)) {                     // the new one is as large or larger
            const auto last = std::find_if(b, before.end(), [&](const TerrainPiece& p) { return !w->contains(p); });
            if (*w == *b || ready(*w)) out.push_back(*w);
            else                       out.insert(out.end(), b, last);
            b = last;
            ++w;
        } else {                                   // smaller ones take its place, all of them or none
            const auto last = std::find_if(w, wanted.end(), [&](const TerrainPiece& p) { return !b->contains(p); });
            if (last == w) { out = before; return; }       // they are of two terrains
            if (std::all_of(w, last, ready)) out.insert(out.end(), w, last);
            else                             out.push_back(*b);
            w = last;
            ++b;
        }
    }
}

float shared_reach(std::span<const TerrainView> views, float reach, std::size_t most, int& less) {
    constexpr int kLeast = 48;                     // a four-thousandth: nothing but the coarsest
    const auto with = [&](int steps) { return reach * std::exp2(-0.25f * static_cast<float>(steps)); };
    const auto fits = [&](int steps, std::size_t room) {
        std::size_t n = 0;
        for (const TerrainView& v : views)
            if ((n += v.tree->count(v.eye, with(steps), room - n)) > room) return false;
        return true;
    };
    const std::size_t roomy = most - most / 8;
    while (less > 0 && fits(less - 1, roomy)) --less;
    while (less < kLeast && !fits(less, most)) ++less;
    return with(less);
}

}  // namespace schizo::scene
