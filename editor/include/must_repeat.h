#pragma once

#include <atomic>
#include <cstdlib>

#include "jobs/task_runner.h"

namespace schizo::editor {

namespace detail {
inline std::atomic<bool> g_repeats{std::getenv("GWS_FIXED_DT") != nullptr || std::getenv("GWS_TEST_REPLAY") != nullptr};
}

/// A run that has to come out the same each time: a fixed step, a Play that is recorded or
/// played back, or one that is compared with another. Nothing in it may depend on how fast the
/// computer, the disk or the graphics card happens to be.
inline bool must_repeat() { return detail::g_repeats.load(std::memory_order_relaxed); }

/// From now on (or no longer): what is made beside the picture is there in the next frame, in
/// the order it was asked for.
inline void repeat_exactly(bool on) {
    detail::g_repeats.store(on, std::memory_order_relaxed);
    gws::tasks::TaskRunner::wait_for_all(on);
}

}  // namespace schizo::editor
