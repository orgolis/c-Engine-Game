#pragma once

// ====================
// KeptFiles -- finished work, kept in a folder from one start to the next
// ====================
//
// Making the collision shape of a large model takes about two seconds for a million triangles,
// and a model's coarser levels and clusters several times what reading it takes. Reading the
// result back takes a fiftieth of that. Something is kept by the hash of all it was made of,
// so a file here can be unused but never out of date, and the folder may be deleted at any time.
//
// What is read is not trusted: a file counts only when its size, its version, its key and the
// checksum over its contents are all right. Anything else is as good as not there: it is made
// again and takes that file's place.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace gws::assets {

/// 128 bits over whatever is put in, in that order. Fast, and not against somebody who wants two to be the same.
struct ContentHash {
    uint64_t a = 0x9E3779B97F4A7C15ull, b = 0xC2B2AE3D27D4EB4Full;
    void add(const void* bytes, size_t n);
    template <typename T> void value(const T& v) { add(&v, sizeof v); }
    bool operator==(const ContentHash& o) const { return a == o.a && b == o.b; }
};

class SharedStore;

class KeptFiles {
public:
    static constexpr uint64_t kRoom = 1024ull * 1024 * 1024;
    struct Counts { size_t found = 0, refused = 0, written = 0, removed = 0, from_others = 0; };

    /// `magic`: the first 8 letters of each file. `ending`: of its name, as ".shape". `what` is in
    /// the log: "a kept `what` is damaged".
    KeptFiles(const char (&magic)[9], std::string ending, std::string what);

    /// Where, and how many bytes at most. An empty folder: nothing is kept, which is how it starts.
    void use(std::filesystem::path folder, uint64_t max_bytes = kRoom);
    bool on() const;
    /// `version`: of the contents' format and of how they were made. Empty when there is none
    /// that is good. From any thread, like all of this.
    std::vector<unsigned char> load(const ContentHash& key, uint64_t version);
    /// Written under a name of its own first, so nobody ever sees half a file. When there is no
    /// room for it any more, those that were not used for the longest time go.
    void save(const ContentHash& key, uint64_t version, const std::vector<unsigned char>& contents);
    /// Also asks there for what is not in the folder, and gives it what is made (shared_store.h).
    /// Only for keys that are the same on every computer: of contents, not of places and times.
    /// Without a folder (use) only that place is asked. Null: nobody, which is how it starts.
    void share(SharedStore* with);
    Counts counts() const;

private:
    std::string name_of(ContentHash key, uint64_t version) const;
    void write(const std::filesystem::path& folder, const std::string& name, const std::vector<unsigned char>& whole);
    void make_room();        // with m_ held

    char                  magic_[8];
    std::string           kept_, half_, what_;
    mutable std::mutex    m_;
    std::filesystem::path folder_;
    SharedStore*          shared_ = nullptr;
    uint64_t              max_bytes_ = kRoom;
    uint64_t              bytes_ = 0;       // about what is in there
    bool                  counted_ = false, said_ = false;
    Counts                counts_;
};

}  // namespace gws::assets
