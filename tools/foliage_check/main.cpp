// foliage_check: the voxel bake of grown trees (scene/foliage_voxels.h).
// Every surface lands in a filled voxel, each coarser level keeps what the
// tree covers seen from the side and from above, a bake is the same every
// time, and the cache file survives a round trip and refuses damage.

#include "foliage_voxels.h"
#include "tree_mesh.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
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
        check(foliage_voxel_cache_name("conifer", 101u, 32) != foliage_voxel_cache_name("conifer", 102u, 32),
              "cache names tell seeds apart");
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

    std::printf("      %d trees baked in %.1f ms (%.2f ms each), %zu bricks, %.1f KB (%.1f KB each)\n", baked, bake_ms,
                bake_ms / baked, bricks, bytes / 1024.0, bytes / 1024.0 / baked);
    if (g_fail) {
        std::printf("foliage_check: %d of %d checks FAILED\n", g_fail, g_checks);
        return 1;
    }
    std::printf("foliage_check: ALL OK (%d checks)\n", g_checks);
    return 0;
}
