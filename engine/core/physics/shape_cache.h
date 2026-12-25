#pragma once

// ====================
// ShapeCache -- finished collision shapes, kept in a folder from one start to the next
// ====================
//
// Making the shape of a large model takes about two seconds for a million triangles;
// reading it back takes a fiftieth of that. A shape is kept by the hash of all it was made
// of, so a file here can be unused but never out of date, and the folder may be deleted at
// any time.
//
// What is read is not trusted: a file counts only when its size, its version, its key and
// the checksum over its contents are all right. Anything else is as good as not there: the
// shape is made again and takes that file's place.

#include "jolt_physics.h"   // ContentHash

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <vector>

namespace schizo::physics {

class ShapeCache {
public:
    static constexpr uint64_t kRoom = 1024ull * 1024 * 1024;
    struct Counts { size_t found = 0, refused = 0, written = 0, removed = 0; };

    /// Where, and how many bytes at most. An empty folder: nothing is kept, which is how it starts.
    void use(std::filesystem::path folder, uint64_t max_bytes = kRoom);
    bool on() const;
    /// `version`: of the contents' format and of how they were made. Empty when there is none
    /// that is good. From any thread, like all of this.
    std::vector<unsigned char> load(const ContentHash& key, uint64_t version);
    /// Written under a name of its own first, so nobody ever sees half a file. When there is no
    /// room for it any more, those that were not used for the longest time go.
    void save(const ContentHash& key, uint64_t version, const std::vector<unsigned char>& contents);
    Counts counts() const;

private:
    std::filesystem::path file_of(const std::filesystem::path& folder, ContentHash key, uint64_t version) const;
    void make_room();        // with m_ held

    mutable std::mutex    m_;
    std::filesystem::path folder_;
    uint64_t              max_bytes_ = kRoom;
    uint64_t              bytes_ = 0;       // about what is in there
    bool                  counted_ = false;
    Counts                counts_;
};

/// The one the shapes of Mesh colliders go through (PhysicsWorld::make_model_shape).
ShapeCache& collider_cache();

}  // namespace schizo::physics
