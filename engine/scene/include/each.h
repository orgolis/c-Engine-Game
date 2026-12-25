#pragma once

// Work that can be split up. engine/scene knows nothing of the job system, so whoever calls says
// how the parts are done: the editor gives them to all cores (all_cores.h).

#include <cstddef>
#include <functional>

namespace schizo::scene {

/// Calls `one(i)` for every i below `n`, on any threads and in any order, and comes back when all are done.
using Each = std::function<void(std::size_t n, const std::function<void(std::size_t)>& one)>;

/// Without an `each` it is one after the other.
inline void run_each(const Each& each, std::size_t n, const std::function<void(std::size_t)>& one) {
    if (each && n > 1) { each(n, one); return; }
    for (std::size_t i = 0; i < n; ++i) one(i);
}

}  // namespace schizo::scene
