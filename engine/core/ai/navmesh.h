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
// Pure CPU / no GPU or physics deps — the caller supplies the walkable ground.
// ============================================================================

#include <glm/glm.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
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

class NavMesh {
public:
    /// Build from a list of triangles (every 3 vertices one walkable triangle)
    /// and from terrains. Triangles whose edges share two welded endpoints
    /// (within `weld_eps`) become neighbours. Winding is normalised to
    /// CCW-from-above so portal left/right are consistent. Returns false if
    /// there is nothing to walk on.
    bool build(const std::vector<glm::vec3>& triangle_verts, float weld_eps = 0.02f, std::vector<NavTerrain> terrains = {});

    /// Find a smoothed path from `start` to `end`. Snaps both to the nearest
    /// triangle. On success fills `out_path` (front = start … back = end) and
    /// returns true. False if either endpoint is off-mesh or unreachable.
    bool find_path(const glm::vec3& start, const glm::vec3& end,
                   std::vector<glm::vec3>& out_path) const;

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

    size_t tri_count() const { return tris_.size() + terrain_tris_; }   // walkable ones
    bool   empty()     const { return tri_count() == 0; }

private:
    uint64_t        version_ = 0;
    static uint64_t next_version();

    // A listed triangle.
    struct Tri {
        glm::vec3 v[3];
        glm::vec3 centroid{0.0f};
        int       island = -1;
        int       neighbor[3] = {-1, -1, -1};  // across edge i = (v[i] -> v[i+1])
    };
    std::vector<Tri> tris_;

    // A terrain. Its triangles are numbered on from the listed ones, two a cell.
    struct Terrain {
        NavTerrain           g;
        int                  first = 0;      // the number of its first triangle
        std::vector<int32_t> island;         // two a cell; -1: not walkable
        glm::vec3            shift{0.0f};    // what translate() has moved it by
        glm::mat2            to_local{1.0f}; // world XZ -> its own XZ, after taking away `at`
        glm::vec2            at{0.0f};
        float                reach = 1.0f;   // the least a metre of its own is in the world
        bool                 mirrored = false;

        glm::vec3 corner(int x, int z) const { return glm::vec3(g.model * glm::vec4(g.local(x, z), 1.0f)) + shift; }
        glm::vec2 cell_at(const glm::vec3& p) const {   // where p lies, in cells
            const glm::vec2 l = to_local * (glm::vec2(p.x - shift.x, p.z - shift.z) - at);
            return (l + g.size * 0.5f) / (g.size / static_cast<float>(g.res));
        }
        void corners(int k, glm::vec3 (&v)[3]) const;   // k: the triangle's number in this terrain
        int  neighbor(int k, int edge) const;           // a number in this terrain, or one of the two below
        static constexpr int kClosed = -1, kEnd = -2;   // not walkable there; the terrain's border
        void find_islands(int first_island);
    };
    std::vector<Terrain> terrains_;
    size_t               terrain_tris_ = 0;             // walkable ones in all terrains

    // Terrains laid side by side are one ground: where a border's corners lie on
    // those of another terrain (or of a listed triangle), the triangle across it.
    std::unordered_map<uint64_t, int> seams_;           // by seam_key
    std::unordered_map<int, int>      joined_;          // islands that hang together through a seam: the one they count as
    static uint64_t seam_key(int tri, int edge) { return static_cast<uint64_t>(tri) * 4u + static_cast<uint64_t>(edge); }

    const Terrain* terrain_of(int tri) const;           // null: a listed one
    glm::vec3 centroid(int tri) const;
    int       neighbor(int tri, int edge) const;
    int       island(int tri) const;
    int       holding(const glm::vec3& p) const;        // the triangle that contains p, -1: none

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
