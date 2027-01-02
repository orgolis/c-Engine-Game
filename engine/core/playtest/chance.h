#pragma once

// ============================================================================
// Where chance starts from. Nobody has said so: at another number each time. In a Play
// that is recorded, played back or compared it starts from a given one, and everything
// that rolls dice in the game takes its start from here.
// ============================================================================

#include <atomic>
#include <cstdint>

namespace schizo::playtest {

class Chance {
public:
    /// From here on it is the same every time.
    static void begin(std::uint64_t seed) { start_ = seed ? seed : 1; given_ = 0; ++round_; }
    /// As before: another number each time.
    static void end() { start_ = 0; ++round_; }
    static bool same_each_time() { return start_.load(std::memory_order_relaxed) != 0; }

    /// The next number to start from. Only while same_each_time().
    static std::uint64_t next() {
        std::uint64_t v = start_.load(std::memory_order_relaxed) + 0x9e3779b97f4a7c15ull * ++given_;      // splitmix64
        v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ull;
        v = (v ^ (v >> 27)) * 0x94d049bb133111ebull;
        return v ^ (v >> 31);
    }
    /// Another one than the last time: whoever goes on rolling starts anew.
    static std::uint32_t round() { return round_.load(std::memory_order_relaxed); }

private:
    static inline std::atomic<std::uint64_t> start_{0}, given_{0};
    static inline std::atomic<std::uint32_t> round_{1};
};

}  // namespace schizo::playtest
