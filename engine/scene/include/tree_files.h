#pragma once

// ============================================================================
// Grown trees: all that belongs to one crown shape, made without a graphics card, and the
// part of it that takes long kept in a file from one start to the next.
//
// Growing the meshes, the skeletons and the placements of a shape takes some 10 ms. Baking its
// far trees into voxels (foliage_voxels.h) takes about 3 s on one core. So only the bakes are
// in the file: 2.5 MB for a shape.
//
// A file is named by a hash of what the bakes were made of (the grown trees and their parts, not
// the settings they came from), and of the version of the baker. So a change to a grower finds no
// file and bakes anew by itself; only a change to the baker has to raise kFoliageVoxelFormat.
// What is read is not trusted: a file counts only when its size, its version, its name and the
// checksum over its contents are right. Anything else is as good as not there: the trees are
// baked again and take that file's place. The folder may be deleted at any time.
//
// Checked by tools/foliage_check.
// ============================================================================

#include "each.h"
#include "foliage_voxels.h"
#include "tree_mesh.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace schizo::scene {

/// Two numbers over some bytes, taken eight at a time.
struct TreeHash {
    uint64_t a = 0x9E3779B97F4A7C15ull, b = 0xC2B2AE3D27D4EB4Full;
    void word(uint64_t w) {
        a = (a ^ w) * 0xFF51AFD7ED558CCDull;
        a ^= a >> 32;
        b = (b + w) * 0xC4CEB9FE1A85EC53ull;
        b ^= b >> 29;
    }
    void bytes(const void* data, size_t size) {
        const auto* p = static_cast<const unsigned char*>(data);
        word(size);
        for (; size >= 8; p += 8, size -= 8) { uint64_t w; std::memcpy(&w, p, 8); word(w); }
        uint64_t w = 0;
        if (size) { std::memcpy(&w, p, size); word(w); }
    }
    template <class T> void list(const std::vector<T>& v) {
        static_assert(std::is_trivially_copyable_v<T>);
        bytes(v.data(), v.size() * sizeof(T));
    }
    bool operator==(const TreeHash&) const = default;
};

/// The folder with the files, and how much room they may take.
struct TreeFiles {
    static constexpr uint64_t kRoom = 256ull * 1024 * 1024;
    /// Of how a file is put together. The version of what is in it is kFoliageVoxelFormat.
    static constexpr uint32_t kVersion = 1;

    std::filesystem::path folder;      // empty: nothing is kept
    uint64_t room = kRoom;

    std::filesystem::path file_of(const TreeHash& key) const {
        char name[48];
        std::snprintf(name, sizeof name, "%016llx%016llx.trees", static_cast<unsigned long long>(key.a), static_cast<unsigned long long>(key.b));
        return folder / name;
    }

    /// The bakes kept under this key; none when there is no file or it is not a good one.
    std::vector<FoliageVoxelTree> load(const TreeHash& key, size_t want) const {
        std::vector<FoliageVoxelTree> trees;
        if (folder.empty()) return trees;
        const std::filesystem::path file = file_of(key);
        std::vector<uint8_t> data;
        {
            std::ifstream f(file, std::ios::binary | std::ios::ate);
            if (!f) return trees;
            const std::streamoff size = f.tellg();      // (room is made for what is there, not for what the file says)
            data.resize(static_cast<size_t>(std::max<std::streamoff>(size, 0)));
            f.seekg(0);
            if (!f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()))) data.clear();
        }
        if (!read(key, data, want, trees)) {
            trees.clear();
            spdlog::warn("[foliage] a file with grown trees is damaged or not one of ours; they are made again");
            return trees;
        }
        std::error_code ec;
        std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now(), ec);   // used: not the next to go
        return trees;
    }

    /// Written under a name of its own first, so nobody ever sees half a file. When there is no
    /// room for it any more, those that were not used for the longest time go.
    bool save(const TreeHash& key, const std::vector<FoliageVoxelTree>& trees) const {
        namespace fs = std::filesystem;
        if (folder.empty()) return false;
        std::vector<uint8_t> data(sizeof(Head));
        for (const FoliageVoxelTree& t : trees) {
            const std::vector<uint8_t> one = save_foliage_voxels(t);
            const auto size = static_cast<uint64_t>(one.size());
            const auto* p = reinterpret_cast<const uint8_t*>(&size);
            data.insert(data.end(), p, p + sizeof size);
            data.insert(data.end(), one.begin(), one.end());
        }
        const Head h = head_for(key, data);
        std::memcpy(data.data(), &h, sizeof h);
        if (data.size() > room) return false;
        static const uint64_t process = (static_cast<uint64_t>(std::random_device{}()) << 32) ^ std::random_device{}();
        static std::atomic<uint32_t> count{0};
        const fs::path file = file_of(key);
        fs::path half = file;
        half += "." + std::to_string(process) + "_" + std::to_string(++count) + ".half";
        std::error_code ec;
        fs::create_directories(folder, ec);
        bool good = false;
        {
            std::ofstream f(half, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
            f.close();
            good = !f.fail();
        }
        if (good) {
            fs::rename(half, file, ec);
            good = !ec;
        }
        if (!good) {
            fs::remove(half, ec);
            spdlog::warn("[foliage] grown trees could not be kept on disk; they will be made again at the next start");
            return false;
        }
        make_room(file);
        return true;
    }

private:
    struct Head {
        char     magic[8] = {'G', 'W', 'S', 'T', 'R', 'E', 'E', 'S'};
        uint32_t version = kVersion, voxels = kFoliageVoxelFormat;
        TreeHash key, sum;
        uint64_t size = 0;      // of all of it
    };
    static_assert(sizeof(Head) == 56);
    static Head head_for(const TreeHash& key, const std::vector<uint8_t>& data) {
        Head h;
        h.key = key;
        h.size = data.size();
        h.sum.bytes(data.data() + sizeof h, data.size() - sizeof h);
        return h;
    }
    static bool read(const TreeHash& key, const std::vector<uint8_t>& data, size_t want, std::vector<FoliageVoxelTree>& trees) {
        if (data.size() <= sizeof(Head)) return false;
        const Head h = head_for(key, data);
        if (std::memcmp(&h, data.data(), sizeof h) != 0) return false;
        size_t at = sizeof(Head);
        for (size_t i = 0; i < want; ++i) {
            uint64_t size = 0;
            if (data.size() - at < sizeof size) return false;
            std::memcpy(&size, data.data() + at, sizeof size);
            at += sizeof size;
            if (data.size() - at < size) return false;
            FoliageVoxelTree t;
            if (!load_foliage_voxels(data.data() + at, static_cast<size_t>(size), t)) return false;
            at += static_cast<size_t>(size);
            trees.push_back(std::move(t));
        }
        return at == data.size();
    }
    void make_room(const std::filesystem::path& newest) const {
        namespace fs = std::filesystem;
        struct File { fs::path path; fs::file_time_type used; uint64_t bytes; };
        std::vector<File> files;
        uint64_t all = 0;
        std::error_code ec;
        const auto now = fs::file_time_type::clock::now();
        for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            const fs::path& p = it->path();
            const bool kept = p.extension() == ".trees", half = p.extension() == ".half";
            if (!kept && !half) continue;      // not ours
            std::error_code one;
            const File f{p, it->last_write_time(one), it->file_size(one)};
            if (one) continue;
            if (half) {                        // left by somebody who went down while writing
                if (now - f.used > std::chrono::hours(1)) fs::remove(p, one);
                continue;
            }
            all += f.bytes;
            if (p != newest) files.push_back(f);
        }
        std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.used < b.used; });
        for (const File& f : files) {
            if (all <= room) break;
            if (fs::remove(f.path, ec)) all -= f.bytes;
        }
    }
};

/// A kind of tree (0 conifer, 1 broadleaf) grown in one shape.
struct GrownTrees {
    static constexpr int      kWhole = 3;       // trees as one mesh each, for the draw path without the card's help
    static constexpr int      kTrees = 16;      // trees as parts on a skeleton
    static constexpr uint32_t kVoxels = 64;     // across a tree, in the first of its two bakes
    static uint32_t seed(int tree) { return 101u + static_cast<uint32_t>(tree) * 7919u; }

    TreeMeshData                  whole[kWhole][2];   // [tree][detail]
    std::vector<TreeMeshData>     parts[2];           // [detail]
    std::vector<TreeAssembly>     trees;
    /// Two bakes a tree, 64 and 45 voxels across: their levels interleave into steps of sqrt(2) in
    /// voxel size, not 2, so a level change is half as large a jump.
    std::vector<FoliageVoxelTree> voxels;
    bool                          from_file = false;
};

/// What the bakes of these trees are made of.
inline TreeHash tree_file_key(const GrownTrees& g) {
    static_assert(sizeof(TreeVertex) == 32 && sizeof(TreeBone) == 36 && sizeof(TreePlacement) == 72);   // nothing in between
    TreeHash h;
    h.word(static_cast<uint64_t>(TreeFiles::kVersion) << 32 | kFoliageVoxelFormat);
    h.word(GrownTrees::kVoxels);
    const auto mesh = [&](const TreeMeshData& m) {
        h.list(m.bark_vertices);
        h.list(m.bark_indices);
        h.list(m.leaf_vertices);
        h.list(m.leaf_indices);
    };
    for (const TreeMeshData& p : g.parts[0]) mesh(p);
    for (const TreeAssembly& a : g.trees) {
        h.list(a.bones);
        mesh(a.wood[0]);
        h.list(a.wood_bone[0]);
        h.list(a.placements[0]);
    }
    return h;
}

/// Grows them, on any thread. The bakes are read from their file, or made (by `each`) and kept there.
/// Once `stopped` says yes nothing more is baked, and what comes back is of no use.
inline GrownTrees grow_trees(int kind, const TreeShape& shape, const TreeFiles& files, const Each& each = {}, const std::function<bool()>& stopped = {}) {
    GrownTrees g;
    for (int v = 0; v < GrownTrees::kWhole; ++v)
        for (int d = 0; d < 2; ++d)
            g.whole[v][d] = kind == 0 ? generate_conifer_tree(GrownTrees::seed(v), d, shape) : generate_broadleaf_tree(GrownTrees::seed(v), d, shape);
    for (int d = 0; d < 2; ++d) g.parts[d] = kind == 0 ? conifer_parts(d, shape.leaves) : broadleaf_parts(d, shape.leaves);
    for (int v = 0; v < GrownTrees::kTrees; ++v)
        g.trees.push_back(kind == 0 ? conifer_assembly(GrownTrees::seed(v), shape) : broadleaf_assembly(GrownTrees::seed(v), shape));

    constexpr size_t kBakes = GrownTrees::kTrees * 2;
    const TreeHash key = tree_file_key(g);
    g.voxels = files.load(key, kBakes);
    g.from_file = !g.voxels.empty();
    if (g.from_file) return g;
    g.voxels.resize(kBakes);
    run_each(each, kBakes, [&](std::size_t i) {
        if (stopped && stopped()) return;
        g.voxels[i] = bake_foliage_voxels(g.trees[i / 2], g.parts[0], (i & 1) ? GrownTrees::kVoxels * 45u / 64u : GrownTrees::kVoxels);
    });
    if (!stopped || !stopped()) files.save(key, g.voxels);
    return g;
}

}  // namespace schizo::scene
