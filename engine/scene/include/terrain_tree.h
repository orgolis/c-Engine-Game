#pragma once

// ============================================================================
// A terrain's ground in pieces that get coarser with the distance.
//
// Every piece is 64 x 64 quads. Near the eye a quad is one cell of the ground, further away
// two, then four, up to 64. So the number of pieces depends on what can be seen of the ground
// and hardly on its size: with 8,192 cells a side it would have 16,384 pieces of full detail,
// and some hundreds do.
//
// This is the choice, without a graphics card: which pieces, for an eye at some place. What a
// piece looks like is in terrain_piece_mesh.h; the editor keeps their meshes (terrain_meshes.h).
// ============================================================================

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include <glm/glm.hpp>

namespace schizo::scene {

class TerrainComponent;

struct TerrainPiece {
    static constexpr int kQuads  = 64;     // a side
    static constexpr int kLevels = 7;

    int level = 0;                         // a quad is 2^level cells wide
    int x = 0, z = 0;                      // its place, counted in pieces of this level

    int step() const { return 1 << level; }
    int cells() const { return kQuads << level; }        // a side; fewer where the terrain ends
    int first_x() const { return x * cells(); }
    int first_z() const { return z * cells(); }
    bool contains(const TerrainPiece& p) const {
        return level >= p.level && p.x >> (level - p.level) == x && p.z >> (level - p.level) == z;
    }
    /// A number of its own among the pieces of a terrain.
    std::uint32_t key() const { return static_cast<std::uint32_t>(level) << 28 | static_cast<std::uint32_t>(z) << 14 | static_cast<std::uint32_t>(x); }
    bool operator==(const TerrainPiece&) const = default;
};

class TerrainTree {
public:
    /// From how far away a piece may be drawn, which is how coarse it may look. The first is for the
    /// ground: where it is a metre off, that is half a pixel from here (a picture 1,440 high with 45
    /// degrees from top to bottom, as for the primitives: primitive_lod::switch_distance). The second
    /// is for ground so rough that this would be very far: here a quad is 9 pixels wide. From the
    /// third on a quad has at most 16. That is for the light, which goes from corner to corner, and
    /// only for quads of more than 8 cells.
    static constexpr float kAwayForMetre = 3476.0f;
    static constexpr float kAwayForQuad  = 192.0f;
    static constexpr float kAwayForLight = 108.6f;

    /// Calls `one(i)` for every i below `n`, on any threads and in any order.
    using Each = std::function<void(std::size_t n, const std::function<void(std::size_t)>& one)>;

    /// Look at the ground: all of it, or after a change at these cells (the last ones included).
    void look(const TerrainComponent& ground, const Each& each = {});
    void look(const TerrainComponent& ground, int x0, int z0, int x1, int z1, const Each& each = {});

    /// The pieces for an eye at this place in the terrain's own space, every cell of the ground in
    /// exactly one of them. `reach`: 1 as described above, 2 with all of it twice as far out.
    ///
    /// A piece that is split stays so until the eye is a tenth further away than it has to be,
    /// so that it does not go back and forth.
    void cut(const glm::vec3& eye, float reach, std::vector<TerrainPiece>& out);
    /// How many pieces that would be, counted up to `most` + 1.
    std::size_t count(const glm::vec3& eye, float reach, std::size_t most) const;

    /// What is known of a piece, in metres: its lowest and highest height, and how far the ground is
    /// from it at most. A cell with a hole can only be left out with its whole quad, or be closed;
    /// that counts as the width of the rest of the quad.
    struct Shape { float low = 0.0f, high = 0.0f, off = 0.0f; };
    const Shape& shape(const TerrainPiece& p) const { return levels_[static_cast<std::size_t>(p.level)].at(p.x, p.z); }
    float distance(const TerrainPiece& p, const glm::vec3& eye) const;
    /// From how far away it may be drawn, with `reach` 1.
    float away(const TerrainPiece& p) const;

    bool any_holes() const { return holes_ > 0; }
    /// Whether there is a hole in the square of 64 x 64 cells around this one.
    bool holes_around(int cell_x, int cell_z) const { return blocks_[index(cell_x / TerrainPiece::kQuads, cell_z / TerrainPiece::kQuads)].holes; }

    int resolution() const { return resolution_; }

    /// Goes through two lists of the same terrain beside each other, both in the order of cut(). For each
    /// part of the ground in which one of them has one piece and the other one the same or all that are in
    /// it: `f(first, last, first, last)` with those of `a` and those of `b`.
    template <class F>
    static void pair_up(const std::vector<TerrainPiece>& a, const std::vector<TerrainPiece>& b, F&& f) {
        auto i = a.begin();
        auto k = b.begin();
        while (i != a.end() && k != b.end()) {
            auto i_end = i + 1;
            auto k_end = k + 1;
            if (k->contains(*i)) while (i_end != a.end() && k->contains(*i_end)) ++i_end;
            else                 while (k_end != b.end() && i->contains(*k_end)) ++k_end;
            f(i, i_end, k, k_end);
            i = i_end;
            k = k_end;
        }
    }

private:
    // The ground in squares of 64 x 64 cells. A quad of a coarser piece is never larger, so what
    // is known of these tells everything about the pieces.
    struct Block {
        float low = 0.0f, high = 0.0f;
        std::array<float, TerrainPiece::kLevels - 1> off{};    // with quads of 2, 4 ... 64 cells
        bool holes = false;
    };
    struct Level {
        int side = 0;
        std::vector<Shape>   shapes;
        std::vector<uint8_t> split;      // since the last cut
        const Shape& at(int x, int z) const { return shapes[static_cast<std::size_t>(z) * side + x]; }
    };

    std::size_t index(int x, int z) const { return static_cast<std::size_t>(z) * levels_[0].side + x; }
    static Block look_at(const TerrainComponent& ground, int x, int z);
    void         join(int level, int x, int z);
    template <class Visit> bool down(const TerrainPiece& p, const glm::vec3& eye, float reach, Visit& visit) const;

    int   resolution_ = 0;
    float size_ = 0.0f, cell_ = 0.0f;
    std::size_t holes_ = 0;              // how many blocks have some
    std::vector<Block> blocks_;
    std::array<Level, TerrainPiece::kLevels> levels_;
};

/// A terrain and the eye in its own space.
struct TerrainView {
    const TerrainTree* tree;
    glm::vec3          eye;
};
/// The reach with which all of them together have `most` pieces at most: `reach`, or as much less as
/// it takes. `less` is how much that was, for the next time: it goes back only when there is room.
float shared_reach(std::span<const TerrainView> views, float reach, std::size_t most, int& less);

}  // namespace schizo::scene
