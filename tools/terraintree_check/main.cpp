// ============================================================================
// terraintree_check -- a terrain in pieces that get coarser with the distance
// (scene/terrain_tree.h, scene/terrain_piece_mesh.h, scene/terrain_pieces.h).
//
// Whatever the eye does, every cell of the ground is in exactly one piece, no
// piece is further off the ground than its distance allows, there are never more
// than there may be, and nobody can see through between two of them. How far a
// piece is off is measured here on its triangles, not taken from the tree.
// ============================================================================

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "terrain_component.h"
#include "terrain_piece_mesh.h"
#include "terrain_pieces.h"
#include "terrain_stamps.h"
#include "terrain_tree.h"

using namespace schizo::scene;

namespace {

int g_pass = 0, g_fail = 0;
void check(bool ok, const std::string& what) {
    if (ok) ++g_pass; else ++g_fail;
    std::printf("  [%s] %s\n", ok ? "OK" : "FAIL", what.c_str());
}

struct Dice {
    std::uint32_t state = 4711u;
    float operator()(float low, float high) {
        state = state * 1664525u + 1013904223u;
        return low + (high - low) * (static_cast<float>(state >> 8) / 16777216.0f);
    }
    int whole(int low, int high) { return std::clamp(low + static_cast<int>((*this)(0.0f, static_cast<float>(high - low + 1))), low, high); }
};

struct Vertex { glm::vec3 position, normal; glm::vec2 uv; glm::vec4 tangent; };
using Mesh = TerrainPieceMesh<Vertex>;

// Hills, a cliff, and everywhere something small.
float ground_at(double x, double z) {
    const double hills = 60.0 * std::sin(x * 0.004) * std::cos(z * 0.0031), cliff = x > 300.0 && x < 420.0 ? 45.0 : 0.0;
    return static_cast<float>(hills + cliff + 0.6 * std::sin(x * 1.3 + z * 0.7) + 0.05 * std::sin(x * 2.9) * std::sin(z * 3.1));
}
void shape(TerrainComponent& t) {
    const int n = t.GetResolution();
    const double cell = t.CellSize();
    for (int z = 0; z <= n; ++z) for (int x = 0; x <= n; ++x) t.SetHeightAt(x, z, ground_at(x * cell, z * cell));
}

// Every 64 x 64 cells in exactly one piece.
bool covers(const std::vector<TerrainPiece>& pieces, int res) {
    const int side = (res + 63) / 64;
    std::vector<int> times(static_cast<std::size_t>(side) * side, 0);
    for (const TerrainPiece& p : pieces)
        for (int z = p.z << p.level; z < std::min((p.z + 1) << p.level, side); ++z)
            for (int x = p.x << p.level; x < std::min((p.x + 1) << p.level, side); ++x) ++times[static_cast<std::size_t>(z) * side + x];
    return std::all_of(times.begin(), times.end(), [](int n) { return n == 1; });
}

// The height a mesh has over a point of the ground, from its triangles; without the skirts, which stand.
struct Surface {
    const Mesh& m;
    bool at(float x, float z, float& y) const {
        for (std::size_t i = 0; i + 2 < m.idx.size(); i += 3) {
            const glm::vec3 &a = m.verts[m.idx[i]].position, &b = m.verts[m.idx[i + 1]].position, &c = m.verts[m.idx[i + 2]].position;
            const double area = double(b.x - a.x) * (c.z - a.z) - double(c.x - a.x) * (b.z - a.z);
            if (std::abs(area) < 1e-9) continue;
            const double u = (double(x - a.x) * (c.z - a.z) - double(c.x - a.x) * (z - a.z)) / area, v = (double(b.x - a.x) * (z - a.z) - double(x - a.x) * (b.z - a.z)) / area;
            if (u < -1e-6 || v < -1e-6 || u + v > 1.0 + 1e-6) continue;
            y = static_cast<float>(a.y + u * (b.y - a.y) + v * (c.y - a.y));
            return true;
        }
        return false;
    }
};

// How far the ground is from a piece at most, measured at every point of the ground under its triangles.
double measured(const TerrainComponent& t, const Mesh& m) {
    const double cell = t.CellSize(), half = t.GetSize() * 0.5;
    double most = 0.0;
    for (std::size_t i = 0; i + 2 < m.idx.size(); i += 3) {
        const glm::vec3 &a = m.verts[m.idx[i]].position, &b = m.verts[m.idx[i + 1]].position, &c = m.verts[m.idx[i + 2]].position;
        const double area = double(b.x - a.x) * (c.z - a.z) - double(c.x - a.x) * (b.z - a.z);
        if (std::abs(area) < 1e-6 * cell * cell) continue;
        const auto cells = [&](float v) { return static_cast<int>(std::lround((v + half) / cell)); };
        const int x0 = cells(std::min({a.x, b.x, c.x})), x1 = cells(std::max({a.x, b.x, c.x})), z0 = cells(std::min({a.z, b.z, c.z})), z1 = cells(std::max({a.z, b.z, c.z}));
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) {
                const double px = x * cell - half, pz = z * cell - half;
                const double u = ((px - a.x) * (c.z - a.z) - (c.x - a.x) * (pz - a.z)) / area, v = ((b.x - a.x) * (pz - a.z) - (px - a.x) * (b.z - a.z)) / area;
                if (u < -1e-6 || v < -1e-6 || u + v > 1.0 + 1e-6) continue;
                most = std::max(most, std::abs(a.y + u * (b.y - a.y) + v * (c.y - a.y) - double(t.HeightAt(x, z)) * t.GetHeightScale()));
            }
    }
    return most;
}

bool same(const TerrainTree& a, const TerrainTree& b, int res) {
    for (int level = 0; level < TerrainPiece::kLevels; ++level) {
        const int side = ((res + 63) / 64 + (1 << level) - 1) >> level;
        for (int z = 0; z < side; ++z)
            for (int x = 0; x < side; ++x) {
                const auto &p = a.shape({level, x, z}), &q = b.shape({level, x, z});
                if (p.low != q.low || p.high != q.high || p.off != q.off) return false;
            }
    }
    return a.any_holes() == b.any_holes();
}

void choice() {
    std::printf("Which pieces:\n");
    Dice dice;
    for (const int res : {8, 33, 64, 100, 128, 650, 1000, 1024, 2048}) {
        TerrainComponent t(res, res * 2.0f);
        shape(t);
        TerrainTree tree;
        tree.look(t);
        const float half = t.GetSize() * 0.5f;
        std::vector<TerrainPiece> pieces;
        bool all = true, near_enough = true, counted = true, coarsest = true;
        std::size_t most = 0;
        for (int i = 0; i < 60; ++i) {
            const glm::vec3 eye(dice(-1.5f, 1.5f) * half, dice(-50.0f, 400.0f), dice(-1.5f, 1.5f) * half);
            const float reach = std::exp2(dice(-3.0f, 2.0f));
            counted = counted && tree.count(eye, reach, 1u << 30) > 0;
            const std::size_t n = tree.count(eye, reach, 1u << 30);
            tree.cut(eye, reach, pieces);
            counted = counted && pieces.size() == n && tree.count(eye, reach, 3) == std::min<std::size_t>(n, 4);
            all = all && covers(pieces, res);
            most = std::max(most, n);
            for (const TerrainPiece& p : pieces) {
                near_enough = near_enough && (p.level == 0 || tree.distance(p, eye) >= tree.away(p) * reach);
                // No finer than it has to be: the piece it is a part of would be too coarse here, also a tenth nearer.
                const TerrainPiece up{p.level + 1, p.x / 2, p.z / 2};
                if (up.level < TerrainPiece::kLevels) coarsest = coarsest && tree.distance(up, eye) < tree.away(up) * reach * 1.1001f;
            }
        }
        const std::string of = std::to_string(res) + " cells: ";
        check(all, of + "every cell is in exactly one piece (up to " + std::to_string(most) + " pieces)");
        check(near_enough, of + "none is nearer than it may be");
        check(coarsest, of + "and none is finer than it has to be");
        check(counted, of + "counting them gives the same");
    }
    {   // With all of it far away or with no reach a terrain is few pieces, with a long one all of the finest.
        TerrainComponent t(1024, 1024.0f);
        shape(t);
        TerrainTree tree;
        tree.look(t);
        std::vector<TerrainPiece> pieces;
        tree.cut(glm::vec3(0.0f, 1e6f, 0.0f), 1.0f, pieces);
        check(pieces.size() == 1 && pieces[0].level == 6, "from very far away 1,024 cells are one piece");
        tree.cut(glm::vec3(0.0f), 1e6f, pieces);
        check(pieces.size() == 256 && pieces[0].level == 0, "with any distance as the reach they are the 256 finest");
        // Going to and fro at the edge of a piece's distance.
        tree.cut(glm::vec3(10.0f, 80.0f, 0.0f), 0.5f, pieces);
        std::size_t changes = 0;
        for (int i = 0; i < 40; ++i) {
            const auto before = pieces;
            tree.cut(glm::vec3(i % 2 ? 10.0f : 14.0f, 80.0f, 0.0f), 0.5f, pieces);
            if (i > 0) changes += pieces == before ? 0 : 1;
        }
        check(changes == 0, "a step to and fro changes no piece again (" + std::to_string(changes) + " times in 39)");
    }
    {   // On flat ground no piece is off by anything. But the light goes from corner to corner of a quad.
        TerrainComponent t(2048, 2048.0f);
        TerrainTree tree;
        tree.look(t);
        std::vector<TerrainPiece> pieces;
        float widest = 0.0f;
        for (float x = -9000.0f; x <= 0.0f; x += 100.0f) {
            const glm::vec3 eye(x, 100.0f, 0.0f);
            tree.cut(eye, 1.0f, pieces);
            for (const TerrainPiece& p : pieces)
                if (p.step() > 8) widest = std::max(widest, 1738.0f * static_cast<float>(p.step()) * t.CellSize() / tree.distance(p, eye));
        }
        const bool of_eight = std::all_of(pieces.begin(), pieces.end(), [](const TerrainPiece& p) { return p.step() == 8; });
        check(widest > 12.0f && widest < 16.01f && of_eight, "on flat ground a quad of more than 8 cells is 16 pixels wide at most (" + std::to_string(widest) + ")");
    }
}

void budget() {
    std::printf("No more than there may be:\n");
    Dice dice;
    std::vector<TerrainComponent> grounds;
    for (int i = 0; i < 4; ++i) { grounds.emplace_back(1024, 1024.0f); shape(grounds.back()); }
    std::vector<TerrainTree> trees(grounds.size());
    for (std::size_t i = 0; i < grounds.size(); ++i) trees[i].look(grounds[i]);
    std::vector<TerrainPiece> pieces;
    for (const std::size_t most : {100u, 400u}) {
        int less = 0;
        bool holds = true, full = true;
        float least = 1e9f;
        for (int step = 0; step < 80; ++step) {
            const glm::vec3 eye(-900.0f + 25.0f * static_cast<float>(step), 60.0f + dice(-20.0f, 20.0f), 100.0f);
            std::vector<TerrainView> views;
            for (std::size_t i = 0; i < trees.size(); ++i) views.push_back({&trees[i], eye - glm::vec3(i % 2 ? 512.0f : -512.0f, 0.0f, i / 2 ? 512.0f : -512.0f)});
            const float reach = shared_reach(views, 4.0f, most, less);
            std::size_t n = 0;
            for (std::size_t i = 0; i < trees.size(); ++i) { trees[i].cut(views[i].eye, reach, pieces); n += pieces.size(); holds = holds && covers(pieces, 1024); }
            holds = holds && n <= most;
            full = full && (less == 0 || n * 3 > most);
            least = std::min(least, reach);
        }
        check(holds, "four terrains have " + std::to_string(most) + " pieces at most together, on the whole way over them");
        check(full && least < 4.0f, "and use what they may have (the reach went down from 4 to " + std::to_string(least) + ")");
    }
    int less = 7;
    const TerrainView one{&trees[0], glm::vec3(0.0f, 1e5f, 0.0f)};
    check(shared_reach({&one, 1}, 2.0f, 1024, less) == 2.0f && less == 0, "with room for all of them the reach is what was asked for");
}

void look_of_a_piece() {
    std::printf("What a piece looks like:\n");
    for (const int res : {64, 100, 650}) {
        TerrainComponent t(res, res * 1.5f);
        shape(t);
        t.SetHeightScale(1.4f);
        TerrainTree tree;
        tree.look(t);
        bool right = true, up = true, inside = true;
        double worst = 0.0;
        std::size_t n = 0;
        for (int level = 0; level < TerrainPiece::kLevels; ++level) {
            const int side = ((res + 63) / 64 + (1 << level) - 1) >> level;
            for (int z = 0; z < side; ++z)
                for (int x = 0; x < side; ++x, ++n) {
                    const TerrainPiece p{level, x, z};
                    const Mesh m = terrain_piece_mesh<Vertex>(t, tree, p);
                    const double is = measured(t, m), says = tree.shape(p).off;
                    worst = std::max(worst, std::abs(is - says));
                    right = right && std::abs(is - says) < 0.002;
                    const float half = t.GetSize() * 0.5f, x1 = static_cast<float>(std::min(p.first_x() + p.cells(), res)) * t.CellSize() - half;
                    double area = 0.0;
                    for (std::size_t i = 0; i + 2 < m.idx.size(); i += 3) {
                        const glm::vec3 &a = m.verts[m.idx[i]].position, &b = m.verts[m.idx[i + 1]].position, &c = m.verts[m.idx[i + 2]].position;
                        const float y = glm::cross(b - a, c - a).y;
                        up = up && y > -1e-3f;
                        area += 0.5 * std::max(0.0f, y);
                    }
                    const double want = (double(x1) + half - p.first_x() * double(t.CellSize())) * (std::min(p.first_z() + p.cells(), res) - p.first_z()) * t.CellSize();
                    inside = inside && std::abs(area - want) < 1e-3 * want;
                    for (const Vertex& v : m.verts)
                        up = up && std::abs(glm::length(v.normal) - 1.0f) < 1e-4f && v.normal.y > 0.0f && v.position.y <= tree.shape(p).high + 1e-3f && v.uv.x >= 0.0f && v.uv.x <= 1.0f;
                }
        }
        const std::string of = std::to_string(res) + " cells, " + std::to_string(n) + " pieces: ";
        check(right, of + "each is as far off the ground as the tree says (" + std::to_string(worst) + " m apart at most)");
        check(inside, of + "the triangles cover the ground once and end where it ends");
        check(up, of + "all of them look up");
    }
    {   // The finest pieces are the ground itself, with the slope of its heights as the light's.
        TerrainComponent t(128, 128.0f);
        shape(t);
        TerrainTree tree;
        tree.look(t);
        const Mesh m = terrain_piece_mesh<Vertex>(t, tree, {0, 1, 0});
        const Vertex& v = m.verts[10u * 65u + 20u];
        const glm::vec3 slope = glm::normalize(glm::vec3(t.HeightAt(83, 10) - t.HeightAt(85, 10), 2.0f, t.HeightAt(84, 9) - t.HeightAt(84, 11)));
        check(v.position == glm::vec3(84.0f - 64.0f, t.HeightAt(84, 10), 10.0f - 64.0f) && glm::length(v.normal - slope) < 1e-5f && m.idx.size() == 6u * (64u * 64u + 4u * 64u) && m.verts.size() == 65u * 65u + 4u * 65u,
              "a piece near the eye has every point of the ground (" + std::to_string(m.verts.size()) + " points, " + std::to_string(m.idx.size() / 3) + " triangles)");
    }
    {   // Ripples of 4 cells on a slope: a point of a far piece is on one of them, and stands for all.
        TerrainComponent t(512, 512.0f);
        const float ripple[4] = {0.0f, 0.5f, 0.0f, -0.5f};
        for (int z = 0; z <= 512; ++z) for (int x = 0; x <= 512; ++x) t.SetHeightAt(x, z, 0.25f * static_cast<float>(x) + ripple[x % 4]);
        TerrainTree tree;
        tree.look(t);
        const glm::vec3 slope = glm::normalize(glm::vec3(-0.25f, 1.0f, 0.0f));
        float worst = 0.0f;
        for (const int level : {2, 3})
            for (const Vertex& v : terrain_piece_mesh<Vertex>(t, tree, {level, 0, 0}).verts) worst = std::max(worst, glm::length(v.normal - slope));
        check(worst < 1e-4f, "the light on a far piece is that of the slope, not of a ripple on it (" + std::to_string(worst) + " off)");
    }
}

// Between two pieces beside each other: the skirt of the higher one reaches the other one's edge.
// And no further than it has to, for under the ground it is a wall across every tunnel.
struct Edge { std::map<int, float> top, foot; int piece = 0, level = 0; };      // by the metre along it

// The edges of a piece that lie on x = const (`along_z`) or z = const, by where that is. A cell is
// `cell` metres wide, a whole number; `corner` is where the terrain begins.
void edges_of(const Mesh& m, bool along_z, glm::ivec2 corner, float half, int number, int level, std::multimap<int, Edge>& out) {
    if (m.verts.empty()) return;
    std::map<int, std::map<int, std::pair<float, float>>> lines;      // line -> metre along it -> highest and lowest
    int first = 1 << 30, last = -(1 << 30);
    const auto on = [&](const Vertex& v, bool z) { return static_cast<int>(std::lround((z ? v.position.z : v.position.x) + half)) + (z ? corner.y : corner.x); };
    for (const Vertex& v : m.verts) { first = std::min(first, on(v, !along_z)); last = std::max(last, on(v, !along_z)); }
    for (const Vertex& v : m.verts) {
        const int line = on(v, !along_z);
        if (line != first && line != last) continue;
        auto [it, is_new] = lines[line].try_emplace(on(v, along_z), v.position.y, v.position.y);
        it->second.first = std::max(it->second.first, v.position.y);
        it->second.second = std::min(it->second.second, v.position.y);
    }
    for (const auto& [line, points] : lines) {
        Edge e;
        e.piece = number;
        e.level = level;
        for (auto lo = points.begin(), hi = std::next(lo); hi != points.end(); lo = hi++)
            for (int at = lo->first; at < hi->first; ++at) {
                const float share = (static_cast<float>(at - lo->first) + 0.5f) / static_cast<float>(hi->first - lo->first);
                e.top[at]  = lo->second.first + (hi->second.first - lo->second.first) * share;
                e.foot[at] = lo->second.second + (hi->second.second - lo->second.second) * share;
            }
        out.emplace(line, std::move(e));
    }
}

struct Seams { std::size_t edges = 0, open = 0, uneven = 0; };
void compare(const std::multimap<int, Edge>& all, Seams& s) {
    for (auto i = all.begin(); i != all.end(); ++i)
        for (auto k = std::next(i); k != all.end() && k->first == i->first; ++k) {
            const Edge &a = i->second, &b = k->second;
            if (a.piece == b.piece) continue;
            bool beside = false;
            for (const auto& [at, ya] : a.top) {
                const auto other = b.top.find(at);
                if (other == b.top.end()) continue;
                const float yb = other->second;
                beside = true;
                s.uneven += std::abs(ya - yb) > 1e-3f ? 1 : 0;
                if (ya > yb ? a.foot.at(at) > yb : b.foot.at(at) > ya) ++s.open;
            }
            s.edges += beside ? 1 : 0;
        }
}

void seams() {
    std::printf("Between two pieces:\n");
    Dice dice;
    std::vector<TerrainPiece> pieces;
    {
        TerrainComponent t(650, 650.0f);
        shape(t);
        TerrainTree tree;
        tree.look(t);
        Seams s;
        for (int turn = 0; turn < 6; ++turn) {
            tree.cut(glm::vec3(dice(-300.0f, 300.0f), 70.0f, dice(-300.0f, 300.0f)), 0.35f, pieces);
            std::multimap<int, Edge> x_lines, z_lines;
            for (std::size_t i = 0; i < pieces.size(); ++i) {
                const Mesh m = terrain_piece_mesh<Vertex>(t, tree, pieces[i]);
                edges_of(m, true, {0, 0}, 325.0f, static_cast<int>(i), pieces[i].level, x_lines);
                edges_of(m, false, {0, 0}, 325.0f, static_cast<int>(i), pieces[i].level, z_lines);
            }
            compare(x_lines, s);
            compare(z_lines, s);
        }
        check(s.edges > 100 && s.uneven > 2000, "(" + std::to_string(s.edges) + " edges between two pieces, which do not meet at " + std::to_string(s.uneven) + " places)");
        check(s.open == 0, "nobody can look through anywhere (" + std::to_string(s.open) + " open places)");
    }
    {
        // Two terrains beside each other, the second one with cells twice as wide: it has every other height.
        TerrainComponent fine(512, 512.0f), wide(256, 512.0f);
        for (int z = 0; z <= 512; ++z) for (int x = 0; x <= 512; ++x) fine.SetHeightAt(x, z, ground_at(x, z));
        for (int z = 0; z <= 256; ++z) for (int x = 0; x <= 256; ++x) wide.SetHeightAt(x, z, ground_at(512.0 + x * 2, z * 2));
        for (int z = 1; z < 512; z += 2) fine.SetHeightAt(512, z, (fine.HeightAt(512, z - 1) + fine.HeightAt(512, z + 1)) * 0.5f);
        TerrainTree a, b;
        a.look(fine);
        b.look(wide);
        Seams s;
        for (int turn = 0; turn < 8; ++turn) {
            const glm::vec3 eye(dice(300.0f, 1200.0f), 40.0f, dice(-250.0f, 250.0f));
            std::multimap<int, Edge> border;
            int number = 0;
            const auto add = [&](const TerrainComponent& t, TerrainTree& tree, glm::vec3 at, glm::ivec2 corner) {
                tree.cut(at, 0.15f, pieces);
                std::multimap<int, Edge> all;
                for (const TerrainPiece& p : pieces) edges_of(terrain_piece_mesh<Vertex>(t, tree, p), true, corner, 256.0f, number, p.level, all);
                ++number;
                for (auto& [line, e] : all) if (line == 512) border.emplace(line, std::move(e));
            };
            add(fine, a, eye - glm::vec3(256.0f, 0.0f, 0.0f), {0, 0});
            add(wide, b, eye - glm::vec3(768.0f, 0.0f, 0.0f), {512, 0});
            compare(border, s);
        }
        check(s.edges > 20 && s.uneven > 500, "(" + std::to_string(s.edges) + " edges between two terrains, " + std::to_string(s.uneven) + " places)");
        check(s.open == 0, "nor between two terrains with cells of two sizes (" + std::to_string(s.open) + " open places)");
    }
    const auto deepest = [&](TerrainComponent& t, int level) {
        TerrainTree tree;
        tree.look(t);
        float deep = 0.0f;
        std::multimap<int, Edge> all;
        const int side = std::max(1, t.GetResolution() / (64 << level));
        for (int z = 0; z < side; ++z)
            for (int x = 0; x < side; ++x)
                for (const bool along_z : {true, false}) edges_of(terrain_piece_mesh<Vertex>(t, tree, {level, x, z}), along_z, {0, 0}, t.GetSize() * 0.5f, 0, level, all);
        for (const auto& [line, e] : all) for (const auto& [at, y] : e.top) deep = std::max(deep, y - e.foot.at(at));
        return deep;
    };
    {
        // A hillside with an even slope, cells of 8 m: every piece fits the next one.
        TerrainComponent t(512, 4096.0f);
        for (int z = 0; z <= 512; ++z) for (int x = 0; x <= 512; ++x) t.SetHeightAt(x, z, static_cast<float>(x * 3 - z));
        const float deep = std::max({deepest(t, 0), deepest(t, 1), deepest(t, 3)});
        check(deep > 0.0f && deep < 0.3f, "on an even slope nothing hangs down into the ground (" + std::to_string(deep) + " m)");
    }
    {
        // Rolling country as on a map of a city, 12 m up and down, cells of 8 m; tunnels begin 3 m down.
        TerrainComponent t(512, 4096.0f);
        for (int z = 0; z <= 512; ++z)
            for (int x = 0; x <= 512; ++x) t.SetHeightAt(x, z, static_cast<float>(6.0 * std::sin(x * 0.03) * std::cos(z * 0.026) + 0.1 * std::sin(x * 1.7 + z)));
        const float deep = deepest(t, 0);
        check(deep < 1.0f, "nor far in rolling country near the eye (" + std::to_string(deep) + " m)");
    }
}

void changes() {
    std::printf("After a change:\n");
    Dice dice;
    for (const int res : {100, 650}) {
        TerrainComponent t(res, static_cast<float>(res));
        shape(t);
        TerrainTree tree;
        tree.look(t);
        bool equal = true;
        for (int i = 0; i < 30; ++i) {
            const int x = dice.whole(0, res), z = dice.whole(0, res), r = dice.whole(0, 40);
            const int x0 = std::max(0, x - r), x1 = std::min(res, x + r), z0 = std::max(0, z - r), z1 = std::min(res, z + r);
            for (int k = z0; k <= z1; ++k) for (int j = x0; j <= x1; ++j) t.SetHeightAt(j, k, t.HeightAt(j, k) + dice(-3.0f, 3.0f));
            if (i % 3 == 0) { t.SetHole(x, z, i % 2 == 0); t.SetHole(x / 2, z / 2, i % 2 != 0); tree.look(t, x / 2, z / 2, x / 2, z / 2); }
            tree.look(t, x0, z0, x1, z1);
            TerrainTree fresh;
            fresh.look(t);
            equal = equal && same(tree, fresh, res);
        }
        check(equal, std::to_string(res) + " cells: looking at what has changed gives the same as looking at everything");
    }
    TerrainComponent t(256, 256.0f);
    TerrainTree tree;
    tree.look(t);
    t.SetHeightAt(64, 128, 500.0f);
    tree.look(t, 64, 128, 64, 128);
    bool all_four = true;
    for (const int z : {1, 2}) for (const int x : {0, 1}) all_four = all_four && tree.shape({0, x, z}).high == 500.0f;
    check(all_four, "a point where four pieces meet belongs to all of them");
    t.Resize(1000, 500.0f);
    shape(t);
    tree.look(t, 3, 3, 5, 5);
    TerrainTree fresh;
    fresh.look(t);
    check(same(tree, fresh, 1000), "and with another number of cells it looks at everything");
}

void holes() {
    std::printf("Holes:\n");
    TerrainComponent t(512, 512.0f);
    TerrainTree tree;
    for (int z = 100; z < 140; ++z) for (int x = 200; x < 240; ++x) t.SetHole(x, z, true);       // a pit of 40 x 40 cells
    t.SetHole(300, 300, true);                                                                    // and the way into a cave
    tree.look(t);
    check(tree.any_holes() && tree.holes_around(210, 110) && !tree.holes_around(10, 10), "the tree knows where there are some");
    const auto closed = [&](int level, float x, float z) {
        const int cells = 64 << level;
        const Mesh m = terrain_piece_mesh<Vertex>(t, tree, {level, static_cast<int>(x) / cells, static_cast<int>(z) / cells});
        float y = 0.0f;
        return Surface{m}.at(x - 256.0f, z - 256.0f, y);
    };
    check(!closed(0, 300.5f, 300.5f) && closed(0, 301.5f, 300.5f) && !closed(0, 220.3f, 120.2f) && closed(0, 199.5f, 120.5f), "near the eye they are as they were made");
    check(!closed(3, 220.3f, 120.2f) && closed(3, 190.3f, 120.2f), "from further away a pit is still one");
    check(closed(3, 300.5f, 300.5f) && tree.away({3, 0, 0}) >= 8.0f * 192.0f * 0.999f, "and a cell closes only where a quad is a few pixels");
    TerrainComponent some(128, 128.0f);
    for (int n = 0; n <= 4; ++n) for (int i = 0; i < n; ++i) some.SetHole(20 * n + i % 2, 40 + i / 2, true);       // quads of four cells, n of them holes
    tree.look(some);
    const Mesh quads = terrain_piece_mesh<Vertex>(some, tree, {1, 0, 0});
    std::string open;
    for (int n = 0; n <= 4; ++n) { float y = 0.0f; if (!Surface{quads}.at(20.0f * static_cast<float>(n) + 1.0f - 64.0f, 41.1f - 64.0f, y)) open += std::to_string(n); }
    check(open == "234", "a quad is left out when half of it is a hole (with " + open + " of 4 cells)");
    for (int n = 0; n <= 4; ++n) for (int i = 0; i < n; ++i) some.SetHole(20 * n + i % 2, 40 + i / 2, false);
    tree.look(some, 0, 40, 127, 41);
    check(!tree.any_holes(), "and once they are filled there are none");
    TerrainComponent none(64, 64.0f);
    for (int z = 0; z < 64; ++z) for (int x = 0; x < 64; ++x) none.SetHole(x, z, true);
    tree.look(none);
    const Mesh m = terrain_piece_mesh<Vertex>(none, tree, {0, 0, 0});
    check(m.idx.empty() && m.verts.empty(), "a piece with nothing but holes is nothing");
}

// A terrain's pieces (scene/terrain_pieces.h) while the eye and the ground change, and only some of the
// missing ones are made in a step.
void taking_over() {
    std::printf("While pieces are missing:\n");
    using Pieces = TerrainPieces<std::shared_ptr<const Mesh>>;
    TerrainComponent t(1024, 1024.0f);
    shape(t);
    Pieces pieces;
    pieces.look(t);
    Dice dice;
    std::vector<Pieces::Missing> missing;
    std::set<const Mesh*> there;                             // made and not handed back
    bool covered = true, is_the_ground = true, arrived = true, handed_back = true, only_there = true, at_once = true;
    std::size_t most_waiting = 0, looked_at = 0;
    for (int step = 0; step < 420; ++step) {
        const float to = static_cast<float>(step / 20), half = t.GetSize() * 0.5f;
        const glm::vec3 eye(0.8f * half * std::sin(to), 60.0f + 300.0f * std::abs(std::sin(to * 0.4f)), 0.8f * half * std::cos(to * 0.7f));
        if (step == 200) { refit_terrain(t, 650, 900.0f); pieces.look(t); }
        if (step == 300) { t.SetHeightScale(0.7f); pieces.look(t); }
        if (step % 7 == 3) {
            const int res = t.GetResolution(), x = dice.whole(0, res), z = dice.whole(0, res), r = dice.whole(0, 30);
            const int x0 = std::max(0, x - r), x1 = std::min(res, x + r), z0 = std::max(0, z - r), z1 = std::min(res, z + r);
            for (int k = z0; k <= z1; ++k) for (int j = x0; j <= x1; ++j) t.SetHeightAt(j, k, t.HeightAt(j, k) + dice(-2.0f, 2.0f));
            if (step % 3 == 0) t.SetHole(x, z, true);
            pieces.look(t, x0, z0, x1, z1);
        }
        pieces.want(eye, 0.3f);
        pieces.missing(missing);
        int made = 0;
        for (const Pieces::Missing& m : missing) {
            if (!m.now && (made >= 5 || dice(0.0f, 1.0f) > 0.7f)) continue;
            made += m.now ? 0 : 1;
            auto mesh = std::make_shared<const Mesh>(terrain_piece_mesh<Vertex>(t, pieces.tree(), m.piece));
            there.insert(mesh.get());
            pieces.put(m.piece, std::move(mesh));
        }
        pieces.take_over();
        for (const auto& g : pieces.gone()) handed_back = handed_back && there.erase(g.get()) == 1;
        pieces.gone().clear();
        handed_back = handed_back && there.size() == pieces.size();
        covered = covered && covers(pieces.shown(), t.GetResolution());
        for (const TerrainPiece& p : pieces.shown()) {
            only_there = only_there && there.count(pieces.at(p).get());
            if (step % 6 != 3) continue;
            const Mesh is = terrain_piece_mesh<Vertex>(t, pieces.tree(), p);
            const Mesh& has = *pieces.at(p);
            is_the_ground = is_the_ground && is.idx == has.idx && is.verts.size() == has.verts.size() &&
                            std::equal(is.verts.begin(), is.verts.end(), has.verts.begin(), [](const Vertex& a, const Vertex& b) { return a.position == b.position && a.normal == b.normal; });
            ++looked_at;
        }
        pieces.missing(missing);
        at_once = at_once && std::none_of(missing.begin(), missing.end(), [](const Pieces::Missing& m) { return m.now; });
        most_waiting = std::max(most_waiting, missing.size());
        if (missing.empty()) arrived = arrived && pieces.shown() == pieces.wanted();
    }
    check(most_waiting > 15, "(up to " + std::to_string(most_waiting) + " pieces were not there yet)");
    check(covered, "the ground has no gap and nothing twice");
    check(only_there, "only pieces that are there are drawn");
    check(is_the_ground, "and each of them is the ground as it is, also right after a stroke (" + std::to_string(looked_at) + " looked at)");
    check(at_once, "what the picture would be wrong without never waits for the next one");
    check(arrived, "once all are there it is the right ones");
    check(handed_back, "what is not needed any more is handed back, once, and nothing else is kept");

    // A stroke makes what it touches again, and no more.
    while (!missing.empty()) {
        for (const Pieces::Missing& m : missing) pieces.put(m.piece, std::make_shared<const Mesh>(terrain_piece_mesh<Vertex>(t, pieces.tree(), m.piece)));
        pieces.take_over();
        pieces.missing(missing);
    }
    check(!pieces.take_over() && pieces.shown() == pieces.wanted(), "with nothing to do there is nothing to do");
    const TerrainPiece one = pieces.shown()[pieces.shown().size() / 2];
    const int x = one.first_x() + one.cells() / 2, z = one.first_z() + one.cells() / 2;
    t.SetHeightAt(x, z, t.HeightAt(x, z) + 0.001f);
    pieces.look(t, x, z, x, z);
    pieces.missing(missing);
    check(missing.size() == 1 && missing[0].now && missing[0].piece == one, "a small stroke makes the piece it is on again (" + std::to_string(missing.size()) + " of " + std::to_string(pieces.shown().size()) + ")");
    pieces.clear();
    pieces.missing(missing);
    check(pieces.size() == 0 && pieces.shown().empty(), "and after clear() nothing is drawn");
}

// A terrain that has just come: some few pieces first, then finer and finer (TerrainArrival).
void arriving() {
    std::printf("A terrain that has just come:\n");
    using Pieces = TerrainPieces<std::shared_ptr<const Mesh>>;
    TerrainComponent t(1024, 4096.0f);
    shape(t);
    const glm::vec3 eye(700.0f, 80.0f, -300.0f);
    TerrainTree fresh;
    fresh.look(t);
    std::vector<TerrainPiece> whole;
    fresh.cut(eye, 1.0f, whole);

    Pieces pieces;
    TerrainArrival arrival;
    pieces.look(t);
    std::vector<Pieces::Missing> missing;
    std::size_t first = 0, most = 0, made = 0, frames = 0;
    bool covered = true, near_first = true;
    float finest = 1e9f;                       // the piece under the eye: its width
    for (; frames < 1000 && !(arrival.done() && pieces.shown() == pieces.wanted() && frames > 0 && missing.empty()); ++frames) {
        pieces.want(eye, arrival.share(pieces.tree(), eye, 1.0f, 32, pieces.shown().empty()));
        pieces.missing(missing);
        std::size_t now = 0, others = 0;
        std::sort(missing.begin(), missing.end(), [](const auto& a, const auto& b) { return a.distance < b.distance; });
        for (const Pieces::Missing& m : missing) {
            if (!m.now && others++ >= 8) continue;
            ++now;
            pieces.put(m.piece, std::make_shared<const Mesh>());
        }
        made += now;
        (frames == 0 ? first : most) = std::max(frames == 0 ? first : most, now);
        pieces.take_over();
        covered = covered && covers(pieces.shown(), t.GetResolution());
        for (const TerrainPiece& p : pieces.shown())
            if (pieces.tree().distance(p, eye) < 80.0f) { near_first = near_first && static_cast<float>(p.cells()) <= finest * 1.01f; finest = std::min(finest, static_cast<float>(p.cells())); break; }
        pieces.missing(missing);
        if (missing.empty() && !arrival.done()) { arrival.go_on(); missing.push_back({}); }
    }
    check(whole.size() > 150 && first <= 32 && most <= 8, std::to_string(first) + " pieces in the first picture and " + std::to_string(most) + " at most in each after it, of " + std::to_string(whole.size()));
    check(covered, "the ground has no gap in any of them");
    check(near_first, "it only gets finer where the eye is");
    check(arrival.done() && pieces.shown() == whole, "in the end it is what it would have been at once (after " + std::to_string(frames) + " pictures, " + std::to_string(made) + " pieces made)");
}

void time_for_a_large_one() {
    TerrainComponent t(2048, 16384.0f);
    shape(t);
    TerrainTree tree;
    const auto ms = [](auto&& f) { const auto t0 = std::chrono::steady_clock::now(); f(); return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); };
    const double look = ms([&] { tree.look(t); }), stroke = ms([&] { for (int i = 0; i < 20; ++i) tree.look(t, 1000, 1000, 1024, 1024); }) / 20.0;
    std::vector<TerrainPiece> pieces;
    const double cut = ms([&] { for (int i = 0; i < 100; ++i) tree.cut(glm::vec3(static_cast<float>(i), 300.0f, 0.0f), 4.0f, pieces); }) / 100.0;
    std::size_t points = 0;
    const double make = ms([&] { for (std::size_t i = 0; i < pieces.size(); ++i) points += terrain_piece_mesh<Vertex>(t, tree, pieces[i]).verts.size(); }) / static_cast<double>(pieces.size());
    std::printf("  (2,048 cells on one core: looking at all of it %.0f ms, at a stroke %.2f ms, choosing %zu pieces %.3f ms, making one %.3f ms)\n", look, stroke, pieces.size(), cut, make);
    check(points > 0, "(made)");
}

}  // namespace

int main() {
    std::printf("=== terraintree_check ===\n\n");
    choice();
    budget();
    look_of_a_piece();
    seams();
    changes();
    holes();
    taking_over();
    arriving();
    time_for_a_large_one();
    std::printf("\n%d passed, %d failed\n%s terraintree_check\n", g_pass, g_fail, g_fail ? "FAIL" : "PASS");
    return g_fail ? 1 : 0;
}
