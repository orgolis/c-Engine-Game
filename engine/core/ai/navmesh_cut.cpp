// ============================================================================
// navmesh_cut.cpp — the navmesh's tiles: what walls, doors and houses leave free.
// ============================================================================
//
// A terrain's triangles are metres wide and a floor has two: a door in them is either
// nothing or the whole room. So where a box stands, the ground is cut into tiles of
// small cells, those under the box (and an agent's width round it) are left out, and
// what remains becomes as few rectangles as possible. A floor is cut as a whole, a
// terrain only there; the triangles under a tile count as not walkable from then on.
//
// Two places hang together where their sides touch: in a tile, from tile to tile, and
// at the border of the ground with whatever lies a few centimetres further on, up to a
// step higher or lower. What is no tile learns of its tiles through Cut::into.
//
// cut() makes the tiles a change touches, joins them and their neighbours anew, and
// counts anew what hangs together. A tile is never changed once it is made: a copy of
// the mesh shares them, and the old one stays whole while another thread works.

#include "ai/navmesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace schizo::ai {

namespace {
constexpr float kCell = 0.25f;      // metres: how fine the ground is looked at
constexpr int   kSide = 32;         // cells a side of a tile
constexpr int   kMostTiles = 128;   // a side of a floor: a larger one has larger cells
constexpr float kStep = 0.35f;      // so much higher or lower it goes on across a border
constexpr float kBeyond = 0.03f;    // metres: that far behind a border something is its neighbour

float area2(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
    return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
}
glm::vec3 on_side(const glm::vec3& a, const glm::vec3& b, const glm::vec3& p) {    // the nearest point, from above
    const float dx = b.x - a.x, dz = b.z - a.z, l = dx * dx + dz * dz;
    const float t = l > 1e-12f ? std::clamp(((p.x - a.x) * dx + (p.z - a.z) * dz) / l, 0.0f, 1.0f) : 0.0f;
    return a + (b - a) * t;
}
}  // namespace

NavBox NavBox::of(const glm::mat4& place, const glm::vec3& half, float radius, float height) {
    NavBox b;
    b.place = place;
    b.inv   = glm::inverse(place);
    b.half  = half;
    const glm::vec3 scale(std::max(1e-4f, glm::length(glm::vec3(place[0]))), std::max(1e-4f, glm::length(glm::vec3(place[1]))),
                          std::max(1e-4f, glm::length(glm::vec3(place[2]))));
    b.pad  = glm::vec3(radius, height, radius) / scale;
    b.skin = 0.05f / scale.y;
    b.rise = kStep / scale.y;
    b.lo = glm::vec3(std::numeric_limits<float>::max());
    b.hi = -b.lo;
    for (int k = 0; k < 8; ++k) {
        const glm::vec3 p = glm::vec3(place * glm::vec4((k & 1) ? half.x + b.pad.x : -half.x - b.pad.x, (k & 2) ? half.y : -half.y - b.pad.y,
                                                        (k & 4) ? half.z + b.pad.z : -half.z - b.pad.z, 1.0f));
        b.lo = glm::min(b.lo, p);
        b.hi = glm::max(b.hi, p);
    }
    return b;
}

// ---- places ----------------------------------------------------------------------

bool NavMesh::dead(int tri) const {
    const Terrain* t = terrain_of(tri);
    return (t ? t->island(tri - t->first) : tris_[static_cast<size_t>(tri)].island) < 0;
}

glm::vec2 NavMesh::cell_on(const Surface& s, const glm::vec3& p) const {
    return (s.to_local * (glm::vec2(p.x - shift_.x, p.z - shift_.z) - s.at) - s.corner) / s.cell;
}

float NavMesh::height_in(const Surface& s, float lx, float lz) const {
    if (s.terrain < 0) return s.top;
    const NavTerrain& g = terrains_[static_cast<size_t>(s.terrain)].g();
    const float cell = g.size / static_cast<float>(g.res), last = static_cast<float>(g.res - 1);
    const float fx = (lx + g.size * 0.5f) / cell, fz = (lz + g.size * 0.5f) / cell;
    const int   x = static_cast<int>(std::clamp(std::floor(fx), 0.0f, last)), z = static_cast<int>(std::clamp(std::floor(fz), 0.0f, last));
    const float u = fx - static_cast<float>(x), v = fz - static_cast<float>(z);
    const float a = g.local(x, z).y, b = g.local(x + 1, z).y, c = g.local(x, z + 1).y, d = g.local(x + 1, z + 1).y;
    return u + v <= 1.0f ? a + (b - a) * u + (c - a) * v : d + (c - d) * (1.0f - u) + (b - d) * (1.0f - v);
}

glm::vec3 NavMesh::point_on(const Surface& s, float x, float z) const {
    const glm::vec2 l = s.corner + glm::vec2(x, z) * s.cell;
    return glm::vec3(s.place * glm::vec4(l.x, height_in(s, l.x, l.y), l.y, 1.0f)) + shift_;
}

int NavMesh::tile_node_at(int surface, const glm::vec3& p, const Cut& cut) const {
    const Surface& s = surfaces_[static_cast<size_t>(surface)];
    const glm::vec2 c = cell_on(s, p);
    if (s.gone || !(c.x >= 0.0f && c.y >= 0.0f && c.x < static_cast<float>(s.cells_x) && c.y < static_cast<float>(s.cells_z))) return -1;
    const int x = static_cast<int>(c.x), z = static_cast<int>(c.y);
    const auto it = cut.at.find(tile_key(surface, x / s.side, z / s.side));
    if (it == cut.at.end()) return -1;
    const Tile& t = *cut.tiles[static_cast<size_t>(it->second)];
    const int ix = x % s.side, iz = z % s.side;
    for (size_t r = 0; r < t.rects.size(); ++r)
        if (ix >= t.rects[r].x0 && ix < t.rects[r].x1 && iz >= t.rects[r].z0 && iz < t.rects[r].z1) return node_of(it->second, static_cast<int>(r));
    return -1;
}

glm::vec3 NavMesh::closest_in(int node, const glm::vec3& p) const {
    if (is_tile(node)) {
        const Tile& t = tile_of(node);
        const Tile::Rect& r = t.rects[static_cast<size_t>(rect_of(node))];
        const Surface& s = surfaces_[static_cast<size_t>(t.surface)];
        const glm::vec2 from(t.tx * s.side, t.tz * s.side), c = cell_on(s, p);
        const float in = 0.05f;
        return point_on(s, std::clamp(c.x, from.x + r.x0 + in, from.x + r.x1 - in), std::clamp(c.y, from.y + r.z0 + in, from.y + r.z1 - in));
    }
    glm::vec3 v[3];
    corners(node, v);
    const float a = area2(p, v[0], v[1]), b = area2(p, v[1], v[2]), c = area2(p, v[2], v[0]);
    if (!((a < 0 || b < 0 || c < 0) && (a > 0 || b > 0 || c > 0))) return {p.x, height_on(node, p), p.z};
    glm::vec3 best(0.0f);
    float far_off = std::numeric_limits<float>::max();
    for (int e = 0; e < 3; ++e) {
        const glm::vec3 q = on_side(v[e], v[(e + 1) % 3], p);
        const float d = glm::distance(q, p);
        if (d < far_off) { far_off = d; best = q; }
    }
    return best;
}

void NavMesh::nearest_in(int tile, const glm::vec3& p, int& best, float& distance) const {
    const Tile& t = *cut_->tiles[static_cast<size_t>(tile)];
    for (size_t r = 0; r < t.rects.size(); ++r) {
        const int   n = node_of(tile, static_cast<int>(r));
        const float d = glm::distance(closest_in(n, p), p);
        if (d < distance) { distance = d; best = n; }
    }
}

void NavMesh::nearest_on(int surface, const glm::vec3& p, int& best, float& distance) const {
    const Surface& s = surfaces_[static_cast<size_t>(surface)];
    const glm::vec2 c = cell_on(s, p) / static_cast<float>(s.side);
    const int w = s.tiles_x(), h = s.tiles_z();
    const int cx = static_cast<int>(std::clamp(std::floor(c.x), 0.0f, static_cast<float>(w - 1))), cz = static_cast<int>(std::clamp(std::floor(c.y), 0.0f, static_cast<float>(h - 1)));
    const glm::vec3 a = point_on(s, 0.0f, 0.0f);
    const float wide = std::min(glm::distance(a, point_on(s, static_cast<float>(s.side), 0.0f)), glm::distance(a, point_on(s, 0.0f, static_cast<float>(s.side))));
    for (int r = 0; r <= std::max(w, h); ++r) {
        if (static_cast<float>(r - 1) * wide > distance) break;
        for (int z = cz - r; z <= cz + r; ++z) {
            if (z < 0 || z >= h) continue;
            const bool row = z == cz - r || z == cz + r;
            for (int x = cx - r; x <= cx + r; x += row ? 1 : 2 * std::max(r, 1)) {
                if (x < 0 || x >= w) continue;
                if (const auto it = cut_->at.find(tile_key(surface, x, z)); it != cut_->at.end()) nearest_in(it->second, p, best, distance);
            }
        }
    }
}

// ---- which ground ------------------------------------------------------------------

int NavMesh::surface_for_terrain(int terrain) {
    Terrain& t = terrains_[static_cast<size_t>(terrain)];
    if (t.surface >= 0) return t.surface;
    const NavTerrain& g = t.g();
    const float cell = g.size / static_cast<float>(g.res);
    const float wide = cell / std::sqrt(std::max(1e-12f, std::max(glm::dot(t.to_local[0], t.to_local[0]), glm::dot(t.to_local[1], t.to_local[1]))));   // in the world
    Surface s;
    s.terrain  = terrain;
    s.place    = g.model;
    s.to_local = t.to_local;
    s.at       = t.at;
    s.sub      = std::clamp(static_cast<int>(std::ceil(wide / kCell - 0.01f)), 1, kSide);
    s.side     = std::max(1, kSide / s.sub) * s.sub;       // whole cells of the terrain
    s.corner   = glm::vec2(-g.size * 0.5f);
    s.cell     = glm::vec2(cell / static_cast<float>(s.sub));
    s.cells_x  = s.cells_z = g.res * s.sub;
    t.surface  = static_cast<int>(surfaces_.size());
    surfaces_.push_back(s);
    return t.surface;
}

int NavMesh::surface_for_floor(int floor) {
    Floor& f = floors_[static_cast<size_t>(floor)];
    if (f.surface >= 0) return f.surface;
    const glm::mat4& m = f.f.place;
    Surface s;
    s.floor    = floor;
    s.place    = m;
    const glm::mat2 to_world(m[0][0], m[0][2], m[2][0], m[2][2]);
    s.to_local = glm::inverse(to_world);
    s.at       = glm::vec2(m[3][0], m[3][2]);
    s.corner   = glm::vec2(-f.f.half.x, -f.f.half.z);
    s.top      = f.f.half.y;
    const glm::vec2 wide(2.0f * f.f.half.x * glm::length(to_world[0]), 2.0f * f.f.half.z * glm::length(to_world[1]));
    const float cell = std::max(kCell, std::max(wide.x, wide.y) / static_cast<float>(kMostTiles * kSide));
    s.cells_x  = std::max(1, static_cast<int>(std::lround(wide.x / cell)));
    s.cells_z  = std::max(1, static_cast<int>(std::lround(wide.y / cell)));
    s.cell     = glm::vec2(2.0f * f.f.half.x / static_cast<float>(s.cells_x), 2.0f * f.f.half.z / static_cast<float>(s.cells_z));
    s.side     = kSide;
    f.surface  = static_cast<int>(surfaces_.size());
    surfaces_.push_back(s);
    return f.surface;
}

// Floors whose top is where a box closes something. Not the box's own: that is its top.
void NavMesh::floors_in(const Change::Span& w, std::vector<int>& out) const {
    const auto add = [&](int floor) {
        const Floor& f = floors_[static_cast<size_t>(floor)];
        if (f.gone || std::find(out.begin(), out.end(), floor) != out.end()) return;
        const glm::vec3 h = f.f.half;
        glm::vec3 lo(std::numeric_limits<float>::max()), hi(-lo);
        for (int k = 0; k < 4; ++k) {
            const glm::vec3 p = glm::vec3(f.f.place * glm::vec4((k & 1) ? h.x : -h.x, h.y, (k & 2) ? h.z : -h.z, 1.0f));
            lo = glm::min(lo, p);
            hi = glm::max(hi, p);
        }
        lo += shift_;
        hi += shift_;
        if (lo.x <= w.hi.x && hi.x >= w.lo.x && lo.z <= w.hi.z && hi.z >= w.lo.z && lo.y >= w.lo.y && lo.y < w.hi.y - 0.05f) out.push_back(floor);
    };
    if (grid_w_ > 0) {
        const int x0 = std::max(0, static_cast<int>(std::floor((w.lo.x - grid_min_.x) / cell_))), x1 = std::min(grid_w_ - 1, static_cast<int>(std::floor((w.hi.x - grid_min_.x) / cell_)));
        const int z0 = std::max(0, static_cast<int>(std::floor((w.lo.z - grid_min_.y) / cell_))), z1 = std::min(grid_h_ - 1, static_cast<int>(std::floor((w.hi.z - grid_min_.y) / cell_)));
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                const size_t c = static_cast<size_t>(z) * static_cast<size_t>(grid_w_) + static_cast<size_t>(x);
                for (uint32_t k = cell_start_[c]; k < cell_start_[c + 1]; ++k)
                    if (const int f = tris_[static_cast<size_t>(cell_tris_[k])].floor; f >= 0) add(f);
            }
    }
    for (int s : loose_) if (!surfaces_[static_cast<size_t>(s)].gone) add(surfaces_[static_cast<size_t>(s)].floor);
}

namespace {
// The tiles of a surface that a piece of the world reaches into.
template <class Surface, class CellOn> bool tiles_in(const Surface& s, const CellOn& cell_on, const glm::vec3& lo, const glm::vec3& hi, glm::ivec4& out) {
    glm::vec2 a(std::numeric_limits<float>::max()), b(-a);
    for (int k = 0; k < 4; ++k) {
        const glm::vec2 c = cell_on(glm::vec3((k & 1) ? hi.x : lo.x, 0.0f, (k & 2) ? hi.z : lo.z));
        a = glm::min(a, c);
        b = glm::max(b, c);
    }
    if (!(b.x >= 0.0f && b.y >= 0.0f && a.x < static_cast<float>(s.cells_x) && a.y < static_cast<float>(s.cells_z))) return false;
    const auto tile = [&](float c, int cells) { return static_cast<int>(std::clamp(c, 0.0f, static_cast<float>(cells - 1))) / s.side; };
    out = {tile(a.x, s.cells_x), tile(a.y, s.cells_z), tile(b.x, s.cells_x), tile(b.y, s.cells_z)};
    return true;
}
}  // namespace

size_t NavMesh::tiles_for(const std::vector<Change::Span>& where) const {
    NavMesh probe;                       // (only to have its surfaces made)
    probe.terrains_ = terrains_;
    probe.surfaces_ = surfaces_;
    probe.floors_   = floors_;
    std::unordered_set<uint64_t> tiles;
    std::vector<int> floors;
    for (const Change::Span& w : where) {
        floors_in(w, floors);
        for (int t = 0; t < static_cast<int>(terrains_.size()); ++t) {
            const int i = probe.surface_for_terrain(t);
            const Surface& s = probe.surfaces_[static_cast<size_t>(i)];
            if (glm::ivec4 r; tiles_in(s, [&](const glm::vec3& p) { return cell_on(s, p); }, w.lo, w.hi, r))
                for (int z = r.y; z <= r.w; ++z) for (int x = r.x; x <= r.z; ++x) tiles.insert(tile_key(i, x, z));
        }
    }
    size_t n = tiles.size();
    for (int f : floors) { const Surface& s = probe.surfaces_[static_cast<size_t>(probe.surface_for_floor(f))]; n += static_cast<size_t>(s.tiles_x()) * static_cast<size_t>(s.tiles_z()); }
    return n;
}

size_t NavMesh::tile_count() const { return cut_ ? cut_->at.size() : 0; }

// ---- one tile ------------------------------------------------------------------------

void NavMesh::shape(Tile& t, const std::vector<NavBox>& boxes) const {
    const Surface& s = surfaces_[static_cast<size_t>(t.surface)];
    const int x0 = t.tx * s.side, z0 = t.tz * s.side, w = std::min(s.side, s.cells_x - x0), h = std::min(s.side, s.cells_z - z0);
    t.rects.clear();
    std::array<uint8_t, kSide * kSide> open{};
    const auto at = [&](int x, int z) -> uint8_t& { return open[static_cast<size_t>(z * kSide + x)]; };
    if (s.terrain < 0) {
        for (int z = 0; z < h; ++z) for (int x = 0; x < w; ++x) at(x, z) = 1;
    } else {
        // The terrain's own triangles: no hole, not too steep. What walls closed in them the boxes say better.
        const Terrain& ground = terrains_[static_cast<size_t>(s.terrain)];
        const NavTerrain& g = ground.g();
        const std::vector<uint8_t>& shut = g.holes.empty() ? g.closed : g.holes;
        for (int cz = 0; cz * s.sub < h; ++cz)
            for (int cx = 0; cx * s.sub < w; ++cx) {
                const int gx = x0 / s.sub + cx, gz = z0 / s.sub + cz;
                uint8_t is = shut[static_cast<size_t>(gz) * static_cast<size_t>(g.res) + static_cast<size_t>(gx)];
                const auto steep = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
                    const glm::vec3 n = glm::cross(b - a, c - a);
                    return std::fabs(n.y) < g.steepest * glm::length(n);
                };
                const glm::vec3 a = ground.corner(gx, gz), b = ground.corner(gx + 1, gz), c = ground.corner(gx, gz + 1), d = ground.corner(gx + 1, gz + 1);
                if (steep(a, c, b)) is |= 1u;
                if (steep(b, c, d)) is |= 2u;
                for (int z = 0; z < s.sub; ++z)
                    for (int x = 0; x < s.sub; ++x)
                        at(cx * s.sub + x, cz * s.sub + z) = (is & (x + z + 1 <= s.sub ? 1u : 2u)) == 0;
            }
    }
    // Its bounds, and what stands in them.
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-lo);
    for (int k = 0; k < 4; ++k) {
        const glm::vec3 p = point_on(s, static_cast<float>(x0 + ((k & 1) ? w : 0)), static_cast<float>(z0 + ((k & 2) ? h : 0)));
        lo = glm::min(lo, p);
        hi = glm::max(hi, p);
    }
    t.lo = glm::vec2(lo.x - shift_.x, lo.z - shift_.z);
    t.hi = glm::vec2(hi.x - shift_.x, hi.z - shift_.z);
    std::vector<const NavBox*> here;
    for (const NavBox& b : boxes) if (b.lo.x <= hi.x && b.hi.x >= lo.x && b.lo.z <= hi.z && b.hi.z >= lo.z) here.push_back(&b);
    if (!here.empty())
        for (int z = 0; z < h; ++z)
            for (int x = 0; x < w; ++x) {
                if (!at(x, z)) continue;
                const glm::vec3 p = point_on(s, static_cast<float>(x0 + x) + 0.5f, static_cast<float>(z0 + z) + 0.5f);
                for (const NavBox* b : here) if (b->over(p)) { at(x, z) = 0; break; }
            }
    // As few rectangles as it takes: each from the first free cell as far as it goes.
    for (int z = 0; z < h; ++z)
        for (int x = 0; x < w; ++x) {
            if (!at(x, z)) continue;
            int x1 = x + 1, z1 = z + 1;
            while (x1 < w && at(x1, z)) ++x1;
            const auto row_free = [&](int r) { for (int i = x; i < x1; ++i) if (!at(i, r)) return false; return true; };
            while (z1 < h && row_free(z1)) ++z1;
            for (int j = z; j < z1; ++j) for (int i = x; i < x1; ++i) at(i, j) = 0;
            if (t.rects.size() + 1 < static_cast<size_t>(kRects))
                t.rects.push_back({static_cast<uint16_t>(x), static_cast<uint16_t>(z), static_cast<uint16_t>(x1), static_cast<uint16_t>(z1)});
        }
}

void NavMesh::link(Tile& t, int number, const Cut& cut) const {
    const Surface& s = surfaces_[static_cast<size_t>(t.surface)];
    const int x0 = t.tx * s.side, z0 = t.tz * s.side;
    std::array<int16_t, kSide * kSide> whose;
    whose.fill(-1);
    for (size_t r = 0; r < t.rects.size(); ++r)
        for (int z = t.rects[r].z0; z < t.rects[r].z1; ++z) for (int x = t.rects[r].x0; x < t.rects[r].x1; ++x) whose[static_cast<size_t>(z * kSide + x)] = static_cast<int16_t>(r);
    const float beyond = kBeyond / std::max(1e-6f, std::min(glm::distance(point_on(s, 0, 0), point_on(s, 1, 0)), glm::distance(point_on(s, 0, 0), point_on(s, 0, 1))));
    // What lies across the side of a cell: x, z the cell behind it, px, pz the point just behind its middle.
    const auto across = [&](int x, int z, float px, float pz) -> int {
        if (x >= x0 && z >= z0 && x < std::min(x0 + s.side, s.cells_x) && z < std::min(z0 + s.side, s.cells_z)) {
            const int r = whose[static_cast<size_t>((z - z0) * kSide + (x - x0))];
            return r < 0 ? -1 : node_of(number, r);
        }
        if (x >= 0 && z >= 0 && x < s.cells_x && z < s.cells_z) {
            const auto it = cut.at.find(tile_key(t.surface, x / s.side, z / s.side));
            if (it != cut.at.end()) return tile_node_at(t.surface, point_on(s, static_cast<float>(x) + 0.5f, static_cast<float>(z) + 0.5f), cut);
            if (s.terrain < 0) return -1;
            const Terrain& g = terrains_[static_cast<size_t>(s.terrain)];
            const int   cx = x / s.sub, cz = z / s.sub;
            const float u = px / static_cast<float>(s.sub) - static_cast<float>(cx), v = pz / static_cast<float>(s.sub) - static_cast<float>(cz);
            const int   k = 2 * (cz * g.g().res + cx) + (u + v <= 1.0f ? 0 : 1);
            return g.island(k) >= 0 ? g.first + k : -1;
        }
        return holding(point_on(s, px, pz), kStep, &cut);      // the ground ends here
    };
    t.first.clear();
    t.links.clear();
    for (size_t r = 0; r < t.rects.size(); ++r) {
        t.first.push_back(static_cast<uint32_t>(t.links.size()));
        const Tile::Rect& q = t.rects[r];
        const glm::vec3 middle = point_on(s, static_cast<float>(x0) + static_cast<float>(q.x0 + q.x1) * 0.5f, static_cast<float>(z0) + static_cast<float>(q.z0 + q.z1) * 0.5f);
        for (int side = 0; side < 4; ++side) {
            const bool along_z = side < 2;                   // 0, 1: its sides at the least and the greatest x; 2, 3: at z
            const int  line = along_z ? x0 + (side == 0 ? q.x0 : q.x1) : z0 + (side == 2 ? q.z0 : q.z1);
            const int  from = along_z ? z0 + q.z0 : x0 + q.x0, until = along_z ? z0 + q.z1 : x0 + q.x1;
            const int  behind = (side & 1) ? line : line - 1;
            const float just = static_cast<float>(line) + ((side & 1) ? beyond : -beyond);
            int to = -1, begun = from;
            const auto close = [&](int end) {
                if (to < 0 || end == begun) return;
                glm::vec3 a = along_z ? point_on(s, static_cast<float>(line), static_cast<float>(begun)) : point_on(s, static_cast<float>(begun), static_cast<float>(line));
                glm::vec3 b = along_z ? point_on(s, static_cast<float>(line), static_cast<float>(end)) : point_on(s, static_cast<float>(end), static_cast<float>(line));
                if (area2(a, b, middle) > 0.0f) std::swap(a, b);      // as a triangle's corners: the inside is left of a -> b
                t.links.push_back({to, a - shift_, b - shift_, static_cast<uint8_t>(side), static_cast<uint16_t>(begun - from), static_cast<uint16_t>(end - from)});
            };
            for (int i = from; i < until; ++i) {
                const float m = static_cast<float>(i) + 0.5f;
                const int now = along_z ? across(behind, i, just, m) : across(i, behind, m, just);
                if (now != to) { close(i); to = now; begun = i; }
            }
            close(until);
        }
    }
    t.first.push_back(static_cast<uint32_t>(t.links.size()));
}

// ---- what hangs together -----------------------------------------------------------------

void NavMesh::count_islands(Cut& cut) {
    cut.first.assign(cut.tiles.size(), 0);
    int rects = 0;
    for (size_t t = 0; t < cut.tiles.size(); ++t) { cut.first[t] = rects; if (cut.tiles[t]) rects += static_cast<int>(cut.tiles[t]->rects.size()); }
    rects_ = static_cast<size_t>(rects);
    std::vector<int> up(static_cast<size_t>(rects));
    for (int i = 0; i < rects; ++i) up[static_cast<size_t>(i)] = i;
    std::unordered_map<int, int> named;             // an island of triangles -> its place behind the rectangles
    const auto place = [&](int i) { const auto [it, fresh] = named.try_emplace(i, static_cast<int>(up.size())); if (fresh) up.push_back(it->second); return it->second; };
    const auto first_of = [&](int i) { while (up[static_cast<size_t>(i)] != i) i = up[static_cast<size_t>(i)] = up[static_cast<size_t>(up[static_cast<size_t>(i)])]; return i; };
    const auto join = [&](int a, int b) { a = first_of(a); b = first_of(b); if (a != b) up[static_cast<size_t>(std::max(a, b))] = std::min(a, b); };
    const auto raw = [&](int tri) { const Terrain* t = terrain_of(tri); return t ? t->island(tri - t->first) : tris_[static_cast<size_t>(tri)].island; };
    const auto place_of = [&](int n) { return is_tile(n) ? cut.first[static_cast<size_t>((n - kTile) / kRects)] + rect_of(n) : place(raw(n)); };
    for (const auto& [key, over] : seams_) { const int tri = static_cast<int>(key / 4u); if (!dead(tri) && !dead(over)) join(place(raw(tri)), place(raw(over))); }
    cut.into.clear();
    for (size_t t = 0; t < cut.tiles.size(); ++t) {
        if (!cut.tiles[t]) continue;
        const Tile& tile = *cut.tiles[t];
        for (size_t r = 0; r < tile.rects.size(); ++r)
            for (uint32_t i = tile.first[r]; i < tile.first[r + 1]; ++i) {
                const Tile::Link& l = tile.links[i];
                join(cut.first[t] + static_cast<int>(r), place_of(l.to));
                if (is_tile(l.to) && cut.tiles[static_cast<size_t>((l.to - kTile) / kRects)]->surface == tile.surface) continue;   // that one has its own
                cut.into[l.to].push_back({node_of(static_cast<int>(t), static_cast<int>(r)), l.left, l.right});
            }
    }
    constexpr int kName = 1 << 30;                   // above every number build() gives
    cut.island.resize(static_cast<size_t>(rects));
    for (int i = 0; i < rects; ++i) cut.island[static_cast<size_t>(i)] = kName + first_of(i);
    joined_.clear();
    for (const auto& [i, at] : named) joined_[i] = kName + first_of(at);
}

// ---- cutting -------------------------------------------------------------------------------

size_t NavMesh::cut(const std::vector<NavBox>& boxes, const Change& change) {
    if (change.empty() || (tris_.empty() && terrains_.empty() && change.come.empty())) return 0;
    auto next = cut_ ? std::make_shared<Cut>(*cut_) : std::make_shared<Cut>();
    std::vector<int> fresh;
    std::vector<std::pair<glm::vec2, glm::vec2>> moved;             // where tiles were taken away or come
    std::unordered_set<int> has, wider;                             // the numbers in `fresh`; terrains of which more is covered
    size_t next_free = 0;
    const auto number_for = [&] {
        while (next_free < next->tiles.size() && next->tiles[next_free]) ++next_free;
        if (next_free == next->tiles.size()) next->tiles.push_back(nullptr);
        return static_cast<int>(next_free);
    };
    const auto want = [&](int surface, int tx, int tz) {
        int& n = next->at.try_emplace(tile_key(surface, tx, tz), -1).first->second;
        if (n < 0) {
            n = number_for();
            if (const int t = surfaces_[static_cast<size_t>(surface)].terrain; t >= 0) wider.insert(t);
        } else if (has.count(n)) return;
        auto tile = std::make_shared<Tile>();
        tile->surface = surface; tile->tx = tx; tile->tz = tz;
        next->tiles[static_cast<size_t>(n)] = tile;                 // (its place is taken; the rest follows)
        has.insert(n);
        fresh.push_back(n);
    };
    const auto want_all = [&](int surface) {
        const int w = surfaces_[static_cast<size_t>(surface)].tiles_x(), h = surfaces_[static_cast<size_t>(surface)].tiles_z();
        for (int z = 0; z < h; ++z) for (int x = 0; x < w; ++x) want(surface, x, z);
    };
    const auto unlist = [&](int floor) {
        for (Tri& t : tris_) if (t.floor == floor && t.island >= 0) { t.island = -1; --listed_; }
    };

    // Floors that are gone, and new ones.
    for (std::uint32_t id : change.gone)
        for (size_t f = 0; f < floors_.size(); ++f) {
            Floor& floor = floors_[f];
            if (floor.gone || floor.f.id != id) continue;
            floor.gone = true;
            if (floor.surface < 0) {
                for (const Tri& t : tris_) if (t.floor == static_cast<int>(f)) {
                    const glm::vec3 lo = glm::min(t.v[0], glm::min(t.v[1], t.v[2])) - shift_, hi = glm::max(t.v[0], glm::max(t.v[1], t.v[2])) - shift_;
                    moved.emplace_back(glm::vec2(lo.x, lo.z), glm::vec2(hi.x, hi.z));
                }
                unlist(static_cast<int>(f));
                continue;
            }
            Surface& s = surfaces_[static_cast<size_t>(floor.surface)];
            s.gone = true;
            for (int z = 0; z < s.tiles_z(); ++z)
                for (int x = 0; x < s.tiles_x(); ++x) {
                    const auto it = next->at.find(tile_key(floor.surface, x, z));
                    if (it == next->at.end()) continue;
                    const Tile& t = *next->tiles[static_cast<size_t>(it->second)];
                    moved.emplace_back(t.lo, t.hi);
                    next->tiles[static_cast<size_t>(it->second)].reset();
                    next->at.erase(it);
                }
            next_free = 0;
        }
    loose_.erase(std::remove_if(loose_.begin(), loose_.end(), [&](int s) { return surfaces_[static_cast<size_t>(s)].gone; }), loose_.end());
    for (NavFloor f : change.come) {
        if (!NavTerrain::stands_upright(f.place) || !(f.half.x > 0.0f && f.half.z > 0.0f)) continue;
        f.place[3] -= glm::vec4(shift_, 0.0f);
        floors_.push_back({f});
        const int s = surface_for_floor(static_cast<int>(floors_.size()) - 1);
        loose_.push_back(s);
        want_all(s);
    }

    // The tiles that something has changed in.
    std::vector<int> floors;
    for (const Change::Span& w : change.where) {
        floors.clear();
        floors_in(w, floors);
        for (int f : floors) {
            const bool whole = floors_[static_cast<size_t>(f)].surface >= 0;
            if (!whole) {
                // Nothing was cut here yet: only when something stands there now.
                const bool needed = std::any_of(boxes.begin(), boxes.end(), [&](const NavBox& b) {
                    return b.lo.x <= w.hi.x && b.hi.x >= w.lo.x && b.lo.z <= w.hi.z && b.hi.z >= w.lo.z && b.lo.y <= w.hi.y && b.hi.y >= w.lo.y;
                });
                if (!needed) continue;
                unlist(f);
                want_all(surface_for_floor(f));
                continue;
            }
            const int i = floors_[static_cast<size_t>(f)].surface;
            const Surface& s = surfaces_[static_cast<size_t>(i)];
            if (glm::ivec4 r; tiles_in(s, [&](const glm::vec3& p) { return cell_on(s, p); }, w.lo, w.hi, r))
                for (int z = r.y; z <= r.w; ++z) for (int x = r.x; x <= r.z; ++x) want(i, x, z);
        }
        for (int t = 0; t < static_cast<int>(terrains_.size()); ++t) {
            const int i = surface_for_terrain(t);
            const Surface s = surfaces_[static_cast<size_t>(i)];
            if (glm::ivec4 r; tiles_in(s, [&](const glm::vec3& p) { return cell_on(s, p); }, w.lo, w.hi, r))
                for (int z = r.y; z <= r.w; ++z) for (int x = r.x; x <= r.z; ++x) want(i, x, z);
        }
    }

    // What they look like now.
    for (int n : fresh) {
        auto tile = std::make_shared<Tile>(*next->tiles[static_cast<size_t>(n)]);
        shape(*tile, boxes);
        moved.emplace_back(tile->lo, tile->hi);
        next->tiles[static_cast<size_t>(n)] = std::move(tile);
    }
    // The triangles below new ones count no more.
    for (int t : wider) {
        Terrain& g = terrains_[static_cast<size_t>(t)];
        const Surface& s = surfaces_[static_cast<size_t>(g.surface)];
        std::vector<uint8_t> shut = g.g().closed;
        const int cells = s.side / s.sub, res = g.g().res;
        for (const auto& tile : next->tiles) {
            if (!tile || tile->surface != g.surface) continue;
            for (int z = tile->tz * cells; z < std::min(res, (tile->tz + 1) * cells); ++z)
                for (int x = tile->tx * cells; x < std::min(res, (tile->tx + 1) * cells); ++x) shut[static_cast<size_t>(z) * static_cast<size_t>(res) + static_cast<size_t>(x)] = 3u;
        }
        terrain_tris_ -= g.open;
        g.find_islands(shut);
        terrain_tris_ += g.open;
    }
    // They and all they touch are joined anew.
    for (size_t n = 0; n < next->tiles.size(); ++n) {
        if (!next->tiles[n]) continue;
        const Tile& t = *next->tiles[n];
        constexpr float kTouch = 0.1f;
        if (!has.count(static_cast<int>(n)) &&
            std::none_of(moved.begin(), moved.end(), [&](const auto& m) {
                return t.lo.x <= m.second.x + kTouch && t.hi.x >= m.first.x - kTouch && t.lo.y <= m.second.y + kTouch && t.hi.y >= m.first.y - kTouch;
            })) continue;
        auto tile = std::make_shared<Tile>(t);
        link(*tile, static_cast<int>(n), *next);
        next->tiles[n] = std::move(tile);
    }
    count_islands(*next);
    cut_ = std::move(next);
    version_ = ground_ = next_version();
    return fresh.size();
}

// ---- for a picture of it ---------------------------------------------------------------------

void NavMesh::tile_sides_near(const glm::vec3& p, float radius, const std::function<void(const glm::vec3&, const glm::vec3&, bool)>& each) const {
    for (size_t n = 0; n < cut_->tiles.size(); ++n) {
        if (!cut_->tiles[n]) continue;
        const Tile& t = *cut_->tiles[n];
        if (t.lo.x + shift_.x > p.x + radius || t.hi.x + shift_.x < p.x - radius || t.lo.y + shift_.z > p.z + radius || t.hi.y + shift_.z < p.z - radius) continue;
        const Surface& s = surfaces_[static_cast<size_t>(t.surface)];
        for (size_t r = 0; r < t.rects.size(); ++r) {
            const Tile::Rect& q = t.rects[r];
            uint32_t i = t.first[r];
            for (int side = 0; side < 4; ++side) {
                const bool along_z = side < 2;
                const float line = static_cast<float>(along_z ? t.tx * s.side + (side == 0 ? q.x0 : q.x1) : t.tz * s.side + (side == 2 ? q.z0 : q.z1));
                const int from = along_z ? t.tz * s.side + q.z0 : t.tx * s.side + q.x0, length = along_z ? q.z1 - q.z0 : q.x1 - q.x0;
                const auto point = [&](int at) { const float c = static_cast<float>(from + at); return along_z ? point_on(s, line, c) : point_on(s, c, line); };
                int done = 0;
                for (; i < t.first[r + 1] && t.links[i].side == side; ++i) {
                    const Tile::Link& l = t.links[i];
                    if (l.from > done) each(point(done), point(l.from), true);
                    if (l.to > node_of(static_cast<int>(n), static_cast<int>(r)) || !is_tile(l.to)) each(l.right + shift_, l.left + shift_, false);
                    done = l.until;
                }
                if (done < length) each(point(done), point(length), true);
            }
        }
    }
}

}  // namespace schizo::ai
