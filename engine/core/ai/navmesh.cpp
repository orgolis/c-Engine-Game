// ============================================================================
// navmesh.cpp — triangle navmesh build + A* + funnel. See navmesh.h.
// ============================================================================

#include "ai/navmesh.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
#include <utility>

namespace schizo::ai {

namespace {

// 2D (XZ) signed area of triangle (a,b,c); >0 = c left of a->b.
float area2(const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
    return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x);
}

bool point_in_tri_xz(const glm::vec3& p, const glm::vec3& a, const glm::vec3& b,
                     const glm::vec3& c) {
    const float d1 = area2(p, a, b);
    const float d2 = area2(p, b, c);
    const float d3 = area2(p, c, a);
    const bool neg = (d1 < 0) || (d2 < 0) || (d3 < 0);
    const bool pos = (d1 > 0) || (d2 > 0) || (d3 > 0);
    return !(neg && pos);   // all same sign (or zero) → inside/on edge
}

// Quantised vertex key for edge welding.
uint64_t vkey(const glm::vec3& v, float inv_eps) {
    auto q = [&](float f) { return static_cast<int64_t>(std::llround(f * inv_eps)); };
    uint64_t h = 1469598103934665603ull;
    for (int64_t c : {q(v.x), q(v.y), q(v.z)}) {
        h ^= static_cast<uint64_t>(c); h *= 1099511628211ull;
    }
    return h;
}

float dist_xz(const glm::vec3& a, const glm::vec3& b) {
    const float dx = a.x - b.x, dz = a.z - b.z;
    return std::sqrt(dx * dx + dz * dz);
}

// What a search knows of the triangles it has looked at -- of those only. It used
// to keep three arrays as long as the mesh: in a world with eight million
// triangles, filling them took longer than any search.
class SearchNodes {
public:
    struct Node { int tri; int came; float g; bool closed; };

    void clear() {
        if (nodes_.size() * 8 < slots_.size())
            // The last one first: one that was put past a taken place is only found while that one is still there.
            for (size_t i = nodes_.size(); i-- > 0;) slots_[find(nodes_[i].tri)] = 0;
        else
            std::fill(slots_.begin(), slots_.end(), 0u);
        nodes_.clear();
        if (slots_.empty()) slots_.assign(1024, 0u);
    }
    // The node of a triangle, made if there is none. Its number stays; a
    // reference to it does not, past the next call.
    uint32_t of(int tri) {
        size_t s = find(tri);
        if (slots_[s] == 0) {
            if ((nodes_.size() + 1) * 2 > slots_.size()) { grow(); s = find(tri); }
            nodes_.push_back({tri, -1, std::numeric_limits<float>::max(), false});
            slots_[s] = static_cast<uint32_t>(nodes_.size());
        }
        return slots_[s] - 1;
    }
    Node& operator[](uint32_t i) { return nodes_[i]; }

private:
    size_t find(int tri) const {
        const size_t mask = slots_.size() - 1;
        size_t s = (static_cast<uint32_t>(tri) * 2654435769u) >> 7 & mask;
        while (slots_[s] != 0 && nodes_[slots_[s] - 1].tri != tri) s = (s + 1) & mask;
        return s;
    }
    void grow() {
        slots_.assign(slots_.size() * 2, 0u);
        for (size_t i = 0; i < nodes_.size(); ++i) slots_[find(nodes_[i].tri)] = static_cast<uint32_t>(i) + 1;
    }
    std::vector<Node>     nodes_;
    std::vector<uint32_t> slots_;   // number of a node + 1; 0: free
};

} // namespace

// ---- a terrain -------------------------------------------------------------

void NavMesh::Terrain::corners(int k, glm::vec3 (&v)[3]) const {
    const int cell = k >> 1, x = cell % g.res, z = cell / g.res;
    if ((k & 1) == 0) { v[0] = corner(x, z);     v[1] = corner(x, z + 1); v[2] = corner(x + 1, z); }
    else              { v[0] = corner(x + 1, z); v[1] = corner(x, z + 1); v[2] = corner(x + 1, z + 1); }
    if (mirrored) std::swap(v[1], v[2]);
}

int NavMesh::Terrain::neighbor(int k, int edge) const {
    if (mirrored) edge = 2 - edge;   // with two corners swapped, the first and the last edge trade places
    const int cell = k >> 1, x = cell % g.res;
    int n = kEnd;
    if ((k & 1) == 0) {
        if (edge == 0)      { if (x > 0) n = k - 1; }                         // the second one of the cell before it in x
        else if (edge == 1) n = k + 1;                                        // across the cell's diagonal
        else                { if (cell >= g.res) n = k + 1 - 2 * g.res; }     // the second one of the cell before it in z
    } else {
        if (edge == 0)      n = k - 1;
        else if (edge == 1) { if (cell < g.res * (g.res - 1)) n = k - 1 + 2 * g.res; }
        else                { if (x + 1 < g.res) n = k + 1; }
    }
    return n == kEnd ? kEnd : island[static_cast<size_t>(n)] >= 0 ? n : kClosed;
}

// Which triangles hang together. Each points to one with a smaller number that it
// is joined to, the first of an island to itself; at the end all point to the first.
void NavMesh::Terrain::find_islands(int first_island) {
    std::vector<int32_t>& up = island;
    auto first_of = [&up](int32_t k) {
        while (up[static_cast<size_t>(k)] != k) {
            up[static_cast<size_t>(k)] = up[static_cast<size_t>(up[static_cast<size_t>(k)])];
            k = up[static_cast<size_t>(k)];
        }
        return k;
    };
    auto join = [&](int32_t a, int32_t b) {
        a = first_of(a); b = first_of(b);
        if (a < b) up[static_cast<size_t>(b)] = a; else up[static_cast<size_t>(a)] = b;
    };
    const size_t cells = static_cast<size_t>(g.res) * static_cast<size_t>(g.res);
    up.resize(cells * 2);
    for (size_t c = 0; c < cells; ++c) {
        const int32_t k = static_cast<int32_t>(c * 2);
        const bool first_open = (g.closed[c] & 1u) == 0, second_open = (g.closed[c] & 2u) == 0;
        up[c * 2]     = first_open ? k : -1;
        up[c * 2 + 1] = second_open ? k + 1 : -1;
        if (first_open) {   // its neighbours that already have a number
            if (c % static_cast<size_t>(g.res) != 0 && up[c * 2 - 1] >= 0) join(k, k - 1);
            if (c >= static_cast<size_t>(g.res)) { const int32_t n = k + 1 - 2 * g.res; if (up[static_cast<size_t>(n)] >= 0) join(k, n); }
            if (second_open) join(k, k + 1);
        }
    }
    for (int32_t& u : up) if (u >= 0) u = up[static_cast<size_t>(u)];   // smaller numbers are done already
    if (first_island > 0) for (int32_t& u : up) if (u >= 0) u += first_island;
}

// ---- both kinds of triangle --------------------------------------------------

const NavMesh::Terrain* NavMesh::terrain_of(int tri) const {
    if (tri < static_cast<int>(tris_.size())) return nullptr;
    size_t i = terrains_.size() - 1;
    while (i > 0 && tri < terrains_[i].first) --i;
    return &terrains_[i];
}

void NavMesh::corners(int tri, glm::vec3 (&v)[3]) const {
    if (const Terrain* t = terrain_of(tri)) { t->corners(tri - t->first, v); return; }
    const Tri& t = tris_[static_cast<size_t>(tri)];
    v[0] = t.v[0]; v[1] = t.v[1]; v[2] = t.v[2];
}

glm::vec3 NavMesh::centroid(int tri) const {
    if (!terrain_of(tri)) return tris_[static_cast<size_t>(tri)].centroid;
    glm::vec3 v[3];
    corners(tri, v);
    return (v[0] + v[1] + v[2]) / 3.0f;
}

int NavMesh::neighbor(int tri, int edge) const {
    const Terrain* t = terrain_of(tri);
    if (!t) return tris_[static_cast<size_t>(tri)].neighbor[edge];
    const int n = t->neighbor(tri - t->first, edge);
    if (n >= 0) return n + t->first;
    if (n == Terrain::kClosed || seams_.empty()) return -1;
    const auto over = seams_.find(seam_key(tri, edge));
    return over == seams_.end() ? -1 : over->second;
}

int NavMesh::island(int tri) const {
    const Terrain* t = terrain_of(tri);
    const int i = t ? t->island[static_cast<size_t>(tri - t->first)] : tris_[static_cast<size_t>(tri)].island;
    const auto one = joined_.find(i);
    return one == joined_.end() ? i : one->second;
}

bool NavMesh::build(const std::vector<glm::vec3>& tv, float weld_eps, std::vector<NavTerrain> terrains) {
    tris_.clear();
    terrains_.clear();
    terrain_tris_ = 0;
    seams_.clear();
    joined_.clear();
    version_ = next_version();
    const size_t n = tv.size() / 3;
    tris_.reserve(n);
    for (size_t t = 0; t < n; ++t) {
        Tri tri;
        tri.v[0] = tv[t * 3 + 0];
        tri.v[1] = tv[t * 3 + 1];
        tri.v[2] = tv[t * 3 + 2];
        // Normalise to CCW-from-above (+Y up) so edge i has the interior on its
        // left → portal left/right are consistent in the funnel.
        const glm::vec3 nrm = glm::cross(tri.v[1] - tri.v[0], tri.v[2] - tri.v[0]);
        if (nrm.y < 0.0f) std::swap(tri.v[1], tri.v[2]);
        tri.centroid = (tri.v[0] + tri.v[1] + tri.v[2]) / 3.0f;
        tris_.push_back(tri);
    }

    // Adjacency: map each undirected edge (welded endpoints) → (tri, edge).
    const float inv_eps = 1.0f / std::max(weld_eps, 1e-6f);
    struct EdgeRef { int tri; int edge; };
    std::unordered_map<uint64_t, EdgeRef> edge_map;
    edge_map.reserve(tris_.size() * 3);
    auto edge_key = [inv_eps](const glm::vec3& a, const glm::vec3& b) {
        // Order-INDEPENDENT edge key: the same physical edge is (a,b) in one
        // triangle and (b,a) in its neighbour, so combine symmetrically
        // (min/max) — an asymmetric mix would never match and leave every
        // triangle islanded (no adjacency → no path).
        const uint64_t ka = vkey(a, inv_eps), kb = vkey(b, inv_eps);
        const uint64_t lo = std::min(ka, kb), hi = std::max(ka, kb);
        return lo * 0x9E3779B97F4A7C15ull ^ hi;
    };
    for (int t = 0; t < static_cast<int>(tris_.size()); ++t) {
        for (int e = 0; e < 3; ++e) {
            const uint64_t key = edge_key(tris_[t].v[e], tris_[t].v[(e + 1) % 3]);
            auto it = edge_map.find(key);
            if (it == edge_map.end()) {
                edge_map[key] = {t, e};
            } else {
                tris_[t].neighbor[e] = it->second.tri;
                tris_[it->second.tri].neighbor[it->second.edge] = t;
            }
        }
    }
    // Cache connectivity once: unreachable island queries must not flood A*.
    std::vector<int> pending;
    int islands = 0;
    for (int root = 0; root < static_cast<int>(tris_.size()); ++root) {
        if (tris_[root].island >= 0) continue;
        tris_[root].island = islands;
        pending.push_back(root);
        while (!pending.empty()) {
            const int t = pending.back(); pending.pop_back();
            for (int neighbor : tris_[t].neighbor) if (neighbor >= 0 && tris_[neighbor].island < 0) {
                tris_[neighbor].island = islands;
                pending.push_back(neighbor);
            }
        }
        ++islands;
    }
    build_grid();

    int number = static_cast<int>(tris_.size());
    for (NavTerrain& in : terrains) {
        if (!in.ok() || !NavTerrain::stands_upright(in.model)) continue;
        Terrain t;
        t.g = std::move(in);
        t.first = number;
        const glm::mat2 to_world(t.g.model[0][0], t.g.model[0][2], t.g.model[2][0], t.g.model[2][2]);
        const float det = glm::determinant(to_world);
        if (det == 0.0f) continue;                // flattened to a line
        t.mirrored = det < 0.0f;
        t.to_local = glm::inverse(to_world);
        t.at       = glm::vec2(t.g.model[3][0], t.g.model[3][2]);
        // The least a metre is stretched to: the inverse stretches by the most of its length.
        const float most = std::sqrt(glm::dot(t.to_local[0], t.to_local[0]) + glm::dot(t.to_local[1], t.to_local[1]));
        t.reach = 1.0f / std::max(most, 1e-12f);
        t.find_islands(islands);
        size_t open = 0;
        for (int32_t i : t.island) open += i >= 0 ? 1 : 0;
        if (open == 0) continue;
        std::vector<uint8_t>().swap(t.g.closed);   // the islands say it now
        const int count = static_cast<int>(t.island.size());
        islands += count;
        number += count;
        terrain_tris_ += open;
        terrains_.push_back(std::move(t));
    }

    // The seams: a border's edge that lies on another terrain's, or on a listed triangle's.
    auto counts_as = [this](int i) {
        for (auto it = joined_.find(i); it != joined_.end() && it->second != i; it = joined_.find(i)) i = it->second;
        return i;
    };
    auto link = [this](int tri, int edge, int over) {
        if (terrain_of(tri)) seams_[seam_key(tri, edge)] = over;
        else                 tris_[static_cast<size_t>(tri)].neighbor[edge] = over;
    };
    auto border = [&](const Terrain& t, int k) {
        if (t.island[static_cast<size_t>(k)] < 0) return;
        glm::vec3 v[3];
        t.corners(k, v);
        for (int e = 0; e < 3; ++e) {
            if (t.neighbor(k, e) != Terrain::kEnd) continue;
            const auto [it, fresh] = edge_map.try_emplace(edge_key(v[e], v[(e + 1) % 3]), EdgeRef{t.first + k, e});
            if (fresh) continue;
            const EdgeRef other = it->second;
            link(t.first + k, e, other.tri);
            link(other.tri, other.edge, t.first + k);
            const int a = counts_as(island(t.first + k)), b = counts_as(island(other.tri));
            joined_[a] = a;
            if (a != b) joined_[b] = a;
        }
    };
    if (terrains_.size() + tris_.size() > 1)
        for (const Terrain& t : terrains_)
            for (int i = 0; i < t.g.res; ++i) {
                const int last = t.g.res - 1;
                border(t, 2 * i);                          // z = 0: the cells' first triangles
                border(t, 2 * (last * t.g.res + i) + 1);   // z = last: their second ones
                if (i > 0) border(t, 2 * (i * t.g.res));   // x = 0 (the corner's was the first above)
                if (i < last) border(t, 2 * (i * t.g.res + last) + 1);
            }
    for (auto& [i, one] : joined_) one = counts_as(i);
    return !empty();
}

void NavMesh::build_grid() {
    cell_start_.clear();
    cell_tris_.clear();
    grid_w_ = grid_h_ = 0;
    if (tris_.empty()) return;
    glm::vec2 mn(std::numeric_limits<float>::max()), mx(-std::numeric_limits<float>::max());
    for (const Tri& t : tris_)
        for (const glm::vec3& v : t.v) { mn = glm::min(mn, glm::vec2(v.x, v.z)); mx = glm::max(mx, glm::vec2(v.x, v.z)); }
    const glm::vec2 ext = glm::max(mx - mn, glm::vec2(1e-3f));
    // About eight triangles a cell; never more than ~4M cells.
    cell_ = std::clamp(std::sqrt(ext.x * ext.y / static_cast<float>(tris_.size()) * 8.0f), 0.25f, 256.0f);
    while ((ext.x / cell_ + 1.0f) * (ext.y / cell_ + 1.0f) > 4.0e6f) cell_ *= 1.5f;
    grid_min_ = mn;
    grid_w_ = static_cast<int>(ext.x / cell_) + 1;
    grid_h_ = static_cast<int>(ext.y / cell_) + 1;
    const size_t cells = static_cast<size_t>(grid_w_) * grid_h_;
    auto span = [&](const Tri& t, int& x0, int& z0, int& x1, int& z1) {
        float ax = t.v[0].x, bx = t.v[0].x, az = t.v[0].z, bz = t.v[0].z;
        for (int k = 1; k < 3; ++k) { ax = std::min(ax, t.v[k].x); bx = std::max(bx, t.v[k].x); az = std::min(az, t.v[k].z); bz = std::max(bz, t.v[k].z); }
        x0 = std::clamp(static_cast<int>((ax - grid_min_.x) / cell_), 0, grid_w_ - 1);
        x1 = std::clamp(static_cast<int>((bx - grid_min_.x) / cell_), 0, grid_w_ - 1);
        z0 = std::clamp(static_cast<int>((az - grid_min_.y) / cell_), 0, grid_h_ - 1);
        z1 = std::clamp(static_cast<int>((bz - grid_min_.y) / cell_), 0, grid_h_ - 1);
    };
    std::vector<uint32_t> count(cells + 1, 0);
    for (const Tri& t : tris_) {
        int x0, z0, x1, z1;
        span(t, x0, z0, x1, z1);
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) ++count[static_cast<size_t>(z) * grid_w_ + x];
    }
    cell_start_.assign(cells + 1, 0);
    for (size_t c = 0; c < cells; ++c) cell_start_[c + 1] = cell_start_[c] + count[c];
    cell_tris_.assign(cell_start_[cells], -1);
    std::vector<uint32_t> fill(cell_start_.begin(), cell_start_.end() - 1);
    for (int i = 0; i < static_cast<int>(tris_.size()); ++i) {
        int x0, z0, x1, z1;
        span(tris_[i], x0, z0, x1, z1);
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) cell_tris_[fill[static_cast<size_t>(z) * grid_w_ + x]++] = i;
    }
}

// Of the triangles that hold p (XZ), the nearest in height; -1: none does.
int NavMesh::holding(const glm::vec3& p) const {
    int   best = -1;
    float bd   = std::numeric_limits<float>::max();
    auto look = [&](int tri, const glm::vec3 (&v)[3]) {
        if (!point_in_tri_xz(p, v[0], v[1], v[2])) return;
        const float d = std::fabs(height_on(tri, p) - p.y);
        if (d < bd) { bd = d; best = tri; }
    };
    if (grid_w_ > 0) {
        const int cx = static_cast<int>(std::floor((p.x - grid_min_.x) / cell_));
        const int cz = static_cast<int>(std::floor((p.z - grid_min_.y) / cell_));
        if (cx >= 0 && cz >= 0 && cx < grid_w_ && cz < grid_h_) {
            const size_t c = static_cast<size_t>(cz) * grid_w_ + cx;
            for (uint32_t k = cell_start_[c]; k < cell_start_[c + 1]; ++k) look(cell_tris_[k], tris_[static_cast<size_t>(cell_tris_[k])].v);
        }
    }
    for (const Terrain& t : terrains_) {
        // On an edge p belongs to both sides, and which cell it falls into is up to the rounding.
        constexpr float kEdge = 0.02f;
        const glm::vec2 c = t.cell_at(p);
        if (!(c.x > -1.0f && c.y > -1.0f && c.x < static_cast<float>(t.g.res) + 1.0f && c.y < static_cast<float>(t.g.res) + 1.0f)) continue;
        const int x0 = std::max(0, static_cast<int>(std::floor(c.x - kEdge))), x1 = std::min(t.g.res - 1, static_cast<int>(std::floor(c.x + kEdge)));
        const int z0 = std::max(0, static_cast<int>(std::floor(c.y - kEdge))), z1 = std::min(t.g.res - 1, static_cast<int>(std::floor(c.y + kEdge)));
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x)
                for (int k = 2 * (z * t.g.res + x), e = k + 2; k < e; ++k) {
                    if (t.island[static_cast<size_t>(k)] < 0) continue;
                    glm::vec3 v[3];
                    t.corners(k, v);
                    look(t.first + k, v);
                }
    }
    return best;
}

uint64_t NavMesh::next_version() {
    static std::atomic<uint64_t> last{0};
    return ++last;
}

void NavMesh::sides_near(const glm::vec3& p, float radius,
                         const std::function<void(const glm::vec3& a, const glm::vec3& b, bool border)>& each) const {
    auto sides_of = [&](int tri) {
        glm::vec3 v[3];
        corners(tri, v);
        for (int e = 0; e < 3; ++e) {
            const int over = neighbor(tri, e);
            if (over < tri) {
                if (over >= 0) continue;                    // that one brings it
                each(v[e], v[(e + 1) % 3], true);
            } else each(v[e], v[(e + 1) % 3], false);
        }
    };
    // The cells of a grid from `from` to `to`; false: none.
    auto window = [](float from, float to, int n, int& a, int& b) {
        if (!(to >= 0.0f && from < static_cast<float>(n))) return false;
        a = static_cast<int>(std::max(from, 0.0f));
        b = static_cast<int>(std::min(to, static_cast<float>(n - 1)));
        return true;
    };
    int x0, x1, z0, z1;
    if (grid_w_ > 0 && window((p.x - radius - grid_min_.x) / cell_, (p.x + radius - grid_min_.x) / cell_, grid_w_, x0, x1) &&
        window((p.z - radius - grid_min_.y) / cell_, (p.z + radius - grid_min_.y) / cell_, grid_h_, z0, z1))
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                const size_t c = static_cast<size_t>(z) * grid_w_ + x;
                for (uint32_t k = cell_start_[c]; k < cell_start_[c + 1]; ++k) {
                    const Tri& t = tris_[static_cast<size_t>(cell_tris_[k])];
                    // It is in every cell it touches: taken in the first one of them.
                    const float ax = std::min({t.v[0].x, t.v[1].x, t.v[2].x}), az = std::min({t.v[0].z, t.v[1].z, t.v[2].z});
                    if (x == std::max(x0, std::clamp(static_cast<int>((ax - grid_min_.x) / cell_), 0, grid_w_ - 1)) &&
                        z == std::max(z0, std::clamp(static_cast<int>((az - grid_min_.y) / cell_), 0, grid_h_ - 1)))
                        sides_of(cell_tris_[k]);
                }
            }
    for (const Terrain& t : terrains_) {
        const glm::vec2 c = t.cell_at(p);
        const float r = radius / (t.g.size / static_cast<float>(t.g.res) * t.reach);
        if (!window(c.x - r, c.x + r, t.g.res, x0, x1) || !window(c.y - r, c.y + r, t.g.res, z0, z1)) continue;
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x)
                for (int k = 2 * (z * t.g.res + x), e = k + 2; k < e; ++k)
                    if (t.island[static_cast<size_t>(k)] >= 0) sides_of(t.first + k);
    }
}

int NavMesh::nearest_tri(const glm::vec3& p) const {
    if (const int held = holding(p); held >= 0) return held;
    // The nearest middle: rings of cells outward, until no nearer cell is left.
    int   best = -1;
    float bd   = std::numeric_limits<float>::max();
    auto rings = [&](int cx, int cz, int w, int h, float cell, float outside, auto&& in_cell) {
        const int ccx = std::clamp(cx, 0, w - 1), ccz = std::clamp(cz, 0, h - 1);
        const int rmax = std::max(w, h);
        for (int r = 0; r <= rmax; ++r) {
            if (best >= 0 && std::max((static_cast<float>(r) - 1.0f) * cell, outside) > bd) break;
            for (int z = ccz - r; z <= ccz + r; ++z) {
                if (z < 0 || z >= h) continue;
                const bool edge_row = z == ccz - r || z == ccz + r;
                for (int x = ccx - r; x <= ccx + r; x += edge_row ? 1 : 2 * std::max(r, 1))
                    if (x >= 0 && x < w) in_cell(x, z);
            }
        }
    };
    if (grid_w_ > 0) {
        const float outside = std::max({grid_min_.x - p.x, p.x - (grid_min_.x + grid_w_ * cell_),
                                         grid_min_.y - p.z, p.z - (grid_min_.y + grid_h_ * cell_), 0.0f});
        rings(static_cast<int>(std::floor((p.x - grid_min_.x) / cell_)), static_cast<int>(std::floor((p.z - grid_min_.y) / cell_)),
              grid_w_, grid_h_, cell_, outside, [&](int x, int z) {
            const size_t c = static_cast<size_t>(z) * grid_w_ + x;
            for (uint32_t k = cell_start_[c]; k < cell_start_[c + 1]; ++k) {
                const int t = cell_tris_[k];
                const float d = glm::length(tris_[static_cast<size_t>(t)].centroid - p);
                if (d < bd) { bd = d; best = t; }
            }
        });
    }
    for (const Terrain& t : terrains_) {
        const glm::vec2 c = glm::clamp(t.cell_at(p), glm::vec2(-1.0f), glm::vec2(static_cast<float>(t.g.res)));
        const float cell = t.g.size / static_cast<float>(t.g.res) * t.reach;
        rings(static_cast<int>(std::floor(c.x)), static_cast<int>(std::floor(c.y)), t.g.res, t.g.res, cell, 0.0f, [&](int x, int z) {
            for (int k = 2 * (z * t.g.res + x), e = k + 2; k < e; ++k) {
                if (t.island[static_cast<size_t>(k)] < 0) continue;
                const float d = glm::length(centroid(t.first + k) - p);
                if (d < bd) { bd = d; best = t.first + k; }
            }
        });
    }
    return best;
}

float NavMesh::height_on(int tri, const glm::vec3& p) const {
    if (tri < 0 || empty()) return p.y;
    glm::vec3 v[3];
    corners(tri, v);
    // Barycentric in XZ → interpolate Y.
    const float d = area2(v[0], v[1], v[2]);
    if (std::abs(d) < 1e-8f) return (v[0].y + v[1].y + v[2].y) / 3.0f;
    const float a = area2(p, v[1], v[2]) / d;
    const float b = area2(v[0], p, v[2]) / d;
    const float c = 1.0f - a - b;
    return a * v[0].y + b * v[1].y + c * v[2].y;
}

bool NavMesh::astar(int s, int e, const glm::vec3& start, const glm::vec3& end,
                    std::vector<int>& out) const {
    out.clear();
    if (s < 0 || e < 0) return false;
    if (s == e) { out.push_back(s); return true; }
    if (island(s) != island(e)) return false;

    static thread_local SearchNodes nodes;   // keeps its memory for the next search
    nodes.clear();

    struct Node { float f; int tri; };
    struct Cmp { bool operator()(const Node& a, const Node& b) const { return a.f > b.f; } };
    std::priority_queue<Node, std::vector<Node>, Cmp> open;

    nodes[nodes.of(s)].g = 0.0f;
    open.push({dist_xz(start, end), s});
    while (!open.empty()) {
        const int cur = open.top().tri; open.pop();
        if (cur == e) break;
        const uint32_t cn = nodes.of(cur);
        if (nodes[cn].closed) continue;
        nodes[cn].closed = true;
        const float     g_cur = nodes[cn].g;
        const glm::vec3 c_cur = centroid(cur);
        for (int k = 0; k < 3; ++k) {
            const int nb = neighbor(cur, k);
            if (nb < 0) continue;
            SearchNodes::Node& n = nodes[nodes.of(nb)];
            if (n.closed) continue;
            const glm::vec3 c_nb = centroid(nb);
            const float ng = g_cur + dist_xz(c_cur, c_nb);
            if (ng < n.g) {
                n.g = ng; n.came = cur;
                open.push({ng + dist_xz(c_nb, end), nb});
            }
        }
    }
    if (nodes[nodes.of(e)].came < 0 && s != e) return false;

    // Reconstruct.
    std::vector<int> rev;
    for (int c = e; c != -1; c = nodes[nodes.of(c)].came) { rev.push_back(c); if (c == s) break; }
    if (rev.empty() || rev.back() != s) return false;
    out.assign(rev.rbegin(), rev.rend());
    return true;
}

void NavMesh::funnel(const std::vector<int>& polys, const glm::vec3& start,
                     const glm::vec3& end, std::vector<glm::vec3>& out) const {
    out.clear();
    // Build the portal list: portal 0 = (start,start); one per adjacent poly
    // pair (left,right from the departing triangle's shared edge, CCW winding);
    // last = (end,end).
    std::vector<glm::vec3> left, right;
    left.push_back(start); right.push_back(start);
    for (size_t i = 0; i + 1 < polys.size(); ++i) {
        int shared = -1;
        for (int e = 0; e < 3; ++e) if (neighbor(polys[i], e) == polys[i + 1]) { shared = e; break; }
        if (shared < 0) continue;  // shouldn't happen for an A* path
        glm::vec3 v[3];
        corners(polys[i], v);
        // CCW-from-above: crossing edge e, v[e] is on the right, v[e+1] the left.
        right.push_back(v[shared]);
        left.push_back(v[(shared + 1) % 3]);
    }
    left.push_back(end); right.push_back(end);

    // Simple Stupid Funnel Algorithm (Mononen), XZ plane.
    std::vector<glm::vec3> pts;
    glm::vec3 apex = start, portalL = start, portalR = start;
    size_t apexIdx = 0, leftIdx = 0, rightIdx = 0;
    pts.push_back(apex);
    for (size_t i = 1; i < left.size(); ++i) {
        const glm::vec3 l = left[i], r = right[i];
        // Right side.
        if (area2(apex, portalR, r) <= 0.0f) {
            if (apex == portalR || area2(apex, portalL, r) > 0.0f) {
                portalR = r; rightIdx = i;
            } else {
                pts.push_back(portalL);
                apex = portalL; apexIdx = leftIdx;
                portalL = apex; portalR = apex; leftIdx = apexIdx; rightIdx = apexIdx;
                i = apexIdx; continue;
            }
        }
        // Left side.
        if (area2(apex, portalL, l) >= 0.0f) {
            if (apex == portalL || area2(apex, portalR, l) < 0.0f) {
                portalL = l; leftIdx = i;
            } else {
                pts.push_back(portalR);
                apex = portalR; apexIdx = rightIdx;
                portalL = apex; portalR = apex; leftIdx = apexIdx; rightIdx = apexIdx;
                i = apexIdx; continue;
            }
        }
    }
    pts.push_back(end);

    // Drop redundant collinear corners (the grid triangulation makes the funnel
    // pin the apex to several near-collinear portal vertices along a straight
    // run). Keep a point only if it turns the path meaningfully.
    if (pts.size() > 2) {
        std::vector<glm::vec3> simp;
        simp.reserve(pts.size());
        simp.push_back(pts.front());
        for (size_t i = 1; i + 1 < pts.size(); ++i) {
            const glm::vec3& a = simp.back();
            const glm::vec3& b = pts[i];
            const glm::vec3& c = pts[i + 1];
            // Perpendicular distance of b from segment a->c (XZ); keep if it
            // bends more than ~2 cm.
            const float len = dist_xz(a, c);
            const float dev = len > 1e-4f ? std::abs(area2(a, c, b)) / len : dist_xz(a, b);
            if (dev > 0.02f) simp.push_back(b);
        }
        simp.push_back(pts.back());
        pts.swap(simp);
    }

    // Set Y for each corner by sampling the mesh at its XZ.
    for (glm::vec3& p : pts) {
        const int t = nearest_tri(p);
        p.y = (t >= 0) ? height_on(t, p) : p.y;
    }
    out = std::move(pts);
}

bool NavMesh::find_path(const glm::vec3& start, const glm::vec3& end,
                        std::vector<glm::vec3>& out_path) const {
    out_path.clear();
    if (empty()) return false;
    const int s = nearest_tri(start);
    const int e = nearest_tri(end);
    if (s < 0 || e < 0) return false;

    std::vector<int> polys;
    if (!astar(s, e, start, end, polys)) return false;

    if (polys.size() < 2) {   // same triangle → straight segment
        out_path = {start, end};
        return true;
    }
    funnel(polys, start, end, out_path);
    if (out_path.size() < 2) out_path = {start, end};
    return true;
}

} // namespace schizo::ai
