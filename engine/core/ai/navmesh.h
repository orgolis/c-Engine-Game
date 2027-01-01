#pragma once

// ============================================================================
// NavMesh — triangle navigation mesh with A* pathfinding + funnel string-pull.
// (AI Stage 9.) Built from WALKABLE ground: terrains as grids of heights, and a
// list of triangles for the rest (the tops of static colliders), both filtered
// by slope. Two triangles that share an edge are neighbours. `find_path` runs
// A* over the triangles, then the Simple Stupid Funnel Algorithm through the
// shared-edge portals to produce a short, smooth point path.
//
// A terrain's triangles are never written out. A world of 16 km has eight
// million of them: as a list they took 600 MB and most of a minute, and their
// corners, middles and neighbours all follow from the cell they lie in.
//
// Where something stands on the ground -- a wall, a door, a house that was just
// built -- the ground is cut into tiles of 8 m with cells of 25 cm (navmesh_cut.cpp),
// and a tile is cut again when what stands on it has moved.
//
// Pure CPU / no GPU or physics deps — the caller supplies the walkable ground.
// ============================================================================

#include <glm/glm.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace schizo::ai {

/// A terrain for the navmesh: a square grid of heights, two triangles a cell.
///
///     a b     a: the cell's corner at x, z. b: one further in x. c: one further in z.
///     c d     The first triangle is (a, c, b), the second (b, c, d).
struct NavTerrain {
    int                  res  = 0;      // cells a side
    float                size = 0.0f;   // metres a side; its middle is the origin
    std::vector<float>   heights;       // (res + 1)^2, row by row: z * (res + 1) + x
    std::vector<uint8_t> closed;        // res^2: bit 0, bit 1 = the cell's first, second triangle is not walkable
    glm::mat4            model{1.0f};   // where it lies (see stands_upright)
    std::vector<uint8_t> holes;         // as `closed`, but without what walls close; empty: no wall closed anything
    float                steepest = 0.0f;   // walkable: a triangle whose normal points up at least this much

    bool ok() const {
        const size_t n = static_cast<size_t>(res);
        return res > 0 && size > 0.0f && heights.size() == (n + 1) * (n + 1) && closed.size() == n * n;
    }
    /// Up stays up under `m`: moved, scaled and turned round the vertical only. A
    /// tilted terrain is no grid from above; it goes in as a list of triangles.
    static bool stands_upright(const glm::mat4& m) { return m[1][0] == 0.0f && m[1][2] == 0.0f; }

    glm::vec3 local(int x, int z) const {
        const float cell = size / static_cast<float>(res), half = size * 0.5f;
        return {-half + static_cast<float>(x) * cell, heights[static_cast<size_t>(z) * (static_cast<size_t>(res) + 1) + static_cast<size_t>(x)],
                -half + static_cast<float>(z) * cell};
    }
};

/// A level floor: the top of a box. `place` takes the box to the world.
struct NavFloor {
    glm::mat4     place{1.0f};
    glm::vec3     half{0.5f};
    std::uint32_t id = 0;       // the caller's, to take it away again
};

/// A box nobody walks through: a wall, a shut door, a crate higher than a step.
struct NavBox {
    glm::mat4 place{1.0f}, inv{1.0f};
    glm::vec3 half{0.5f};
    glm::vec3 pad{0.0f};                // in its own units: round it an agent's radius, below it an agent's height
    float     skin = 0.0f;              // what lies so little under its top is its top
    float     rise = 0.0f;              // and round it only what lies lower than that under it: onto a step one walks
    glm::vec3 lo{0.0f}, hi{0.0f};       // what it closes, in the world

    static NavBox of(const glm::mat4& place, const glm::vec3& half, float radius = 0.4f, float height = 1.7f);
    bool over(const glm::vec3& p) const {
        if (p.x < lo.x || p.x > hi.x || p.z < lo.z || p.z > hi.z) return false;
        const glm::vec3 l = glm::vec3(inv * glm::vec4(p, 1.0f));
        const float x = std::fabs(l.x) - half.x, z = std::fabs(l.z) - half.z;
        return x <= pad.x && z <= pad.z && l.y >= -half.y - pad.y && l.y < half.y - (x <= 0.0f && z <= 0.0f ? skin : rise);
    }
};

class NavMesh {
public:
    /// Build from a list of triangles (every 3 vertices one walkable triangle)
    /// and from terrains. Triangles whose edges share two welded endpoints
    /// (within `weld_eps`) become neighbours. Winding is normalised to
    /// CCW-from-above so portal left/right are consistent. Returns false if
    /// there is nothing to walk on. A floor's two triangles are its alone; they
    /// are made here.
    bool build(const std::vector<glm::vec3>& triangle_verts, float weld_eps = 0.02f, std::vector<NavTerrain> terrains = {},
               std::vector<NavFloor> floors = {});

    /// Find a smoothed path from `start` to `end`. Snaps both to the nearest
    /// triangle. On success fills `out_path` (front = start … back = end) and
    /// returns true. False if either endpoint is off-mesh or unreachable.
    bool find_path(const glm::vec3& start, const glm::vec3& end,
                   std::vector<glm::vec3>& out_path) const;

    /// As find_path, but where no way leads to `end` the one that ends nearest to it
    /// (`whole` is false then): to the door that was shut, not into it.
    bool find_way(const glm::vec3& start, const glm::vec3& end, std::vector<glm::vec3>& out_path, bool& whole) const;

    /// What has changed on the ground since the last cut.
    struct Change {
        struct Span { glm::vec3 lo, hi; };
        std::vector<Span>          where;       // what a box closes or has closed there
        std::vector<std::uint32_t> gone;        // floors that are no longer there
        std::vector<NavFloor>      come;        // new ones
        bool empty() const { return where.empty() && gone.empty() && come.empty(); }
    };
    /// Cuts the ground anew wherever something has changed. `boxes`: all there are now.
    /// Looks at the tiles it touches only; a copy of the mesh costs little, so this can
    /// be done to one on another thread. Returns how many tiles were made.
    size_t cut(const std::vector<NavBox>& boxes, const Change& change);
    /// How many tiles cut() would make for that.
    size_t tiles_for(const std::vector<Change::Span>& where) const;
    size_t tile_count() const;

    /// True if `p` is actually ON the mesh — some triangle's XZ footprint
    /// contains it.
    ///
    /// Distinct from nearest_tri(), which never says no: it falls back to the
    /// nearest centroid, so a point a thousand units away still gets a
    /// triangle. find_path() snaps through that same fallback, which is why an
    /// off-mesh query returns a confident straight line instead of failing.
    /// Callers that need to know whether an agent is standing on navigable
    /// ground have to ask this instead.
    bool contains(const glm::vec3& p) const { return holding(p) >= 0; }
    /// The same, but no more than `up_to` above or below it: on this floor, not on the one over it.
    bool contains(const glm::vec3& p, float up_to) const { return holding(p, up_to, cut_.get()) >= 0; }

    /// Number of the triangle containing `p` (XZ) -- of several stacked there (a
    /// floor over the ground), the one nearest p in height -- else the nearest
    /// by centroid. -1 if the mesh is empty. Never looks at the whole mesh: a
    /// terrain is a grid, and the listed triangles have one over them.
    int nearest_tri(const glm::vec3& p) const;

    /// Interpolated mesh height (world Y) at XZ `p` on triangle `tri`.
    float height_on(int tri, const glm::vec3& p) const;

    /// A triangle's corners (CCW from above).
    void corners(int tri, glm::vec3 (&v)[3]) const;

    /// The sides of the triangles round `p` (a square, `radius` to each side of it, whatever
    /// the height), each side once: for a picture of the mesh. `border`: there is nothing to
    /// walk on across it. Only looks at what lies there, however large the mesh is.
    void sides_near(const glm::vec3& p, float radius,
                    const std::function<void(const glm::vec3& a, const glm::vec3& b, bool border)>& each) const;

    /// Another number whenever this is another mesh or lies elsewhere; 0: never built.
    uint64_t version() const { return version_; }
    /// The same, but not for having been moved as a whole: a path found before may no longer be one.
    uint64_t ground() const { return ground_; }

    /// What translate() has moved it by altogether.
    glm::vec3 moved() const { return shift_; }

    /// Move the whole mesh by `d`, for a floating-origin rebase.
    ///
    /// A rebase moves every entity in the world but leaves a baked navmesh
    /// where it was, so agents end up pathing against geometry offset by the
    /// shift -- walking into walls, or off the mesh entirely, since the shift
    /// is far larger than the mesh. Translating is exact and cheap: topology,
    /// adjacency and winding are all unchanged by a rigid translation, so only
    /// the positions move and nothing has to be rebuilt.
    void translate(const glm::vec3& d) {
        if (d == glm::vec3(0.0f)) return;
        version_ = next_version();
        shift_ += d;
        for (Terrain& g : terrains_) g.shift += d;   // kept apart from its place: there and back is exactly home
        grid_min_ += glm::vec2(d.x, d.z);   // the cells move with it; what is in them does not change
        for (Tri& t : tris_) {
            t.v[0] += d; t.v[1] += d; t.v[2] += d;
            // RECOMPUTED, not shifted. Translating the stored centroid loses
            // precision -- a rebase of 512 pushes it into a coarser part of the
            // float range and it does not come back, so translating out and
            // home again leaves the mesh subtly different from the one that was
            // baked. A* costs are centroid distances, ties on an open mesh are
            // common, and a perturbed tie picks a different corridor. Deriving
            // it from the vertices keeps the centroid true and makes the
            // operation exactly reversible, which matters because rebases
            // accumulate over a session.
            t.centroid = (t.v[0] + t.v[1] + t.v[2]) / 3.0f;
        }
    }

    size_t tri_count() const { return listed_ + terrain_tris_ + rects_; }   // walkable ones, and the pieces of the tiles
    bool   empty()     const { return tri_count() == 0; }

private:
    uint64_t        version_ = 0, ground_ = 0;
    static uint64_t next_version();

    // A listed triangle.
    struct Tri {
        glm::vec3 v[3];
        glm::vec3 centroid{0.0f};
        int       island = -1;                 // -1: gone, or its floor is cut into tiles
        int       neighbor[3] = {-1, -1, -1};  // across edge i = (v[i] -> v[i+1])
        int       floor = -1;                  // the one in floors_ it is half of
    };
    std::vector<Tri> tris_;
    size_t           listed_ = 0;              // those that are not gone

    // A terrain. Its triangles are numbered on from the listed ones, two a cell.
    struct Terrain {
        std::shared_ptr<const NavTerrain>           ground;
        const NavTerrain&    g() const { return *ground; }
        int                  first = 0;      // the number of its first triangle
        int                  first_island = 0;
        int                  surface = -1;   // in surfaces_, once a part of it is cut into tiles
        size_t               open = 0;       // walkable triangles
        std::shared_ptr<const std::vector<int32_t>> islands;   // two a cell; -1: not walkable
        int32_t island(int k) const { return (*islands)[static_cast<size_t>(k)]; }
        glm::vec3            shift{0.0f};    // what translate() has moved it by
        glm::mat2            to_local{1.0f}; // world XZ -> its own XZ, after taking away `at`
        glm::vec2            at{0.0f};
        float                reach = 1.0f;   // the least a metre of its own is in the world
        bool                 mirrored = false;

        glm::vec3 corner(int x, int z) const { return glm::vec3(g().model * glm::vec4(g().local(x, z), 1.0f)) + shift; }
        glm::vec2 cell_at(const glm::vec3& p) const {   // where p lies, in cells
            const glm::vec2 l = to_local * (glm::vec2(p.x - shift.x, p.z - shift.z) - at);
            return (l + g().size * 0.5f) / (g().size / static_cast<float>(g().res));
        }
        void corners(int k, glm::vec3 (&v)[3]) const;   // k: the triangle's number in this terrain
        int  neighbor(int k, int edge) const;           // a number in this terrain, or one of the two below
        static constexpr int kClosed = -1, kEnd = -2;   // not walkable there; the terrain's border
        void find_islands(const std::vector<uint8_t>& closed);
    };
    std::vector<Terrain> terrains_;
    size_t               terrain_tris_ = 0;             // walkable ones in all terrains

    // Terrains laid side by side are one ground: where a border's corners lie on
    // those of another terrain (or of a listed triangle), the triangle across it.
    std::unordered_map<uint64_t, int> seams_;           // by seam_key
    std::unordered_map<int, int>      joined_;          // islands that hang together through a seam: the one they count as
    static uint64_t seam_key(int tri, int edge) { return static_cast<uint64_t>(tri) * 4u + static_cast<uint64_t>(edge); }

    struct Cut;
    const Terrain* terrain_of(int tri) const;           // null: a listed one
    glm::vec3 centroid(int tri) const;
    int       neighbor(int tri, int edge) const;
    int       island(int tri) const;
    int       holding(const glm::vec3& p) const;        // the triangle that contains p, -1: none
    int       holding(const glm::vec3& p, float up_to, const Cut* cut) const;    // no more than that above or below it

    // ---- the tiles (navmesh_cut.cpp) ----
    // Ground that is cut into tiles: a terrain in part, a floor as a whole.
    struct Surface {
        int       terrain = -1, floor = -1;      // in terrains_ or floors_
        glm::mat4 place{1.0f};
        glm::mat2 to_local{1.0f};                // as a terrain's
        glm::vec2 at{0.0f};
        glm::vec2 corner{0.0f}, cell{1.0f};      // its own metres: where the cells begin, how large one is
        float     top = 0.0f;                    // a floor's height, its own metres
        int       cells_x = 0, cells_z = 0;      // small cells
        int       side = 32;                     // of them in a tile's side
        int       sub = 1;                       // of them in the side of a terrain's cell
        bool      gone = false;
        int tiles_x() const { return (cells_x + side - 1) / side; }
        int tiles_z() const { return (cells_z + side - 1) / side; }
    };
    // What can be walked on in a tile, as rectangles of small cells.
    struct Tile {
        struct Rect { uint16_t x0, z0, x1, z1; };                      // cells of the tile; x1, z1: behind the last
        struct Link { int to; glm::vec3 right, left; uint8_t side; uint16_t from, until; };   // over which piece of which side
        int surface = 0, tx = 0, tz = 0;
        std::vector<Rect>     rects;
        std::vector<uint32_t> first;             // the first link of each, and the end
        std::vector<Link>     links;
        glm::vec2             lo{0.0f}, hi{0.0f};
    };
    struct Into { int to; glm::vec3 right, left; };
    struct Cut {
        std::vector<std::shared_ptr<const Tile>> tiles;      // null: a number that is free
        std::unordered_map<uint64_t, int>        at;         // surface, tile x, tile z -> its number
        std::unordered_map<int, std::vector<Into>> into;     // what is no tile -> the tiles beside it
        std::vector<int> first;                              // of each tile: its first rectangle's place in `island`
        std::vector<int> island;
    };
    std::shared_ptr<const Cut> cut_;
    struct Floor { NavFloor f; int surface = -1; bool gone = false; };
    std::vector<Floor>   floors_;
    std::vector<Surface> surfaces_;
    std::vector<int>     loose_;                 // surfaces without triangles in the list: floors that came later
    size_t               rects_ = 0;
    glm::vec3            shift_{0.0f};           // what translate() has moved the tiles by

    // A tile's rectangles have numbers of their own, far above the triangles'.
    static constexpr int kTile = 1 << 30, kRects = 1024;
    static bool is_tile(int n) { return n >= kTile; }
    static int  node_of(int tile, int rect) { return kTile + tile * kRects + rect; }
    const Tile& tile_of(int n) const { return *cut_->tiles[static_cast<size_t>((n - kTile) / kRects)]; }
    static int  rect_of(int n) { return (n - kTile) % kRects; }
    static uint64_t tile_key(int surface, int tx, int tz) {
        return static_cast<uint64_t>(surface) << 40 | static_cast<uint64_t>(tz) << 20 | static_cast<uint64_t>(tx);
    }
    bool      dead(int tri) const;               // a triangle that is not there any more
    glm::vec2 cell_on(const Surface& s, const glm::vec3& p) const;       // where p lies, in small cells
    glm::vec3 point_on(const Surface& s, float x, float z) const;        // the other way; on the ground
    float     height_in(const Surface& s, float lx, float lz) const;
    int       tile_node_at(int surface, const glm::vec3& p, const Cut& cut) const;
    glm::vec3 closest_in(int node, const glm::vec3& p) const;
    void      nearest_on(int surface, const glm::vec3& p, int& best, float& distance) const;
    void      nearest_in(int tile, const glm::vec3& p, int& best, float& distance) const;
    int       surface_for_terrain(int terrain);
    int       surface_for_floor(int floor);
    void      shape(Tile& t, const std::vector<NavBox>& boxes) const;
    void      link(Tile& t, int number, const Cut& cut) const;
    void      count_islands(Cut& cut);
    void      tile_sides_near(const glm::vec3& p, float radius, const std::function<void(const glm::vec3&, const glm::vec3&, bool)>& each) const;
    void      floors_in(const Change::Span& w, std::vector<int>& out) const;

    /// Everything that can be walked to from `node`: f(node, right, left), what it is reached over.
    template <class F> void each_over(int node, F&& f) const {
        if (is_tile(node)) {
            const Tile& t = tile_of(node);
            const size_t r = static_cast<size_t>(rect_of(node));
            for (uint32_t i = t.first[r]; i < t.first[r + 1]; ++i) f(t.links[i].to, t.links[i].right + shift_, t.links[i].left + shift_);
        } else {
            glm::vec3 v[3];
            corners(node, v);
            for (int e = 0; e < 3; ++e) if (const int over = neighbor(node, e); over >= 0) f(over, v[e], v[(e + 1) % 3]);
        }
        if (cut_ && !cut_->into.empty())
            if (const auto it = cut_->into.find(node); it != cut_->into.end())
                for (const Into& i : it->second) f(i.to, i.right + shift_, i.left + shift_);
    }

    /// `end_tri` -1: to where it is nearest to `end`, of what the search gets to see.
    bool astar(int start_tri, int end_tri, const glm::vec3& start,
               const glm::vec3& end, std::vector<int>& out_polys) const;
    void funnel(const std::vector<int>& polys, const glm::vec3& start,
                const glm::vec3& end, std::vector<glm::vec3>& out) const;

    // The grid over the listed triangles (XZ): each cell lists those whose bounds
    // overlap it (CSR: cell_start_[c]..cell_start_[c+1] into cell_tris_).
    float                 cell_ = 0.0f;
    glm::vec2             grid_min_{0.0f};
    int                   grid_w_ = 0, grid_h_ = 0;
    std::vector<uint32_t> cell_start_;
    std::vector<int>      cell_tris_;
    void build_grid();
};

} // namespace schizo::ai
