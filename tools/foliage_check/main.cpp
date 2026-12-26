// foliage_check: the voxel bake of grown trees (scene/foliage_voxels.h).
// Every surface lands in a filled voxel, each coarser level keeps what the
// tree covers seen from the side and from above, a bake is the same every
// time, and the file it is kept in (scene/tree_files.h) survives a round trip and
// refuses damage.

#include "foliage_voxels.h"
#include "tree_files.h"
#include "tree_mesh.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

using namespace schizo::scene;

static int g_checks = 0, g_fail = 0;
static void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) ++g_fail;
    std::printf("[%s] %s\n", ok ? "OK" : "FAIL", what);
}

// A level as a dense opacity grid (side or top opacity).
static std::vector<float> dense(const FoliageVoxelTree& t, uint32_t L, bool top = false) {
    const uint32_t vx = t.dim(L, 0), vy = t.dim(L, 1), vz = t.dim(L, 2);
    std::vector<float> g(static_cast<size_t>(vx) * vy * vz, 0.0f);
    for (uint32_t i = t.level_first[L]; i < t.level_first[L + 1]; ++i) {
        const FoliageBrick& b = t.bricks[i];
        for (uint32_t bit = 0; bit < 64; ++bit) {
            const uint32_t v = foliage_brick_voxel(t, b, bit);
            if (!((b.mask >> bit) & 1u)) continue;
            const uint32_t x = b.x * 4u + (bit & 3u), y = b.y * 4u + ((bit >> 2) & 3u), z = b.z * 4u + (bit >> 4);
            if (x < vx && y < vy && z < vz) g[(static_cast<size_t>(z) * vy + y) * vx + x] = std::max(top ? foliage_voxel_top(v) : foliage_voxel_side(v), 1e-6f);
        }
    }
    return g;
}

// What the level covers seen along an axis, in tree-space area.
static float projected(const FoliageVoxelTree& t, uint32_t L, int axis) {
    const std::vector<float> g = dense(t, L, axis == 1);
    const uint32_t d[3] = {t.dim(L, 0), t.dim(L, 1), t.dim(L, 2)};
    const int u = (axis + 1) % 3, w = (axis + 2) % 3;
    const float s = t.voxel_size(L);
    float sum = 0.0f;
    for (uint32_t a = 0; a < d[u]; ++a)
        for (uint32_t b = 0; b < d[w]; ++b) {
            float through = 1.0f;
            for (uint32_t c = 0; c < d[axis]; ++c) {
                uint32_t p[3];
                p[axis] = c; p[u] = a; p[w] = b;
                through *= 1.0f - g[(static_cast<size_t>(p[2]) * d[1] + p[1]) * d[0] + p[0]];
            }
            sum += (1.0f - through) * s * s;
        }
    return sum;
}

int main() {
    struct Kind { const char* name; bool conifer; };
    const Kind kinds[2] = {{"conifer", true}, {"broadleaf", false}};
    const std::vector<TreeMeshData> parts[2] = {conifer_parts(0), broadleaf_parts(0)};

    double bake_ms = 0.0;
    size_t bytes = 0, bricks = 0;
    int baked = 0;
    float worst_cov = 0.0f;
    bool all_hit = true, all_nested = true, all_top = true, all_bones = true, all_det = true, all_cov = true;

    for (int k = 0; k < 2; ++k)
        for (uint32_t var = 0; var < 16; ++var) {
            const uint32_t seed = 101u + var * 7919u;
            const TreeAssembly a = kinds[k].conifer ? conifer_assembly(seed) : broadleaf_assembly(seed);
            const auto t0 = std::chrono::steady_clock::now();
            const FoliageVoxelTree t = bake_foliage_voxels(a, parts[k]);
            bake_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            ++baked;
            bytes += t.bytes();
            bricks += t.bricks.size();

            // Same seed, same bytes.
            if (var < 2 && save_foliage_voxels(bake_foliage_voxels(a, parts[k])) != save_foliage_voxels(t)) all_det = false;

            // Every wood triangle's centre lands in a filled level-0 voxel.
            const std::vector<float> g0 = dense(t, 0);
            const TreeMeshData& wd = a.wood[0];
            for (size_t i = 0; i + 2 < wd.bark_indices.size(); i += 3) {
                const glm::vec3 c = (wd.bark_vertices[wd.bark_indices[i]].position + wd.bark_vertices[wd.bark_indices[i + 1]].position +
                                     wd.bark_vertices[wd.bark_indices[i + 2]].position) / 3.0f;
                const glm::vec3 q = (c - t.origin) / t.voxel;
                const uint32_t x = std::min(t.dims[0] - 1, static_cast<uint32_t>(std::max(0.0f, q.x)));
                const uint32_t y = std::min(t.dims[1] - 1, static_cast<uint32_t>(std::max(0.0f, q.y)));
                const uint32_t z = std::min(t.dims[2] - 1, static_cast<uint32_t>(std::max(0.0f, q.z)));
                // A sliver may put all its samples in the next voxel over: look
                // one voxel round the centre.
                bool hit = false;
                for (int dz = -1; dz <= 1 && !hit; ++dz)
                    for (int dy = -1; dy <= 1 && !hit; ++dy)
                        for (int dx = -1; dx <= 1 && !hit; ++dx) {
                            const int64_t X = int64_t(x) + dx, Y = int64_t(y) + dy, Z = int64_t(z) + dz;
                            if (X < 0 || Y < 0 || Z < 0 || X >= t.dims[0] || Y >= t.dims[1] || Z >= t.dims[2]) continue;
                            hit = g0[(static_cast<size_t>(Z) * t.dims[1] + Y) * t.dims[0] + X] > 0.0f;
                        }
                if (!hit) all_hit = false;
            }

            // Every filled voxel's parent is filled; the top is one brick.
            for (uint32_t L = 0; L + 1 < t.levels(); ++L) {
                const std::vector<float> lo = dense(t, L), hi = dense(t, L + 1);
                const uint32_t vx = t.dim(L, 0), vy = t.dim(L, 1), vz = t.dim(L, 2);
                const uint32_t px = t.dim(L + 1, 0), py = t.dim(L + 1, 1);
                for (uint32_t z = 0; z < vz; ++z)
                    for (uint32_t y = 0; y < vy; ++y)
                        for (uint32_t x = 0; x < vx; ++x)
                            if (lo[(static_cast<size_t>(z) * vy + y) * vx + x] > 0.0f &&
                                !(hi[(static_cast<size_t>(z / 2) * py + y / 2) * px + x / 2] > 0.0f))
                                all_nested = false;
            }
            if (t.levels() == 0 || t.level_first[t.levels()] - t.level_first[t.levels() - 1] != 1) all_top = false;
            for (const FoliageBrick& b : t.bricks)
                if (b.bone >= a.bones.size()) all_bones = false;

            // Coverage from the side and from above holds within 5% at every level.
            for (int axis = 0; axis < 3; ++axis) {
                const float base = projected(t, 0, axis);
                for (uint32_t L = 1; L < t.levels(); ++L) {
                    const float r = std::fabs(projected(t, L, axis) / std::max(base, 1e-6f) - 1.0f);
                    worst_cov = std::max(worst_cov, r);
                    if (r > 0.05f) all_cov = false;
                }
            }
        }

    check(all_det, "a bake is the same every time");
    check(all_hit, "every wood triangle lands in a filled level-0 voxel");
    check(all_nested, "every filled voxel's parent is filled");
    check(all_top, "the coarsest level is one brick");
    check(all_bones, "bricks follow bones of their tree");
    std::printf("      worst projected-coverage change across levels: %.1f%%\n", worst_cov * 100.0f);
    check(all_cov, "coarser levels keep the projected coverage (within 5%)");

    // Round trip, and damage refused.
    {
        const FoliageVoxelTree t = bake_foliage_voxels(conifer_assembly(101u), parts[0]);
        const std::vector<uint8_t> f = save_foliage_voxels(t);
        FoliageVoxelTree r;
        check(load_foliage_voxels(f.data(), f.size(), r) && save_foliage_voxels(r) == f, "cache file round trip");
        FoliageVoxelTree keep = r;
        check(!load_foliage_voxels(f.data(), f.size() - 1, r) && save_foliage_voxels(r) == save_foliage_voxels(keep),
              "a cut-short file is refused, the tree untouched");
        std::vector<uint8_t> bad = f;
        bad[4] ^= 0xFFu;
        check(!load_foliage_voxels(bad.data(), bad.size(), r), "another format version is refused");
        bad = f;
        bad[bad.size() - t.voxels.size() * 4 - 4] ^= 0xFFu;      // where the last brick's voxels begin
        check(!load_foliage_voxels(bad.data(), bad.size(), r), "a brick with voxels past the end is refused");
    }

    // Grown trees kept in a file (tree_files.h).
    {
        namespace fs = std::filesystem;
        const fs::path folder = fs::temp_directory_path() / ("foliage_check_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        const TreeFiles files{folder};
        const auto same = [](const std::vector<FoliageVoxelTree>& a, const std::vector<FoliageVoxelTree>& b) {
            bool ok = a.size() == b.size();
            for (size_t i = 0; ok && i < a.size(); ++i) ok = save_foliage_voxels(a[i]) == save_foliage_voxels(b[i]);
            return ok;
        };
        const Each threads = [](std::size_t n, const std::function<void(std::size_t)>& one) {
            std::atomic<std::size_t> next{0};
            std::vector<std::thread> all;
            for (unsigned t = 0; t < std::max(2u, std::thread::hardware_concurrency() / 2); ++t)
                all.emplace_back([&] { for (std::size_t i; (i = next++) < n;) one(i); });
            for (std::thread& t : all) t.join();
        };
        const TreeShape wide{1.6f, 0.0f, 0.7f};
        const GrownTrees made = grow_trees(1, wide, files, threads), read = grow_trees(1, wide, files, threads);
        check(!made.from_file && read.from_file && same(made.voxels, read.voxels) && made.voxels.size() == 32,
              "a shape's trees are baked once and then read from their file, the same ones");

        // The name: everything the bakes are made of.
        GrownTrees other = made;
        other.trees[15].placements[0].back().transform[3].x += 1e-4f;
        GrownTrees part = made;
        part.parts[0][0].leaf_vertices[0].position.y += 1e-4f;
        const TreeHash key = tree_file_key(made);
        check(key == tree_file_key(read) && !(key == tree_file_key(other)) && !(key == tree_file_key(part)),
              "another twig or another leaf is another file");

        // Damage. (Small ones: it is the file that matters.)
        const std::vector<FoliageVoxelTree> small{bake_foliage_voxels(conifer_assembly(101u), parts[0], 8), bake_foliage_voxels(conifer_assembly(8020u), parts[0], 8)};
        const auto change = [&](const std::function<void(std::vector<char>&)>& how) {
            files.save(key, small);
            std::vector<char> data;
            {
                std::ifstream in(files.file_of(key), std::ios::binary);
                data.assign(std::istreambuf_iterator<char>(in), {});
            }
            how(data);
            std::ofstream(files.file_of(key), std::ios::binary | std::ios::trunc).write(data.data(), static_cast<std::streamsize>(data.size()));
            const bool refused = files.load(key, 2).empty();
            return refused && files.save(key, small) && same(files.load(key, 2), small);      // and a good one takes its place
        };
        size_t refused = 0, tried = 0;
        const auto must = [&](bool ok) { ++tried; refused += ok ? 1 : 0; };
        must(change([](std::vector<char>& d) { d.clear(); }));
        must(change([](std::vector<char>& d) { d.resize(20); }));
        must(change([](std::vector<char>& d) { d.pop_back(); }));
        must(change([](std::vector<char>& d) { d.push_back(0); }));
        must(change([](std::vector<char>& d) { d[d.size() / 2] ^= 1; }));
        must(change([](std::vector<char>& d) { d[8] ^= 1; }));       // the version of the file
        must(change([](std::vector<char>& d) { d[12] ^= 1; }));      // ... and of the baker
        must(change([](std::vector<char>& d) { d[16] ^= 1; }));      // somebody else's name
        check(refused == tried, "a cut-short, damaged or foreign file, and one of another version, is refused and made anew");
        check(files.load(key, 3).empty() && TreeFiles{}.load(key, 2).empty() && !TreeFiles{}.save(key, small), "a file with other trees is refused; without a folder nothing is kept");

        // The room.
        const uint64_t one = fs::file_size(files.file_of(key));
        for (const auto& e : fs::directory_iterator(folder)) fs::remove(e.path());
        const TreeFiles tight{folder, one * 3 + one / 2};
        const auto numbered = [](uint64_t n) { TreeHash h; h.word(n); return h; };
        for (uint64_t n = 0; n < 5; ++n) {
            tight.save(numbered(n), small);
            fs::last_write_time(tight.file_of(numbered(n)), fs::file_time_type::clock::now() - std::chrono::hours(10 - n));
            if (n == 2) tight.load(numbered(0), 2);       // used: the others go first
        }
        size_t left = 0;
        for (const auto& e : fs::directory_iterator(folder)) left += e.path().extension() == ".trees" ? 1 : 0;
        check(left == 3 && !tight.load(numbered(0), 2).empty() && !tight.load(numbered(4), 2).empty() && tight.load(numbered(1), 2).empty(),
              "where there is no more room, those that were not used for the longest time go");
        std::error_code ec;
        fs::remove_all(folder, ec);
    }

    // Packing.
    {
        bool ok = true;
        const glm::vec3 ns[] = {{0, 1, 0}, {0, -1, 0}, {1, 0, 0}, {0, 0, -1}, glm::normalize(glm::vec3(1, -2, -3))};
        for (const glm::vec3& n : ns) {
            const uint32_t v = foliage_voxel_pack(n, 0.5f, 0.25f, 1.0f, 0.3f);
            ok = ok && glm::dot(foliage_voxel_normal(v), n) > 0.99f && std::fabs(foliage_voxel_side(v) - 0.5f) < 0.01f &&
                 std::fabs(foliage_voxel_top(v) - 0.25f) < 0.01f && foliage_voxel_leaf(v) == 1.0f &&
                 std::fabs(foliage_voxel_spread(v) - 0.3f) < 0.08f &&
                 std::fabs(foliage_voxel_opacity(v, glm::vec3(0, 1, 0)) - 0.25f) < 0.01f &&
                 std::fabs(foliage_voxel_opacity(v, glm::vec3(1, 0, 0)) - 0.5f) < 0.01f;
        }
        check(ok, "voxel packing keeps normal, side and top opacity, leaf share and spread");
    }

    // Bark faces outward (0.9.19): the bark is drawn one-sided, so a tube wound
    // the wrong way round shows its inside and hides its outside.
    {
        auto outward = [](const TreeMeshData& m) {
            size_t good = 0, n = 0;
            for (size_t i = 0; i + 2 < m.bark_indices.size(); i += 3) {
                const TreeVertex& a = m.bark_vertices[m.bark_indices[i]];
                const TreeVertex& b = m.bark_vertices[m.bark_indices[i + 1]];
                const TreeVertex& c = m.bark_vertices[m.bark_indices[i + 2]];
                const glm::vec3 g = glm::cross(b.position - a.position, c.position - a.position);
                if (glm::dot(g, g) < 1e-14f) continue;   // a sliver says nothing
                ++n;
                if (glm::dot(g, a.normal + b.normal + c.normal) > 0.0f) ++good;
            }
            return n > 0 && good == n;
        };
        bool trees = true, wood = true, bushes = true, rocks = true;
        for (uint32_t var = 0; var < 4; ++var) {
            const uint32_t seed = 101u + var * 7919u;
            for (int det = 0; det < 2; ++det) {
                trees  &= outward(generate_conifer_tree(seed, det)) && outward(generate_broadleaf_tree(seed, det));
                bushes &= outward(generate_bush(31u + var * 104729u, det));
                rocks  &= outward(generate_rock(31u + var * 104729u, det));
            }
            for (int k = 0; k < 2; ++k) {
                const TreeAssembly a = kinds[k].conifer ? conifer_assembly(seed) : broadleaf_assembly(seed);
                wood &= outward(a.wood[0]) && outward(a.wood[1]);
                for (int det = 0; det < 2; ++det) wood &= outward(bake_tree(a, parts[k], det));
            }
        }
        for (const TreeMeshData& p : parts[0]) wood &= p.bark_indices.empty() || outward(p);
        for (const TreeMeshData& p : parts[1]) wood &= p.bark_indices.empty() || outward(p);
        check(trees, "the bark of every tree faces outward (front faces out)");
        check(wood, "the bark of every tree's parts, wood and baked whole faces outward");
        check(bushes, "the wood of every bush faces outward");
        check(rocks, "every rock faces outward");
    }
    {   // Leaves (0.9.20): a leafier crown carries more leaves; the default grows as before.
        TreeShape lush;
        lush.leaves = 1.6f;
        bool more = true, same = true;
        for (int det = 0; det < 2; ++det) {
            more &= generate_broadleaf_tree(7u, det, lush).leaf_vertices.size() > generate_broadleaf_tree(7u, det).leaf_vertices.size();
            more &= generate_conifer_tree(7u, det, lush).leaf_vertices.size() > generate_conifer_tree(7u, det).leaf_vertices.size();
            same &= generate_broadleaf_tree(7u, det, TreeShape{}).leaf_vertices.size() == generate_broadleaf_tree(7u, det).leaf_vertices.size();
        }
        check(more, "a leafier crown (leaves 1.6) carries more leaves, near and middle, both kinds");
        check(same && !lush.is_default() && lush.key() != 0u, "the default leaves grow as before; a leafy shape has its own key");
        // Bark UVs run along the wood by its length (0.9.20), so a bark texture is
        // not stretched along a long trunk: v grows along the tube.
        const TreeMeshData t = generate_broadleaf_tree(7u, 0);
        float vmax = 0.0f;
        for (const auto& v : t.bark_vertices) vmax = std::max(vmax, v.uv.y);
        check(vmax > 4.0f, "bark texture repeats along a tree's length (v > 4 somewhere on the trunk)");
    }

    // Crown shapes (0.9.19): within one shape every variant places each part as
    // often and in the same order (the GPU path draws them that way); a shape
    // changes the tree; the default shape grows the kind's own tree.
    {
        const TreeShape shapes[] = {{}, {0.4f, 0.0f, 1.6f}, {1.6f, 0.0f, 0.7f}, {1.0f, 1.0f, 1.0f}, {0.6f, 0.5f, 2.0f}};
        bool same_parts = true, differs = true, deflt = true, outward_ok = true;
        auto parts_of = [](const TreeAssembly& a, int det) {
            std::vector<uint32_t> v;
            for (const auto& p : a.placements[det]) v.push_back(p.part);
            return v;
        };
        for (int k = 0; k < 2; ++k) {
            const bool con = k == 0;
            auto grow = [&](uint32_t seed, const TreeShape& sh) { return con ? conifer_assembly(seed, sh) : broadleaf_assembly(seed, sh); };
            for (const TreeShape& sh : shapes) {
                const TreeAssembly first = grow(101u, sh);
                for (uint32_t var = 1; var < 4; ++var) {
                    const TreeAssembly a = grow(101u + var * 7919u, sh);
                    for (int det = 0; det < 2; ++det) same_parts &= parts_of(a, det) == parts_of(first, det);
                    outward_ok &= outward_ok && [&] {
                        const TreeMeshData m = con ? generate_conifer_tree(101u + var * 7919u, 0, sh)
                                                   : generate_broadleaf_tree(101u + var * 7919u, 0, sh);
                        size_t good = 0, n = 0;
                        for (size_t i = 0; i + 2 < m.bark_indices.size(); i += 3) {
                            const TreeVertex& x = m.bark_vertices[m.bark_indices[i]];
                            const TreeVertex& y = m.bark_vertices[m.bark_indices[i + 1]];
                            const TreeVertex& z = m.bark_vertices[m.bark_indices[i + 2]];
                            const glm::vec3 g = glm::cross(y.position - x.position, z.position - x.position);
                            if (glm::dot(g, g) < 1e-14f) continue;
                            ++n;
                            good += glm::dot(g, x.normal + y.normal + z.normal) > 0.0f;
                        }
                        return n > 0 && good == n;
                    }();
                }
                if (!sh.is_default()) {
                    const TreeAssembly d = grow(101u, TreeShape{});
                    bool moved = false;
                    for (size_t i = 0; i < d.placements[0].size() && i < first.placements[0].size(); ++i)
                        moved |= glm::length(glm::vec3(d.placements[0][i].transform[3] - first.placements[0][i].transform[3])) > 1e-3f ||
                                 glm::length(glm::vec3(d.placements[0][i].transform[1] - first.placements[0][i].transform[1])) > 1e-3f;
                    differs &= moved;
                }
            }
            const TreeMeshData a = con ? generate_conifer_tree(101u, 0) : generate_broadleaf_tree(101u, 0);
            const TreeMeshData b = con ? generate_conifer_tree(101u, 0, TreeShape{}) : generate_broadleaf_tree(101u, 0, TreeShape{});
            deflt &= a.bark_vertices.size() == b.bark_vertices.size() && a.leaf_vertices.size() == b.leaf_vertices.size();
        }
        check(same_parts, "within one crown shape every variant places the same parts in the same order");
        check(differs, "every crown shape other than the default changes the tree");
        check(deflt, "the default crown grows the kind's own tree");
        check(outward_ok, "the bark of every crown shape faces outward");
        check(TreeShape{}.key() == 0u && TreeShape{0.4f, 0.0f, 1.6f}.key() != TreeShape{0.4f, 0.05f, 1.6f}.key() &&
                  TreeShape{0.401f, 0.0f, 1.6f}.key() == TreeShape{0.4f, 0.0f, 1.6f}.key(),
              "crown shapes key by their rounded values");
    }

    std::printf("      %d trees baked in %.1f ms (%.2f ms each), %zu bricks, %.1f KB (%.1f KB each)\n", baked, bake_ms,
                bake_ms / baked, bricks, bytes / 1024.0, bytes / 1024.0 / baked);
    if (g_fail) {
        std::printf("foliage_check: %d of %d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    std::printf("foliage_check: ALL OK (%d checks)\n", g_checks);
    return 0;
}
